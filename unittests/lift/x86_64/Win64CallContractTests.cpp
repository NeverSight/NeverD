//===- Win64CallContractTests.cpp - Microsoft x64 import arguments --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// MSVC calls a C runtime import through its import address slot
// (`call [__imp_fputs]`); MinGW calls a thunk that jumps there
// (`jmp [__imp_fputs]`).  A wrapper that passes its own RCX and RDX on leaves
// them unwritten.  The import's prototype says it reads them, so they are the
// wrapper's parameters and the call's arguments.
//
//===----------------------------------------------------------------------===//

#include "../../../lib/pipeline/PipelineRegisterCalls.h"
#include "../core/PointerCallText.h"
#include "../core/SourceCallExecution.h"
#include "../core/WindowsMixedScalarFixture.h"
#include "../core/WindowsQualifiedFixture.h"
#include "../core/WindowsVariadicFixture.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/X86/LLVMWin64CallStackInput.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/X86/Win64CallStackInput.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace neverd;
using pointer_call_text_test::callArguments;
using pointer_call_text_test::pointerCallArguments;

TEST(Win64CallContract, LoopStackOriginsRetainEveryOutgoingStackArgument) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  const auto Register = [](uint64_t Offset, int Version) {
    MedVar Value;
    Value.Kind = MedVar::Reg;
    Value.TheArch = Arch::X64;
    Value.Id = Offset / 8 + 1;
    Value.RegOff = Offset;
    Value.SSAVer = Version;
    Value.Size = 8;
    return Value;
  };
  const auto Op = [](NdOp Opcode, MedVar Output,
                     std::initializer_list<MedVar> Inputs) {
    MedOp Result;
    Result.Opcode = Opcode;
    Result.Output = Output;
    for (const auto &Input : Inputs)
      Result.addInput(Input);
    return Result;
  };
  const auto SP = [&](int Version) { return Register(x86reg::RSP, Version); };
  const auto Temp = [](int Id) {
    MedVar Value;
    Value.Kind = MedVar::Temp;
    Value.TheArch = Arch::X64;
    Value.Id = Id;
    Value.SSAVer = 1;
    Value.Size = 8;
    return Value;
  };
  MedFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "loop_stack_arguments";
  Function.CC = CallingConv::Win64;
  Function.Blocks.resize(3);
  for (size_t I = 0; I < Function.Blocks.size(); ++I) {
    Function.Blocks[I].Id = I;
    Function.Blocks[I].StartAddr = 0x1000 + 0x100 * I;
  }
  auto &Entry = Function.Blocks[0];
  Entry.Succs = {1};
  Entry.Ops = {Op(NdOp::COPY, SP(0), {SP(0)}),
               Op(NdOp::INT_SUB, SP(1), {SP(0), MedVar::makeConst(0x88, 8)})};
  auto &Loop = Function.Blocks[1];
  Loop.Preds = {0, 2};
  Loop.Succs = {2};
  PhiNode First;
  First.Output = SP(2);
  First.Args = {{0, SP(1)}, {2, SP(3)}};
  Loop.Phis.push_back(First);
  auto &Backedge = Function.Blocks[2];
  Backedge.Preds = {1};
  Backedge.Succs = {1};
  PhiNode Second;
  Second.Output = SP(3);
  Second.Args = {{1, SP(2)}};
  Backedge.Phis.push_back(Second);
  for (unsigned I = 0; I < 3; ++I) {
    Loop.Ops.push_back(Op(NdOp::INT_ADD, Temp(100 + I),
                          {SP(1), MedVar::makeConst(0x20 + I * 8, 8)}));
    Loop.Ops.push_back(
        Op(NdOp::STORE, {}, {Temp(100 + I), MedVar::makeConst(50 + I, 8)}));
  }
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Args = TRI.integerParamRegs(BinaryFormat::COFF);
  for (unsigned I = 0; I < 4; ++I)
    Loop.Ops.push_back(
        Op(NdOp::COPY, Register(Args[I], 1), {MedVar::makeConst(10 + I, 8)}));
  auto Call =
      Op(NdOp::CALL, Register(x86reg::RAX, 1), {MedVar::makeConst(0x2000, 8)});
  Call.Addr = 0x1180;
  Call.CalleeRegisterArgs = 4;
  Call.CalleeStackArgs = 7;
  Call.CalleeVectorArgs = 0;
  Loop.Ops.push_back(Call);
  recoverCallAbi(Function, Arch::X64, {{0x2000, "consume_seven"}}, &Image);
  ASSERT_EQ(Function.CallInfos.size(), 1u);
  const auto &Recovered = Function.CallInfos.front().Args;
  ASSERT_EQ(Recovered.size(), 7u);
  for (unsigned I = 0; I < 7; ++I) {
    ASSERT_TRUE(Recovered[I].isConst()) << I;
    EXPECT_EQ(Recovered[I].ConstVal, I < 4 ? 10 + I : 50 + I - 4);
  }
}

TEST(SummarizedCallArguments, PublishesAnEmptyVectorBankForScalarCallees) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    const auto &Registers = getTargetRegInfo(Arch::X64);
    const auto Integers = Registers.integerParamRegs(Format);
    const auto Vectors = Registers.floatingParamRegs(Format);
    for (unsigned Floating : {0u, 1u, 2u}) {
      SCOPED_TRACE(Floating);
      GPRReadWidths Reads{};
      Reads[Integers[0] / 8] = 8;
      if (Floating == 1)
        Reads[kX64VectorFamilyBase + 1] = 4;
      else
        Reads[Integers[1] / 8] = 1;
      if (Floating == 2)
        Reads[kX64VectorFamilyBase] = 4;
      const std::map<va_t, GPRReadWidths> Summaries{{0x2000, Reads}};
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "forward_values";
      Low.Blocks.resize(1);
      Low.Blocks[0].Id = 0;
      Low.Blocks[0].StartAddr = Low.Entry;
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = Low.Entry;
      Call.Output = NdVar::reg(Registers.IntReturnReg, 8);
      Call.addInput(NdVar::cst(0x2000, 8));
      Low.Blocks[0].Ops.push_back(Call);
      LowOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Low.Entry + 5;
      Return.addInput(Call.Output);
      Low.Blocks[0].Ops.push_back(Return);
      LowToMedConverter Converter;
      Converter.setCallEntryReadGPRs(&Summaries);
      const MedFunc Function = Converter.convert(Low, Arch::X64, Format);
      const MedOp *Bound = nullptr;
      for (const auto &Block : Function.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL)
            Bound = &Op;
      ASSERT_NE(Bound, nullptr);
      if (!Floating) {
        EXPECT_EQ(Bound->CalleeRegisterArgs, 2);
        EXPECT_EQ(Bound->CalleeVectorArgs, 0);
        EXPECT_EQ(Bound->CalleeVectorSlots, 0);
        EXPECT_EQ(Bound->NumInputs, 3u);
      } else if (Floating == 1) {
        // The absence of a separate bank must not erase a positional float,
        // or a nonconsecutive vector register in the independent bank.
        ASSERT_EQ(Bound->NumInputs, 3u);
        EXPECT_EQ(Bound->Inputs[2].RegOff, Vectors[1]);
        EXPECT_EQ(Bound->vectorArgumentWidth(2), 4u);
      } else {
        // Simultaneous integer/vector reads of one positional slot are not
        // evidence of an empty bank, even without an ordinary C signature.
        EXPECT_NE(Bound->CalleeVectorArgs, 0);
      }
    }
  }
}

TEST(SummarizedCallArguments, Win64SavedVectorReadsStillProveAnEmptyBank) {
  // Win64 preserves XMM6 and up in every convention: a callee reads them
  // only to save them, so a summary whose only vector reads are those still
  // proves that the call passes no vector argument.  XMM4 and XMM5 are
  // volatile, __vectorcall's fifth and sixth vector arguments: a read of
  // either keeps the positional contract open.
  const auto &Registers = getTargetRegInfo(Arch::X64);
  const auto Integers = Registers.integerParamRegs(BinaryFormat::COFF);
  for (unsigned Saved : {4u, 5u, 6u, 7u}) {
    SCOPED_TRACE(Saved);
    GPRReadWidths Reads{};
    Reads[Integers[0] / 8] = 8;
    Reads[Integers[1] / 8] = 8;
    Reads[kX64VectorFamilyBase + Saved] = 16;
    const std::map<va_t, GPRReadWidths> Summaries{{0x2000, Reads}};
    LowFunc Low;
    Low.Entry = 0x1000;
    Low.Name = "forward_values";
    Low.Blocks.resize(1);
    Low.Blocks[0].Id = 0;
    Low.Blocks[0].StartAddr = Low.Entry;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Low.Entry;
    Call.Output = NdVar::reg(Registers.IntReturnReg, 8);
    Call.addInput(NdVar::cst(0x2000, 8));
    Low.Blocks[0].Ops.push_back(Call);
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Low.Entry + 5;
    Return.addInput(Call.Output);
    Low.Blocks[0].Ops.push_back(Return);
    LowToMedConverter Converter;
    Converter.setCallEntryReadGPRs(&Summaries);
    const MedFunc Function =
        Converter.convert(Low, Arch::X64, BinaryFormat::COFF);
    const MedOp *Bound = nullptr;
    for (const auto &Block : Function.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL)
          Bound = &Op;
    ASSERT_NE(Bound, nullptr);
    EXPECT_EQ(Bound->CalleeRegisterArgs, 2);
    EXPECT_EQ(Bound->CalleeVectorSlots, 0);
    EXPECT_EQ(Bound->NumInputs, 3u);
    if (Saved >= 6)
      EXPECT_EQ(Bound->CalleeVectorArgs, 0);
    else
      EXPECT_NE(Bound->CalleeVectorArgs, 0);
  }
}

TEST(SummarizedCallArguments, ScalarCallsDoNotAcquireIncidentalVectorState) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Indirect : {false, true})
      for (bool HasVectorSummary : {false, true})
        for (bool Phi : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << unsigned(Format) << ':' << Indirect << ':'
                       << HasVectorSummary << ':' << Phi);
          BinaryImage Image;
          Image.Arch = Arch::X64;
          Image.Format = Format;
          Image.Bits = Bitness::Bits64;
          MedFunc Function;
          Function.Entry = 0x1000;
          Function.Name = "caller";
          Function.Blocks.resize(Phi ? 2 : 1);
          for (size_t I = 0; I < Function.Blocks.size(); ++I)
            Function.Blocks[I].Id = I;
          auto &Block = Function.Blocks.back();
          MedVar Scratch;
          Scratch.Kind = MedVar::Reg;
          Scratch.Id = 1;
          Scratch.SSAVer = 1;
          Scratch.RegOff = x86reg::XMM0;
          Scratch.Size = 16;
          Scratch.TheArch = Arch::X64;
          if (Phi) {
            Function.Blocks.front().Succs = {Block.Id};
            Block.Preds = {0};
            PhiNode Merge;
            Merge.Output = Scratch;
            Merge.Args = {{0, MedVar::makeUnspecified(16, Arch::X64)}};
            Block.Phis.push_back(Merge);
          } else {
            MedOp Copy;
            Copy.Opcode = NdOp::COPY;
            Copy.Output = Scratch;
            Copy.addInput(MedVar::makeUnspecified(16, Arch::X64));
            Block.Ops.push_back(Copy);
          }
          MedOp Call;
          Call.Opcode = Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
          Call.Addr = Function.Entry + 8;
          Call.addInput(MedVar::makeConst(0x2000, 8));
          const std::vector<MedVar> Arguments = {MedVar::makeConst(19, 8),
                                                 MedVar::makeConst(29, 1)};
          for (const auto &Argument : Arguments)
            Call.addInput(Argument);
          Call.CalleeRegisterArgs = Arguments.size();
          Call.CalleeVectorArgs = HasVectorSummary ? 0 : -1;
          Call.CalleeStackArgs = 0;
          Block.Ops.push_back(Call);
          // Source preparation may no longer have the omitted callee's body
          // or its FP arity map. The published operands remain authoritative.
          for (unsigned Repeat = 0; Repeat < 2; ++Repeat) {
            recoverCallAbi(Function, Arch::X64, {{0x2000, "consumer"}}, &Image);
            ASSERT_EQ(Function.CallInfos.size(), 1u);
            const auto &Recovered = Function.CallInfos.front().Args;
            const bool IndependentVector =
                !HasVectorSummary && Format != BinaryFormat::COFF;
            ASSERT_EQ(Recovered.size(), IndependentVector ? 3u : 2u);
            EXPECT_EQ(Recovered[0], Arguments[0]);
            EXPECT_EQ(Recovered[1], Arguments[1]);
            if (IndependentVector)
              EXPECT_EQ(Recovered[2], Scratch);
          }
        }
}

TEST(SummarizedCallArguments, ScalarCallsExecuteWithoutUnobservedVectorTraps) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = Format;
    Image.Bits = Bitness::Bits64;
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "call_scalar";
    Function.ReturnType = NdType::makeInt(8, false);
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    MedOp Scratch;
    Scratch.Opcode = NdOp::COPY;
    Scratch.Output.Kind = MedVar::Reg;
    Scratch.Output.Id = 1;
    Scratch.Output.SSAVer = 1;
    Scratch.Output.Size = 16;
    Scratch.Output.RegOff = x86reg::XMM0;
    Scratch.Output.TheArch = Arch::X64;
    Scratch.addInput(MedVar::makeUnspecified(16, Arch::X64));
    Block.Ops.push_back(Scratch);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Function.Entry + 4;
    Call.Output.Kind = MedVar::Temp;
    Call.Output.Id = 2;
    Call.Output.SSAVer = 1;
    Call.Output.Size = 8;
    Call.Output.TheArch = Arch::X64;
    Call.addInput(MedVar::makeConst(0x2000, 8));
    Call.addInput(MedVar::makeConst(19, 8));
    Call.addInput(MedVar::makeConst(29, 1));
    Call.CalleeRegisterArgs = 2;
    Call.CalleeVectorArgs = 0;
    Call.CalleeStackArgs = 0;
    Block.Ops.push_back(Call);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Function.Entry + 9;
    Return.addInput(Call.Output);
    Block.Ops.push_back(Return);
    recoverCallAbi(Function, Arch::X64, {{0x2000, "consume_scalar"}}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    ASSERT_EQ(Function.CallInfos.front().Args.size(), 2u);
    llvm::LLVMContext Context;
    MedLLVMEmitter Emitter;
    Emitter.setPreserveUnknownSourceValues(true);
    auto Module = Emitter.emit({Function}, Context, "scalar_only", Arch::X64,
                               {{0x2000, "consume_scalar"}}, &Image, Format);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    ASSERT_NE(Module->getFunction("consume_scalar"), nullptr);
    EXPECT_EQ(Module->getFunction("consume_scalar")->arg_size(), 2u);
    Pipeline::optimizeOrPromoteModule(*Module);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      if (LLVM) {
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, Output, {}));
      } else {
        const std::map<va_t, std::string> Names{{0x2000, "consume_scalar"}};
        MedToHighConverter Converter;
        Converter.setFuncNames(&Names);
        auto High = Converter.convert(Function, Arch::X64);
        ASSERT_TRUE(HighCEmitter().emit({High}, Output));
      }
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      // An independently typed provider rejects an extra argument at compile
      // time and checks both exact-width values and the call's execution.
      const std::string Provider =
          "#include <stdint.h>\nstatic unsigned observed;\n" +
          std::string(LLVM ? "uint64_t consume_scalar(uint64_t a, uint8_t b)"
                           : "int64_t consume_scalar(int64_t a, int b)") +
          R"( {
  ++observed;
  return a == 19 && b == 29 ? UINT64_C(0x123456789ABCDE) : 0;
}
)";
      const std::string Main = R"(
int main(void) {
  return call_scalar() != UINT64_C(0x123456789ABCDE) || observed != 1;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Provider + Source + Main,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}

TEST(CallExitRegisters, SourceEntryRegistersRemainDistinctUnknownValues) {
  for (bool NoOpt : {false, true}) {
    SCOPED_TRACE(NoOpt);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "entry_register_difference";
    Function.ReturnType = NdType::makeInt(8, false);
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    MedVar Left;
    Left.Kind = MedVar::Reg;
    Left.Id = 1;
    Left.Size = 8;
    Left.RegOff = x86reg::RAX;
    Left.TheArch = Arch::X64;
    MedVar Right = Left;
    Right.Id = 2;
    Right.RegOff = x86reg::R10;
    MedOp Difference;
    Difference.Opcode = NdOp::INT_XOR;
    Difference.Output = Left;
    Difference.Output.Id = 3;
    Difference.Output.SSAVer = 1;
    Difference.addInput(Left);
    Difference.addInput(Right);
    Block.Ops.push_back(Difference);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(Difference.Output);
    Block.Ops.push_back(Return);
    llvm::LLVMContext Context;
    MedLLVMEmitter Emitter;
    Emitter.setPreserveUnknownSourceValues(true);
    auto Module = Emitter.emit({Function}, Context);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    if (NoOpt)
      Pipeline::promoteScaffoldingAllocas(*Module);
    else
      Pipeline::optimizeOrPromoteModule(*Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    std::set<const llvm::Function *> Seeds;
    for (const auto &LLVMBlock : *Module->getFunction(Function.Name))
      for (const auto &Instruction : LLVMBlock)
        if (llvm_source_unknown::isValue(&Instruction) &&
            !Instruction.use_empty())
          Seeds.insert(
              llvm::cast<llvm::CallInst>(Instruction).getCalledFunction());
    // The overwritten output seed cannot affect any result. The two incoming
    // registers must not become the same readnone call or an invented zero.
    EXPECT_EQ(Seeds.size(), 2u);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, {}));
    EXPECT_NE(Source.find("no recovered machine state"), std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("return 0;"), std::string::npos) << Source;
  }
}

TEST(SourceImageStorage, LoadedPointersAndOverlappingFieldsKeepOneIdentity) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    constexpr va_t Base = 0x1000, Record = Base + 0x400;
    const uint64_t TextSize = limits::kMaxSingleGlobalEmbedLen + 0x1000;
    const va_t Data = Base + TextSize;
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = Format;
    Segment Text;
    Text.Name = ".text";
    Text.VA = Base;
    Text.Size = Text.FileSz = TextSize;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.resize(Text.Size);
    const uint16_t Header = 7;
    std::memcpy(Text.Data.data() + Record - Base, &Header, sizeof(Header));
    std::memcpy(Text.Data.data() + Record - Base + 8, &Data, sizeof(Data));
    Image.Segments.push_back(std::move(Text));
    Segment Writable;
    Writable.Name = ".data";
    Writable.VA = Data;
    Writable.Size = Writable.FileSz = 32;
    Writable.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Writable.Data.resize(Writable.Size);
    Image.Segments.push_back(std::move(Writable));
    Image.DataInCode.insert(Record);
    Image.DataPtrRelocSlots.insert(Record + 8);
    Image.CodePtrRelocSlots.insert(Record + 16);
    Image.RelocDataAddrs.insert(Data);

    MedFunc Function;
    Function.Entry = Base + 0x100;
    Function.Name = "read_live_record";
    Function.ReturnType = NdType::makeInt(8, false);
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    auto Value = [](int Id, unsigned Size) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = Id;
      V.SSAVer = 1;
      V.Size = Size;
      V.TheArch = Arch::X64;
      return V;
    };
    auto Address = [](va_t VA) {
      return MedVar::makeConst(VA, 8, ConstantAddressProvenance::DataAddress,
                               VA);
    };
    MedVar Parameter = Value(0, 2);
    Parameter.Kind = MedVar::Param;
    Parameter.RegOff = getTargetRegInfo(Arch::X64).integerParamRegs(Format)[0];
    Function.Params.push_back(Parameter);
    auto Add = [&](NdOp Opcode, const MedVar &Out,
                   std::initializer_list<MedVar> Inputs) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = Function.Entry + Block.Ops.size();
      for (const auto &In : Inputs)
        Op.addInput(In);
      Block.Ops.push_back(Op);
    };
    Add(NdOp::LOAD, Value(1, 2), {Address(Record)});
    // A PC-derived data address must retain the original image layout, not
    // the byte offset of a freshly emitted C/LLVM basic-block label.
    Add(NdOp::COPY, Value(6, 8),
        {MedVar::makeConst(Base + 0x180, 8,
                           ConstantAddressProvenance::CodeAddress)});
    Add(NdOp::INT_ADD, Value(7, 8),
        {Value(6, 8), MedVar::makeConst(Data + 2 - (Base + 0x180), 8,
                                        ConstantAddressProvenance::Scalar)});
    Add(NdOp::STORE, {}, {Value(7, 8), Parameter});
    Add(NdOp::LOAD, Value(2, 8), {Address(Record + 8)});
    Add(NdOp::LOAD, Value(3, 8), {Value(2, 8)});
    Add(NdOp::INT_ZEXT, Value(4, 8), {Value(1, 2)});
    Add(NdOp::INT_ADD, Value(5, 8), {Value(3, 8), Value(4, 8)});
    Add(NdOp::LOAD, Value(8, 8), {Address(Record + 16)});
    Add(NdOp::INDIR_CALL, Value(9, 8), {Value(8, 8), Value(5, 8)});
    Block.Ops.back().CalleeRegisterArgs = 1;
    Block.Ops.back().CalleeVectorArgs = 0;
    Block.Ops.back().CalleeStackArgs = 0;
    Add(NdOp::RETURN, {}, {Value(9, 8)});
    recoverCallAbi(Function, Arch::X64, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    ASSERT_EQ(Function.CallInfos.front().Args.size(), 1u);

    {
      auto Relocatable = Image;
      Relocatable.IsRelocatable = true;
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setOriginalImageStorageForSource(true);
      Emitter.setPreserveUnknownSourceValues(true);
      auto Module = Emitter.emit({Function}, Context, "relocatable_source",
                                 Arch::X64, {}, &Relocatable, Format);
      // A relocatable object has no single loaded-image coordinate system.
      // The source option must not bypass relocation identity validation.
      if (Module)
        for (const auto &Global : Module->globals())
          EXPECT_FALSE(llvm_original_image::isMarked(Global));
    }

    for (bool Original : {false, true}) {
      SCOPED_TRACE(Original);
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setOriginalImageStorageForSource(Original);
      Emitter.setPreserveUnknownSourceValues(Original);
      auto Module = Emitter.emit({Function}, Context, "source_image", Arch::X64,
                                 {}, &Image, Format);
      if (!Original) {
        // This mixed object is not a bounded all-pointer table. Standalone
        // reconstruction must still refuse a stale copy of its pointer.
        EXPECT_EQ(Module, nullptr);
        continue;
      }
      ASSERT_NE(Module, nullptr);
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      unsigned Storage = 0;
      for (const auto &Global : Module->globals())
        if (llvm_original_image::isMarked(Global)) {
          ++Storage;
          EXPECT_FALSE(Global.hasInitializer());
          EXPECT_FALSE(Global.isConstant());
        }
      EXPECT_EQ(Storage, 1u);
      Pipeline::optimizeOrPromoteModule(*Module);
      for (bool Only : {false, true}) {
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        ASSERT_TRUE(LLVMCEmitter().emit(
            *Module, OS, {}, nullptr, &Image,
            Only ? Module->getFunction(Function.Name) : nullptr));
        const std::string Prefix = "extern uint8_t ";
        const size_t Start = Source.find(Prefix);
        ASSERT_NE(Start, std::string::npos) << Source;
        const size_t NameStart = Start + Prefix.size();
        const std::string Name =
            Source.substr(NameStart, Source.find('[', NameStart) - NameStart);
        Source +=
            "\nuint8_t " + Name + "[" + std::to_string(TextSize + 32) + "];\n";
        Source += "#define image " + Name + "\n#define data_offset " +
                  std::to_string(TextSize) + "\n";
        Source += R"(
static unsigned calls;
static uint64_t first_target(uint64_t value) { ++calls; return value + 3; }
static uint64_t second_target(uint64_t value) { ++calls; return value + 5; }
int main(void) {
  for (unsigned offset = 0; offset <= 16; offset += 16) {
    uint64_t first = UINT64_C(0x0123456789abcdef);
    uint64_t second = UINT64_C(0xfedcba9876543210);
    __builtin_memcpy(image + data_offset, &first, 8);
    __builtin_memcpy(image + data_offset + 16, &second, 8);
    const uintptr_t relocated = (uintptr_t)(image + data_offset + offset);
    __builtin_memcpy(image + 0x408, &relocated, 8);
    const uintptr_t target = (uintptr_t)(offset ? second_target : first_target);
    __builtin_memcpy(image + 0x410, &target, 8);
    calls = 0;
    const uint16_t header = 7, replacement = 0x97ba;
    __builtin_memcpy(image + 0x400, &header, 2);
    const uint64_t expected = offset ? second :
        ((first & ~UINT64_C(0xffff0000)) | (UINT64_C(0x97ba) << 16));
    if (read_live_record(replacement) != expected + header + (offset ? 5 : 3) ||
        calls != 1) return 1;
    uint16_t stored = 0;
    __builtin_memcpy(&stored, image + data_offset + 2, 2);
    if (stored != replacement) return 2;
  }
  return 0;
}
)";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source, {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
    }
  }
}

TEST(SummarizedCallArguments, RetainsReachingOperandsWithoutSetupWrites) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Indirect : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Indirect);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = Format;
      Image.Bits = Bitness::Bits64;
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.Name = "caller";
      MedBlock Block;
      Block.Id = 0;
      MedOp Call;
      Call.Opcode = Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
      Call.Addr = Function.Entry;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      const std::vector<MedVar> Arguments = {
          MedVar::makeConst(13, 1), MedVar::makeConst(257, 2),
          MedVar::makeConst(65539, 4), MedVar::makeConst(0x100000007, 8)};
      for (const MedVar &Argument : Arguments)
        Call.addInput(Argument);
      // LowToMed published these uses before SSA. Propagation may replace
      // every register copy by its value; no local setup scan may erase them.
      Call.CalleeRegisterArgs = Arguments.size();
      Call.CalleeVectorArgs = 0;
      Call.CalleeStackArgs = 0;
      Block.Ops.push_back(Call);
      Function.Blocks.push_back(std::move(Block));
      std::map<va_t, int> RegisterArity{{0x2000, Arguments.size()}};
      std::map<va_t, int> TotalArity = RegisterArity;
      for (unsigned Repeat = 0; Repeat < 2; ++Repeat) {
        recoverCallAbi(Function, Arch::X64, {{0x2000, "consumer"}}, &Image,
                       &RegisterArity, &TotalArity);
        ASSERT_EQ(Function.CallInfos.size(), 1u);
        EXPECT_EQ(Function.CallInfos.front().Args, Arguments);
      }
    }
}

TEST(SummarizedCallArguments, UnknownRequiredOperandsDoNotBecomeZeroArity) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  MedFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "caller";
  MedBlock Block;
  Block.Id = 0;
  MedOp EarlierCall;
  EarlierCall.Opcode = NdOp::CALL;
  EarlierCall.Addr = Function.Entry;
  EarlierCall.addInput(MedVar::makeConst(0x3000, 8));
  EarlierCall.CalleeRegisterArgs = 0;
  EarlierCall.CalleeStackArgs = 0;
  Block.Ops.push_back(EarlierCall);
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = Function.Entry + 5;
  Call.addInput(MedVar::makeConst(0x2000, 8));
  const MedVar Unknown = MedVar::makeUnspecified(8, Arch::X64);
  Call.addInput(Unknown);
  Call.addInput(MedVar::makeConst(27, 8));
  Call.CalleeRegisterArgs = 2;
  Call.CalleeStackArgs = 0;
  Block.Ops.push_back(Call);
  Function.Blocks.push_back(std::move(Block));
  std::map<va_t, int> RegisterArity{{0x2000, 2}};
  std::map<va_t, int> TotalArity = RegisterArity;
  recoverCallAbi(Function, Arch::X64, {{0x2000, "consumer"}}, &Image,
                 &RegisterArity, &TotalArity);
  ASSERT_EQ(Function.CallInfos.size(), 2u);
  const auto &Arguments = Function.CallInfos.back().Args;
  ASSERT_EQ(Arguments.size(), 2u);
  EXPECT_EQ(Arguments.front(), Unknown);
  EXPECT_EQ(Arguments.back(), Call.Inputs[2]);
}

TEST(SummarizedCallArguments, UnreadRegisterTailsDoNotBecomeArguments) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Count : {0u, 1u, 3u}) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Count);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = Format;
      Image.Bits = Bitness::Bits64;
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.Name = "caller";
      MedBlock Block;
      Block.Id = 0;
      const auto Registers =
          getTargetRegInfo(Arch::X64).integerParamRegs(Format);
      for (unsigned I = 0; I < Registers.size(); ++I) {
        MedOp Setup;
        Setup.Opcode = NdOp::COPY;
        Setup.Output.Kind = MedVar::Reg;
        Setup.Output.TheArch = Arch::X64;
        Setup.Output.Id = I + 1;
        Setup.Output.SSAVer = 1;
        Setup.Output.Size = 8;
        Setup.Output.RegOff = Registers[I];
        Setup.addInput(MedVar::makeConst(100 + I, 8));
        Block.Ops.push_back(Setup);
      }
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = 0x1010;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      for (unsigned I = 0; I < Count; ++I)
        Call.addInput(MedVar::makeConst(7 + I, 8));
      Call.CalleeRegisterArgs = Count;
      Call.CalleeStackArgs = 0;
      Block.Ops.push_back(Call);
      Function.Blocks.push_back(std::move(Block));
      std::map<va_t, int> Arity{{0x2000, Count}};
      recoverCallAbi(Function, Arch::X64, {{0x2000, "consumer"}}, &Image,
                     &Arity, &Arity);
      ASSERT_EQ(Function.CallInfos.size(), 1u);
      EXPECT_EQ(Function.CallInfos.front().Args,
                std::vector<MedVar>(Call.Inputs.begin() + 1,
                                    Call.Inputs.begin() + Call.NumInputs));
    }
}

TEST(SummarizedCallArguments, LaterStackParametersKeepUnreadRegisterPositions) {
  for (unsigned Count : {0u, 1u, 3u, 4u})
    for (bool Stored : {false, true})
      for (bool Scratch : {false, true}) {
        SCOPED_TRACE(Count);
        SCOPED_TRACE(Stored);
        SCOPED_TRACE(Scratch);
        BinaryImage Image;
        Image.Arch = Arch::X64;
        Image.Format = BinaryFormat::COFF;
        Image.Bits = Bitness::Bits64;
        MedFunc Function;
        Function.Entry = 0x1000;
        Function.Name = "caller";
        MedBlock Block;
        Block.Id = 0;
        const auto Register = [](uint64_t Offset, int Version) {
          MedVar Value;
          Value.Kind = MedVar::Reg;
          Value.TheArch = Arch::X64;
          Value.Id = Offset / 8 + 1;
          Value.RegOff = Offset;
          Value.SSAVer = Version;
          Value.Size = 8;
          return Value;
        };
        const auto Registers =
            getTargetRegInfo(Arch::X64).integerParamRegs(Image.Format);
        if (Scratch)
          for (unsigned I = Count; I < Registers.size(); ++I) {
            MedOp Setup;
            Setup.Opcode = NdOp::COPY;
            Setup.Output = Register(Registers[I], 1);
            Setup.addInput(MedVar::makeConst(100 + I, 8));
            Block.Ops.push_back(Setup);
          }
        const auto Pointer = MedVar::makeConst(0x3000, 8);
        if (Stored) {
          MedOp Address;
          Address.Opcode = NdOp::INT_ADD;
          Address.Output.Kind = MedVar::Temp;
          Address.Output.Id = 100;
          Address.Output.SSAVer = 1;
          Address.Output.Size = 8;
          Address.Output.TheArch = Arch::X64;
          Address.addInput(Register(x86reg::RSP, 0));
          Address.addInput(MedVar::makeConst(32, 8));
          Block.Ops.push_back(Address);
          MedOp Store;
          Store.Opcode = NdOp::STORE;
          Store.addInput(Address.Output);
          Store.addInput(Pointer);
          Block.Ops.push_back(Store);
        }
        MedOp Call;
        Call.Opcode = NdOp::CALL;
        Call.Addr = 0x1010;
        Call.addInput(MedVar::makeConst(0x2000, 8));
        for (unsigned I = 0; I < Count; ++I)
          Call.addInput(I ? MedVar::makeConst(7 + I, 8)
                          : MedVar::makeUnspecified(8, Arch::X64));
        Call.CalleeRegisterArgs = Count;
        Call.CalleeVectorArgs = 0;
        // Memory reached through an incoming pointer can leave the early
        // stack summary unknown. The recovered callee still owns five slots.
        Call.CalleeStackArgs = -1;
        Block.Ops.push_back(Call);
        Function.Blocks.push_back(std::move(Block));
        std::map<va_t, int> RegisterArity{{0x2000, 4}};
        std::map<va_t, int> TotalArity{{0x2000, 5}};
        for (unsigned Repeat = 0; Repeat < 2; ++Repeat) {
          recoverCallAbi(Function, Arch::X64, {{0x2000, "consumer"}}, &Image,
                         &RegisterArity, &TotalArity);
          ASSERT_EQ(Function.CallInfos.size(), 1u);
          const auto &Arguments = Function.CallInfos.front().Args;
          ASSERT_EQ(Arguments.size(), 5u);
          for (unsigned I = 0; I < 4; ++I)
            EXPECT_EQ(Arguments[I],
                      I < Count ? Call.Inputs[I + 1] : MedVar::makeConst(0, 8));
          EXPECT_EQ(Arguments[4],
                    Stored ? Pointer : MedVar::makeUnspecified(8, Arch::X64));
        }
      }
}

TEST(SummarizedCallArguments, CountOnlyContractsStillReadTheirSetup) {
  for (Arch Architecture : {Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Architecture));
    BinaryImage Image;
    Image.Arch = Architecture;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Architecture == Arch::ARM ? Bitness::Bits32 : Bitness::Bits64;
    const auto &Registers = getTargetRegInfo(Architecture);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "caller";
    MedBlock Block;
    Block.Id = 0;
    MedOp Setup;
    Setup.Opcode = NdOp::COPY;
    Setup.Output.Kind = MedVar::Reg;
    Setup.Output.TheArch = Architecture;
    Setup.Output.Id = 1;
    Setup.Output.SSAVer = 1;
    Setup.Output.Size = Registers.PointerSize;
    Setup.Output.RegOff = Registers.integerParamRegs(Image.Format).front();
    Setup.addInput(MedVar::makeConst(42, Registers.PointerSize));
    Block.Ops.push_back(Setup);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Function.Entry + 4;
    Call.addInput(MedVar::makeConst(0x2000, Registers.PointerSize));
    Call.CalleeRegisterArgs = 1;
    Call.CalleeStackArgs = 0;
    Block.Ops.push_back(Call);
    Function.Blocks.push_back(std::move(Block));
    std::map<va_t, int> RegisterArity{{0x2000, 1}};
    std::map<va_t, int> TotalArity = RegisterArity;
    recoverCallAbi(Function, Architecture, {{0x2000, "consumer"}}, &Image,
                   &RegisterArity, &TotalArity);
    ASSERT_EQ(Function.CallInfos.size(), 1u);
    ASSERT_EQ(Function.CallInfos.front().Args.size(), 1u);
    EXPECT_EQ(Function.CallInfos.front().Args.front(), Setup.Inputs[0]);
  }
}

TEST(SummarizedCallArguments, PropagatedOperandsExecuteWithTheirExactWidths) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = Format;
    Image.Bits = Bitness::Bits64;
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "call_values";
    Function.ReturnType = NdType::makeInt(8, false);
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Function.Entry;
    Call.Output.Kind = MedVar::Temp;
    Call.Output.Id = 1;
    Call.Output.SSAVer = 1;
    Call.Output.Size = 8;
    Call.Output.TheArch = Arch::X64;
    Call.addInput(MedVar::makeConst(0x2000, 8));
    Call.addInput(MedVar::makeConst(0xD3, 1));
    Call.addInput(MedVar::makeConst(0xA157, 2));
    Call.addInput(MedVar::makeConst(0x87654321, 4));
    Call.addInput(MedVar::makeConst(0xFEDCBA9876543210, 8));
    Call.CalleeRegisterArgs = 4;
    Call.CalleeVectorArgs = 0;
    Call.CalleeStackArgs = 0;
    Block.Ops.push_back(Call);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Function.Entry + 5;
    Return.addInput(Call.Output);
    Block.Ops.push_back(Return);
    Function.Blocks.push_back(std::move(Block));
    std::map<va_t, int> RegisterArity{{0x2000, 4}};
    std::map<va_t, int> TotalArity = RegisterArity;
    recoverCallAbi(Function, Arch::X64, {{0x2000, "consume_values"}}, &Image,
                   &RegisterArity, &TotalArity);
    ASSERT_TRUE(Function.Params.empty());
    llvm::LLVMContext Context;
    auto Module =
        MedLLVMEmitter().emit({Function}, Context, "bound_operands", Arch::X64,
                              {{0x2000, "consume_values"}}, &Image, Format);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    const auto *Callee = Module->getFunction("consume_values");
    ASSERT_TRUE(Callee);
    ASSERT_EQ(Callee->arg_size(), 4u);
    const unsigned Widths[] = {8, 16, 32, 64};
    for (unsigned I = 0; I < 4; ++I)
      EXPECT_TRUE(
          Callee->getFunctionType()->getParamType(I)->isIntegerTy(Widths[I]));
    for (bool Optimize : {false, true}) {
      SCOPED_TRACE(Optimize);
      if (Optimize)
        Pipeline::optimizeOrPromoteModule(*Module);
      else
        Pipeline::promoteScaffoldingAllocas(*Module);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, Output, {}));
      const std::string Oracle = R"(
static unsigned observed;
uint64_t consume_values(uint8_t a, uint16_t b, uint32_t c, uint64_t d) {
  ++observed;
  return a == 0xD3 && b == 0xA157 && c == UINT32_C(0x87654321) &&
         d == UINT64_C(0xFEDCBA9876543210) ? UINT64_C(0x123456789ABCDE) : 0;
}
int main(void) {
  return call_values() != UINT64_C(0x123456789ABCDE) || observed != 1;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}

constexpr va_t Text = 0x140001000;
constexpr va_t Iat = 0x140003000;

/// Execute the original fixture at a fresh mapping. Its observed return word
/// must have the same instruction-relative offset as the fixed-image source.
/// The two imported providers, when present, also check the caller's string.
/// A scalar-result fixture leaves the return word itself unobserved.
std::string nativeReturnPCOracle(llvm::ArrayRef<uint8_t> Code, va_t ReturnPC,
                                 bool Windows, bool Imports,
                                 std::optional<uint64_t> ScalarResult = {}) {
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  Out << "\n#if defined(__linux__) && defined(__x86_64__)\n"
         "#include <sys/mman.h>\n#include <string.h>\n";
  if (Imports) {
    const char *ABI = Windows ? "__attribute__((ms_abi)) " : "";
    Out << "static " << ABI
        << "int machine_rand(void) { return spill_provider(); }\n"
        << "static " << ABI
        << "size_t machine_strlen(const char *p) {\n"
           "  if (p[0] != 97 || p[1] != 0) __builtin_trap();\n"
           "  return spill_strlen_provider(p);\n}\n";
  }
  Out << "static int check_native_return_pc(void) {\n"
         "  static const uint8_t original[] = {";
  for (uint8_t Byte : Code)
    Out << unsigned(Byte) << ',';
  const size_t Bytes = std::max<size_t>(Code.size(), Iat - Text + 16);
  Out << "};\n  const size_t size = " << Bytes
      << ";\n"
         // UBSan probes for a compiled-function signature before an indirect
         // target. Keep that prefix mapped for this raw machine-code entry.
         "  uint8_t *mapping = mmap(0, size + 16, PROT_READ | PROT_WRITE | "
         "PROT_EXEC,\n"
         "      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);\n"
         "  if (mapping == MAP_FAILED) return 1;\n"
         "  uint8_t *code = mapping + 16;\n"
         "  memcpy(code, original, sizeof(original));\n";
  if (Imports)
    Out << "  uintptr_t random = (uintptr_t)machine_rand;\n"
           "  uintptr_t reader = (uintptr_t)machine_strlen;\n"
           "  memcpy(code + "
        << Iat - Text << ", &random, 8);\n"
        << "  memcpy(code + " << Iat - Text + 8
        << ", &reader, 8);\n"
           "  calls = 0;\n";
  Out << "  __builtin___clear_cache((char *)code, (char *)code + size);\n"
         "  uint64_t actual = ((uint64_t ("
      << (Windows ? "__attribute__((ms_abi)) " : "")
      << "*)(void))code)();\n"
         "  int bad = actual != ";
  if (ScalarResult)
    Out << *ScalarResult;
  else
    Out << "(uintptr_t)code + " << ReturnPC - Text;
  Out << (Imports ? " || calls != 2" : "") << ";\n";
  if (Imports)
    Out << "  calls = 0;\n";
  Out << "  if (munmap(mapping, size + 16)) return 1;\n  return bad;\n}\n"
         "#else\nstatic int check_native_return_pc(void) { return 0; }\n"
         "#endif\n";
  return Source;
}

void put(std::vector<uint8_t> &Code, va_t At, std::vector<uint8_t> Bytes) {
  std::copy(Bytes.begin(), Bytes.end(), Code.begin() + (At - Text));
}

std::vector<uint8_t> rel32(va_t Next, va_t To) {
  const uint32_t Delta = static_cast<uint32_t>(To - Next);
  return {static_cast<uint8_t>(Delta), static_cast<uint8_t>(Delta >> 8),
          static_cast<uint8_t>(Delta >> 16), static_cast<uint8_t>(Delta >> 24)};
}

/// The slot of import \p Index.
constexpr va_t slot(size_t Index) { return Iat + 8 * Index; }

/// `call [rip + Slot]`, or `jmp` when \p Jump, at \p At.
std::vector<uint8_t> throughSlot(va_t At, va_t Slot, bool Jump = false) {
  std::vector<uint8_t> Bytes = {0xFF, static_cast<uint8_t>(Jump ? 0x25 : 0x15)};
  for (uint8_t B : rel32(At + 6, Slot))
    Bytes.push_back(B);
  return Bytes;
}

/// `sub rsp, 28h`, the calls \p Calls, `add rsp, 28h` and `ret`: a function
/// that passes its own argument registers on to each callee.  The first call
/// starts 4 bytes in.
std::vector<uint8_t> framed(const std::vector<std::vector<uint8_t>> &Calls) {
  std::vector<uint8_t> Bytes = {0x48, 0x83, 0xEC, 0x28};
  for (const auto &Call : Calls)
    Bytes.insert(Bytes.end(), Call.begin(), Call.end());
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x28, 0xC3})
    Bytes.push_back(B);
  return Bytes;
}

/// A PE32+ image with \p Code at Text, the given function symbols, and the
/// msvcrt.dll imports \p Imports in consecutive slots at Iat.
BinaryImage
makeImage(std::vector<uint8_t> Code,
          const std::vector<std::pair<va_t, const char *>> &Functions,
          const std::vector<const char *> &Imports) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  // With no base relocations the image runs at its preferred base, as the
  // COFF loader decides; a test that adds relocations says otherwise.
  Img.LoadsAtLinkAddress = true;
  Img.Entry = Text;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = Text;
  Seg.Size = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Code);
  Img.Segments.push_back(std::move(Seg));
  Segment Idata;
  Idata.Name = ".idata";
  Idata.VA = Iat;
  Idata.Size = Idata.FileSz = 8 * Imports.size();
  Idata.Data.resize(Idata.Size);
  Idata.Flags = SegmentFlags::Readable;
  Img.Segments.push_back(std::move(Idata));
  for (size_t I = 0; I < Imports.size(); ++I) {
    Import Imp;
    Imp.Module = "msvcrt.dll";
    Imp.Name = Imports[I];
    Imp.IATAddr = slot(I);
    Img.Imports.push_back(std::move(Imp));
  }
  for (const auto &[Entry, Name] : Functions) {
    Symbol Function = Symbol::makeFunc(Entry);
    Function.Name = Name;
    Img.Symbols.push_back(std::move(Function));
  }
  return Img;
}

PipelineResult run(const BinaryImage &Img, llvm::LLVMContext &Ctx,
                   std::set<va_t> Entries) {
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = std::move(Entries);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  return Result;
}

// The last scalar computed in XMM0 is stored through the argument. The
// caller consumes RAX, even when the callee is outside the selection.
TEST(Win64CallContract, AStoredFloatDoesNotDisplaceTheObservedInteger) {
  constexpr va_t UseFloat = Text + 0x20;
  constexpr va_t Target = Text + 0x80;
  std::vector<uint8_t> Code(0xa0);
  put(Code, Text,
      {0x48, 0x83, 0xec, 0x28, // sub rsp, 40
       0xe8, 0x77, 0, 0, 0,    // call worker
       0x48, 0x83, 0xc0, 3,    // add rax, 3
       0x48, 0x83, 0xc4, 0x28, 0xc3});
  put(Code, UseFloat,
      {0x48, 0x83, 0xec, 0x28, 0xe8, 0x57, 0, 0, 0, // call worker
       0xf3, 0x0f, 0x58, 0xc0,                      // addss xmm0, xmm0
       0x48, 0x83, 0xc4, 0x28, 0xc3});
  put(Code, Target,
      {0x48, 0x8b, 0x41, 8,       // mov rax, [rcx+8]
       0xf3, 0x0f, 0x10, 1,       // movss xmm0, [rcx]
       0xf3, 0x0f, 0x58, 0xc0,    // addss xmm0, xmm0
       0xf3, 0x0f, 0x11, 0x41, 4, // movss [rcx+4], xmm0
       0xc3});
  auto Image = makeImage(Code,
                         {{Text, "take_word"},
                          {UseFloat, "take_scalar"},
                          {Target, "store_scaled"}},
                         {});
  const auto &Regs = getTargetRegInfo(Image.Arch);
  for (bool LLVM : {false, true}) {
    PipelineAnalysisCache Cache;
    // Reuse the same conversion across two different caller selections.
    enum Selection { Together, IntegerOnly, FloatOnly, ReuseInteger };
    for (Selection Run : {Together, IntegerOnly, FloatOnly, ReuseInteger}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(Run);
      const bool Floating = Run == FloatOnly;
      const va_t Entry = Floating ? UseFloat : Text;
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      Options.AnalysisCache = &Cache;
      Options.OnlyFunctionEntries = {Entry};
      if (Run == Together)
        Options.OnlyFunctionEntries.insert(Target);
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      bool Checked = false;
      for (const MedFunc &Function : Result.MedFuncs)
        if (Function.Entry == Entry)
          for (const MedBlock &Block : Function.Blocks)
            for (const MedOp &Op : Block.Ops)
              if (Op.Opcode == NdOp::CALL) {
                Checked = true;
                EXPECT_EQ(Op.CalleeFloatReturnBytes, Floating ? 4u : 0u);
                EXPECT_EQ(Op.Output.RegOff,
                          Floating ? Regs.FPReturnReg : Regs.IntReturnReg);
              }
      EXPECT_TRUE(Checked);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      }
      EXPECT_EQ(Source.find("__builtin_trap("), std::string::npos) << Source;
      if (Run == ReuseInteger)
        source_call_execution_test::compileAndRun(Source + R"C(
struct input { float value, doubled; uint64_t number; };
__typeof__(store_scaled(0)) store_scaled(void *p) {
    struct input *in = p;
    in->doubled = in->value * 2;
    return in->number;
}
int main(void) {
    struct input arg = {1.75f, 0, UINT64_C(0x123456789abcdef)};
    uint64_t got = take_word((uintptr_t)&arg);
    return got != arg.number + 3 || arg.doubled != 3.5f;
}
)C",
                                                  {"-O2"});
    }
  }
}

TEST(Win64CallContract, ATableCallForwardsAnUntouchedScalarInItsOwnSlot) {
  // The fifth argument establishes all four register positions. There
  // is no instruction that reads the floating input before the call.
  class Declaration final : public NullDebugContext {
  public:
    FunctionSym F;
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t At) const override {
      if (At == F.Addr)
        return F;
      return std::nullopt;
    }
    std::optional<FunctionSym> resolveCallSignature(va_t At) const override {
      return resolveFunction(At);
    }
  };
  for (bool First : {false, true}) {
    SCOPED_TRACE(First);
    const char *Name = First ? "pass_first" : "pass_last";
    const unsigned Position = First ? 0 : 3;
    const auto Word = NdType::makeInt(8, false);
    const auto Table = NdType::makePtr(NdType::makeVoid());
    const auto Scalar = NdType::makeFloat(First ? 8 : 4);
    Declaration Debug;
    Debug.F.Name = Name;
    Debug.F.Addr = Text;
    Debug.F.StatesCall = true;
    Debug.F.ReturnType = Word;
    Debug.F.Params = {{"", First ? Scalar : Table},
                      {"", First ? Table : Word},
                      {"", Word},
                      {"", First ? Word : Scalar}};
    std::vector<uint8_t> Code = {0x48, 0x83, 0xEC, 56}; // sub rsp,56
    if (First)
      Code.insert(Code.end(), {0x48, 0x8B, 0x02,          // mov rax,[rdx]
                               0x41, 0xB9, 29, 0, 0, 0}); // mov r9d,29
    else
      Code.insert(Code.end(), {0x48, 0x8B, 0x01,           // mov rax,[rcx]
                               0xBA, 7, 0, 0, 0});         // mov edx,7
    Code.insert(Code.end(), {0x41, 0xB8, 17,   0,  0,   0, // mov r8d,17
                             0xC7, 0x44, 0x24, 32, 37,  0, 0, 0, // [rsp+32]=37
                             0xFF, 0x50, 8,                      // call [rax+8]
                             0x48, 0x83, 0xC4, 56, 0xC3}); // add rsp,56; ret
    const auto Img = makeImage(Code, {{Text, Name}}, {});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Ctx;
      PipelineOptions Opts;
      Opts.EmitDumpOutput = false;
      Opts.LiftMode = Opts.SourceProjection = LLVM;
      auto Result = Pipeline().run(Img, Ctx, Opts, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_TRUE(Result.CallEntryFloatingArguments.count(Text));
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &F = Result.MedFuncs.front();
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      ASSERT_EQ(Call.Args.size(), 5u);
      EXPECT_EQ(Call.Args[Position].Kind, MedVar::Param);
      EXPECT_EQ(
          Call.Args[Position].RegOff,
          getTargetRegInfo(Img.Arch).floatingParamRegs(Img.Format)[Position]);
      ASSERT_EQ(Call.ArgReadBytes.size(), 5u);
      EXPECT_EQ(Call.ArgReadBytes[Position], Scalar->Size);
      CEmitterOptions C;
      C.TheArch = Img.Arch;
      C.Format = Img.Format;
      C.Image = &Img;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM)
        ASSERT_TRUE(
            LLVMCEmitter().emit(*Result.LlvmModule, Out, C, &Debug, &Img));
      else
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C, &Debug));
      Out.flush();
      const char *Check = First ? R"C(
static uint64_t check(double value, uint64_t self, uint64_t k,
                      uint64_t n, uint32_t last) {
  return value == -13.25 && self && k == 17 && n == 29 && last == 37;
}
int main(void) {
  uint64_t callbacks[] = {0, (uintptr_t)check};
  uint64_t *table = callbacks;
  return pass_first(-13.25, &table, 0, 0) != 1;
}
)C"
                                : R"C(
static uint64_t check(uint64_t self, uint64_t n, uint64_t k,
                      float value, uint32_t last) {
  return self && n == 7 && k == 17 && value == 3.125f && last == 37;
}
int main(void) {
  uint64_t callbacks[] = {0, (uintptr_t)check};
  uint64_t *table = callbacks;
  return pass_last(&table, 0, 0, 3.125f) != 1;
}
)C";
      for (const char *Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Check, {Level, "-fno-strict-aliasing"});
    }
  }
}

// The generated floating-point helpers use x86 intrinsics, including MXCSR
// access. On Apple silicon compile those sources for the translated process.
llvm::SmallVector<llvm::StringRef, 4> x86FloatingPointTargetFlags() {
#if defined(__APPLE__) && defined(__aarch64__)
  return {"-arch", "x86_64"};
#else
  return {};
#endif
}

TEST(Win64CallContract, AMathImportNoHeaderDeclaresTakesItsFloat) {
  // An MSVC image's UCRT math names `log` by its import alone, and no
  // header NeverD reads declares it for COFF: each call passed it no
  // argument, the double in XMM0 being no integer register a Win64 call
  // takes by position.  Its arity table types it (arityFloatPrototype), on
  // both routes and through a thunk too.
  //   f:     sub rsp, 28h; call [__imp_log]; add rsp, 28h; ret
  //   thunk: jmp [__imp_log]
  //   g:     sub rsp, 28h; addsd xmm0, xmm0; call thunk; add rsp, 28h; ret
  constexpr va_t F = Text;
  constexpr va_t Thunk = Text + 0x20;
  constexpr va_t G = Text + 0x40;
  std::vector<uint8_t> Code(0x60, 0xCC);
  const auto Put = [&](va_t At, const std::vector<uint8_t> &Bytes) {
    std::copy(Bytes.begin(), Bytes.end(), Code.begin() + (At - Text));
  };
  Put(F, framed({throughSlot(F + 4, slot(0))}));
  Put(Thunk, throughSlot(Thunk, slot(0), /*Jump=*/true));
  std::vector<uint8_t> CallThunk = {0xF2, 0x0F, 0x58, 0xC0, 0xE8};
  for (uint8_t B : rel32(G + 13, Thunk))
    CallThunk.push_back(B);
  Put(G, framed({CallThunk}));
  const BinaryImage Img = makeImage(Code, {{F, "f"}, {G, "g"}}, {"log"});
  const auto TargetFlags = x86FloatingPointTargetFlags();
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.LiftMode = LLVM;
    const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM)
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions));
    else
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
    Out.flush();
    EXPECT_EQ(Source.find("log()"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    // LLVM C keeps a whole vector register a function passes on as its
    // parameter, which a double does not convert to: its text compiles, and
    // HighC's runs.
    if (LLVM) {
      EXPECT_NE(Source.find("log(fp_"), std::string::npos) << Source;
      source_call_execution_test::checkSyntax(Source, TargetFlags);
      continue;
    }
    auto LinkFlags = TargetFlags;
#if defined(__linux__)
    LinkFlags.push_back("-Wl,--no-as-needed");
#endif
#ifndef _WIN32
    LinkFlags.push_back("-lm");
#endif
    source_call_execution_test::compileAndRun(Source + R"C(
#include <math.h>
int main(void) {
  return fabs(f(2.718281828459045) - 1.0) > 1e-12 ||
         fabs(g(1.3591409142295225) - 1.0) > 1e-12;
}
)C",
                                              LinkFlags);
  }
}

TEST(Win64CallContract, StackTransportedIntegerWinsOverAScratchFloat) {
  for (unsigned Mode = 0; Mode != 3; ++Mode)
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      const bool Windows = Format == BinaryFormat::COFF;
      // Save the integer argument, compute an unused double in XMM0, then
      // return the saved integer through RAX. POP is not a register restore.
      std::vector<uint8_t> Code = {
          uint8_t(Windows ? 0x51 : 0x57), 0xf2, 0x48, 0x0f, 0x2a,
          uint8_t(Windows ? 0xc1 : 0xc7), 0x58, 0xc3};
      if (Mode == 1) {
        // sub rsp,8; pxor xmm0,xmm0; cvtsi2ss xmm0,ecx/edi;
        // vcvtps2ph [rsp],xmm0,0; pop rax; ret. A memory intrinsic
        // supplies the integer result even with no ordinary STORE in MedIR.
        Code = {0x48, 0x83, 0xec, 8,    0x66, 0x0f,
                0xef, 0xc0, 0xf3, 0x0f, 0x2a, uint8_t(Windows ? 0xc1 : 0xc7),
                0xc4, 0xe3, 0x79, 0x1d, 0x04, 0x24,
                0,    0x58, 0xc3};
      } else if (Mode == 2) {
        // push rcx/rdi; vcvtph2ps xmm0,[rsp]; pop rax; ret. Reading
        // floating values from the slot does not change its saved bytes.
        Code = {uint8_t(Windows ? 0x51 : 0x57),
                0xc4,
                0xe2,
                0x79,
                0x13,
                0x04,
                0x24,
                0x58,
                0xc3};
      }
      auto Image = makeImage(Code, {{Text, "wrap"}}, {});
      Image.Format = Format;
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message() << Mode << ':' << unsigned(Format)
                                          << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.SourceProjection = true;
          Options.LiftMode = LLVM;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          ASSERT_EQ(Result.MedFuncs.size(), 1u);
          ASSERT_TRUE(Result.MedFuncs.front().ReturnType);
          ASSERT_EQ(Result.MedFuncs.front().ReturnType->Kind, NdTypeKind::Int);
          EXPECT_EQ(Result.MedFuncs.front().ReturnType->Size, 8u);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Format;
          COptions.Image = &Image;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions));
          } else
            ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
#if defined(__linux__) && defined(__x86_64__)
          std::string Oracle;
          llvm::raw_string_ostream Native(Oracle);
          Native << R"(
#include <string.h>
#include <sys/mman.h>
int main(void) {
  static const int64_t inputs[] = {
    0, 1, -1, INT32_MIN, INT32_MAX, INT64_MIN, INT64_MAX,
    0x123456789abcdef, -0x123456789abcdef
  };
  static const uint8_t original[] = {)";
          for (uint8_t Byte : Code)
            Native << unsigned(Byte) << ',';
          Native << R"(};
  uint8_t *mapping = mmap(0, sizeof(original) + 16,
                          PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  int failed = 0;
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
    int64_t expected = ((int64_t ()";
          if (Windows)
            Native << "__attribute__((ms_abi)) ";
          Native << R"(*)(int64_t))code)(inputs[i]);
    int64_t actual = wrap(inputs[i]);
    failed |= actual != expected;
  }
  return munmap(mapping, sizeof(original) + 16) != 0 || failed;
}
)";
          if (Mode == 0 || (__builtin_cpu_supports("avx") &&
                            __builtin_cpu_supports("f16c"))) {
            for (llvm::StringRef Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  "#define _GNU_SOURCE\n" + Source + Oracle,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
          } else {
            RecordProperty("native_f16c_integer_return_execution",
                           "requires AVX and F16C");
          }
#else
          RecordProperty("native_x64_integer_return_execution",
                         "requires Linux x86-64");
#endif
        }
    }
}

TEST(Win64CallContract, ImmutableNoReturnSlotsEndBothSourcePaths) {
  constexpr va_t Target = Text + 0x80;
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    SCOPED_TRACE(Mutation);
    std::vector<uint8_t> Code(0x90, 0xCC);
    put(Code, Text,
        {0x48, 0x83, 0xEC, 0x28, // sub rsp,40
         0x85, 0xC9,             // test ecx,ecx
         0x74, 7});              // je normal
    put(Code, Text + 8, throughSlot(Text + 8, Iat));
    put(Code, Text + 15, {0xB8, 37, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, Target,
        {0x0F, 0x0B}); // abort's named body is independently terminal
    auto Image =
        makeImage(Code, {{Text, "loaded_noreturn"}, {Target, "abort"}}, {});
    Symbol SlotSymbol;
    SlotSymbol.Name = "stop_callback";
    SlotSymbol.Addr = Iat;
    SlotSymbol.Size = 8;
    Image.Symbols.push_back(SlotSymbol);
    auto &Data = Image.Segments.back();
    Data.Name = ".rdata";
    Data.Size = Data.FileSz = 8;
    Data.Data.resize(8);
    for (unsigned I = 0; I != 8; ++I)
      Data.Data[I] = static_cast<uint8_t>(Target >> (I * 8));
    for (auto &Segment : Image.Segments) {
      Segment.FileSz = Segment.Size;
      Section Section;
      Section.Name = Segment.Name;
      Section.VA = Segment.VA;
      Section.Flags = Segment.Flags;
      Section.Size = Section.FileSz = Segment.Size;
      Image.Sections.push_back(Section);
    }
    Image.CodePtrRelocSlots.insert(Iat);
    Image.BaseRelocations.push_back({Iat, 10}); // IMAGE_REL_BASED_DIR64
    Image.LoadsAtLinkAddress = false;
    if (Mutation == 1) {
      Data.Flags = Data.Flags | SegmentFlags::Writable;
      Image.Sections.back().Flags = Data.Flags;
    } else if (Mutation == 2)
      Image.BaseRelocations.clear();
    else if (Mutation == 3)
      Image.BaseRelocations.push_back({Iat, 10});
    else if (Mutation == 4)
      Image.DataPtrRelocSlots.insert(Iat);
    else if (Mutation == 5)
      Image.UserNoReturn[Target] = false;
    else if (Mutation == 6)
      Image.UserNoReturn[Iat] = false;
    else if (Mutation == 7)
      Image.Segments.push_back(Data);
    const bool Expected = Mutation == 0;
    libc::NoReturnTargetIndex Index(Image);
    EXPECT_EQ(libc::isNoReturnLoadedTarget(Image, Iat), Expected);
    EXPECT_EQ(libc::isNoReturnLoadedTarget(Image, Iat, &Index), Expected);
    // Storage's loaded target never gives a direct call into data its ABI.
    EXPECT_FALSE(libc::isNoReturnTarget(Image, Iat, &Index));
    if (!Expected)
      continue;
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      bool Found = false;
      for (const auto &Function : Result.LowFuncs)
        if (Function.Entry == Text)
          for (const auto &Block : Function.Blocks)
            for (const auto &Instruction : Block.InstructionBoundaries)
              if (Instruction.Address == Text + 8) {
                Found = true;
                EXPECT_TRUE(hasLowInstructionControlFlag(
                    Instruction.ControlFlags,
                    LowInstructionControlFlag::NoReturn));
                EXPECT_EQ(Block.EndAddr, Text + 14);
              }
      ASSERT_TRUE(Found);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions)
               : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
      const std::string Oracle = R"(
extern _Noreturn void _Exit(int);
/* A recognized libc call uses the host C name; an address-only target keeps
   the PE symbol. Darwin needs both spellings because C names gain an _. */
_Noreturn void abort(void) { _Exit(0); }
#if defined(__APPLE__)
_Noreturn void raw_stop_provider(void) __asm__("abort");
_Noreturn void raw_stop_provider(void) { _Exit(0); }
#endif
int main(void) {
  if (loaded_noreturn(0) != 37) return 1;
  loaded_noreturn(1);
  return 2;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}

TEST(Win64CallContract, RelocatedCallbacksBindTheFinalExternalIdentifier) {
  for (const char *TargetName : {"callback.target", "callback_target"}) {
    SCOPED_TRACE(TargetName);
    constexpr va_t Target = Text + 0x80, Address = Text + 0x40;
    std::vector<uint8_t> Code(0x90, 0xCC);
    // Save the direct result, then invoke the same routine through its slot.
    std::vector<uint8_t> Caller = {0x53, 0x48, 0x83, 0xEC, 0x20, 0xE8};
    const auto Direct = rel32(Text + Caller.size() + 4, Target);
    Caller.insert(Caller.end(), Direct.begin(), Direct.end());
    Caller.insert(Caller.end(), {0x48, 0x89, 0xC3});
    const auto Indirect = throughSlot(Text + Caller.size(), Iat);
    Caller.insert(Caller.end(), Indirect.begin(), Indirect.end());
    Caller.insert(Caller.end(),
                  {0x48, 0x01, 0xD8, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> GetAddress = {0x48, 0x8D, 0x05};
    const auto Displacement = rel32(Address + 7, Target);
    GetAddress.insert(GetAddress.end(), Displacement.begin(),
                      Displacement.end());
    GetAddress.push_back(0xC3);
    put(Code, Address, GetAddress);
    put(Code, Target, {0x48, 0xC7, 0xC0, 37, 0, 0, 0, 0xC3});
    auto Image = makeImage(Code,
                           {{Text, "invoke_callback"},
                            {Address, "callback_address"},
                            {Target, TargetName}},
                           {});
    auto &Data = Image.Segments.back();
    Data.Name = ".data";
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = Data.FileSz = 8;
    Data.Data.resize(8);
    for (unsigned I = 0; I != 8; ++I)
      Data.Data[I] = static_cast<uint8_t>(Target >> (I * 8));
    // Cover a shared C stem, then an identical debug spelling whose
    // reconstructed data must also avoid the external function linker label.
    Symbol SlotSymbol;
    SlotSymbol.Name = "callback_target";
    SlotSymbol.Addr = Iat;
    SlotSymbol.Size = 8;
    Image.Symbols.push_back(SlotSymbol);
    Image.CodePtrRelocSlots.insert(Iat);
    Image.BaseRelocations.push_back({Iat, 10});
    Image.LoadsAtLinkAddress = false;
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text, Address};
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                     nullptr, &Image)
               : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      // LLVM-C's ordinary C declaration and its raw address alias denote the
      // same foreign symbol. Pin the former when the host adds a prefix.
      // HighC already gives the callback its alias; its shared stem can name
      // the data object instead.
      const std::string NativeDeclaration =
          LLVM && std::string(TargetName) == "callback_target"
              ? "#include <stdint.h>\nuint64_t callback_target(void) "
                "__asm__(\"callback_target\");\n"
              : "";
      std::string Oracle = R"(
uint64_t callback_provider(void) __asm__("callback.target");
uint64_t callback_provider(void) { return 37; }
int main(void) {
  if ((uintptr_t)callback_address() != (uintptr_t)&callback_provider) return 1;
  return invoke_callback() != 74;
}
)";
      const std::string Label = "callback.target";
      Oracle.replace(Oracle.find(Label), Label.size(), TargetName);
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            NativeDeclaration + Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}

TEST(Win64CallContract, AddressOnlySymbolsDoNotInventCallableTypes) {
  constexpr va_t Target = Text + 0x80;
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(int(Architecture));
      SCOPED_TRACE(int(Format));
      const char *Symbol = Format == BinaryFormat::MachO ? "_callback_provider"
                                                         : "callback_provider";
      auto Image =
          makeImage(std::vector<uint8_t>(0x90),
                    {{Text, "callback_address"}, {Target, Symbol}}, {});
      Image.Arch = Architecture;
      Image.Format = Format;
      HighFunc Address;
      Address.Entry = Text;
      Address.Name = "callback_address";
      Address.ReturnType = NdType::makeInt(8, false);
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeConst(
          Target, 8, ConstantAddressProvenance::CodeAddress);
      Address.Body.push_back(std::move(Return));
      CEmitterOptions Options;
      Options.Image = &Image;
      Options.TheArch = Architecture;
      Options.Format = Format;
      std::vector<CSourceName> Names;
      Options.SourceNames = &Names;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      ASSERT_TRUE(HighCEmitter().emit({Address}, Output, Options));
      EXPECT_TRUE(llvm::any_of(Names, [&](const CSourceName &Name) {
        return Name.TheKind == CSourceName::Kind::Function &&
               Name.Symbol == Symbol && Name.Address == Target &&
               Source.find(Name.Identifier) != std::string::npos;
      }));
      EXPECT_EQ(Source.find("extern int callback_provider("), std::string::npos)
          << Source;
      // Each provider defines the SAME C identifier in the combined unit.
      // Link-label aliases alone would conceal a guessed-prototype conflict.
      for (const auto &[Type, Body, Check] :
           {std::tuple{"uint64_t", "return x ^ UINT64_C(0xFEDCBA9876543210);",
                       "return value != (37 ^ UINT64_C(0xFEDCBA9876543210));"},
            std::tuple{"void *", "return &observed;",
                       "return value != &observed;"},
            std::tuple{"double", "return (double)x + 0.5;",
                       "return value != 37.5;"},
            std::tuple{"void", "observed = x;", "return observed != 37;"}}) {
        SCOPED_TRACE(Type);
        const bool Void = llvm::StringRef(Type) == "void";
        std::string Oracle = "\nstatic uint64_t observed;\n";
        Oracle += std::string(Type) +
                  " callback_provider(uint64_t) __asm__(\"" + Symbol +
                  "\");\n" + Type + " callback_provider(uint64_t x) { " + Body +
                  " }\n";
        Oracle += "int main(void) {\n"
                  "  if (callback_address() != (uintptr_t)&callback_provider) "
                  "return 1;\n  ";
        if (!Void)
          Oracle += std::string(Type) + " value = ";
        Oracle += "((" + std::string(Type) +
                  " (*)(uint64_t))(uintptr_t)callback_address())(37);\n  " +
                  Check + "\n}\n";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source + Oracle,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
    }
}

TEST(Win64CallContract, AddressOnlyCallbackConvertsToItsKnownParameterType) {
  constexpr va_t Target = Text + 0x80;
  auto Image = makeImage(
      std::vector<uint8_t>(0x90),
      {{Text, "invoke_typed_callback"}, {Target, "callback_provider"}}, {});
  const auto Word = NdType::makeInt(8, false);
  class Prototype : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Iat)
        return std::nullopt;
      const auto Word = NdType::makeInt(8, false);
      FunctionSym Function;
      Function.Addr = Iat;
      Function.Name = "apply_callback";
      Function.ReturnType = Word;
      Function.Params = {
          {"callback", NdType::makePtr(NdType::makeFunc(Word, {Word}))}};
      return Function;
    }
  } Debug;
  HighFunc Caller;
  Caller.Entry = Text;
  Caller.Name = "invoke_typed_callback";
  Caller.ReturnType = Word;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeCall(
      "apply_callback", Iat,
      {HighExpr::makeConst(Target, 8, ConstantAddressProvenance::CodeAddress)});
  Return.RetVal->Type = Word;
  Caller.Body.push_back(std::move(Return));
  CEmitterOptions Options;
  Options.Image = &Image;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  ASSERT_TRUE(HighCEmitter().emit({Caller}, Output, Options, &Debug));
  const std::string Oracle = R"(
/* Match the emitted PE symbol, including on hosts with a C label prefix. */
uint64_t callback_provider(uint64_t value) __asm__("callback_provider");
uint64_t callback_provider(uint64_t value) { return value ^ UINT64_C(0xFEDCBA9876543210); }
uint64_t apply_callback(uint64_t (*callback)(uint64_t)) { return callback(37); }
int main(void) { return invoke_typed_callback() != (37 ^ UINT64_C(0xFEDCBA9876543210)); }
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Source + Oracle, {Level, "-Werror=incompatible-pointer-types",
                          "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(Win64CallContract, OmittedWrapperTransfersSurviveSummaryReuse) {
  constexpr va_t Wrap = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  // allocate(64, 0) without emitting a definition of allocate.
  put(Code, Text,
      framed({{0xB9, 64, 0, 0, 0, 0x31, 0xD2, 0xE8}, rel32(Text + 16, Wrap)}));
  // mov rax,rcx; mov ecx,edx; mov rdx,rax; mov r8d,1; call [slot]
  put(Code, Wrap,
      framed({{0x48, 0x89, 0xC8, 0x89, 0xD1, 0x48, 0x89, 0xC2, 0x41, 0xB8, 1, 0,
               0, 0},
              throughSlot(Wrap + 18, slot(0))}));
  auto Img = makeImage(Code, {{Text, "caller"}, {Wrap, "allocate"}},
                       {"ExAllocatePoolWithTag"});
  Img.Imports.front().Module = "ntoskrnl.exe";
  PipelineAnalysisCache Cache;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text};
  Opts.SourceProjection = true;
  for (unsigned Round = 0; Round < 4; ++Round) {
    SCOPED_TRACE(Round);
    llvm::LLVMContext Context;
    Opts.LiftMode = Round % 2;
    if (Round)
      Opts.AnalysisCache = &Cache;
    if (Round == 3)
      ASSERT_TRUE(Pipeline().prepareCallSummaries(Img, Opts, nullptr));
    auto Result = Pipeline().run(Img, Context, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.LowFuncs.size(), 1u);
    ASSERT_TRUE(Result.CallArgumentTransfers.count(Wrap));
    const auto &T = Result.CallArgumentTransfers.at(Wrap);
    EXPECT_TRUE(T.ThroughSlot);
    EXPECT_EQ(T.Target, slot(0));
    EXPECT_EQ(T.Arguments[0].Index, 1u);
    EXPECT_EQ(T.Arguments[0].Bytes, 4u);
    EXPECT_EQ(T.Arguments[1].Index, 0u);
    EXPECT_EQ(T.Arguments[1].Bytes, 8u);
    EXPECT_EQ(T.Arguments[2].Bytes, 0u);

    CEmitterOptions C;
    C.TheArch = Img.Arch;
    C.Format = Img.Format;
    C.Image = &Img;
    C.ArgumentTransfers = &Result.CallArgumentTransfers.get();
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (Opts.LiftMode) {
      ASSERT_NE(Result.LlvmModule, nullptr);
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Result.LlvmModule, Out, C, nullptr, &Img));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
    }
    const auto At = Source.rfind("allocate(");
    ASSERT_NE(At, std::string::npos) << Source;
    const auto Call = llvm::StringRef(Source).drop_front(At).split(';').first;
    EXPECT_TRUE(Call.split(',').second.contains("NonPagedPool")) << Source;
    EXPECT_FALSE(Call.split(',').first.contains("NonPagedPool")) << Source;
  }
}

TEST(Win64CallContract, AThunkHandsOnWhatItsCallersPass) {
  // The kernel's verifier thunks take a routine after its arguments and call
  // it: `sub rsp,38h; mov rax,[rsp+60h]; call rax; add rsp,38h; ret`, the
  // call through the Control Flow Guard dispatcher. The registers pass
  // through untouched, so the call takes what the thunk's callers set.
  // forward takes its routine as a fifth argument, guarded calls it through
  // the dispatcher, and third takes it in R8 after two arguments. first
  // takes it in RCX and reads no other register, so only its caller shows
  // the two that follow, and guardedfirst does the same through the
  // dispatcher. copies moves two stack arguments down for its routine before
  // it calls. changed and changedfirst add one to what the routine returns
  // after handing on the same arguments as forward and first.
  // sets writes RCX itself, local calls through a word of its own frame,
  // overwrites stores RDX over the stack argument it then calls through,
  // twice and twicefirst call a second time, and plain calls a function of
  // the image, which reads four registers.
  //
  // A stack argument lies behind all four registers, so a thunk that takes
  // one takes them, and a caller that reads one of its own holds them as
  // parameters. passes hands quiet its fifth argument and leaves the
  // registers as it was entered with them, as the kernel's verifier entries
  // do; keeps does the same with a routine it names itself, reading
  // nothing; hands loads the routine it gives solo from its fifth argument
  // and leaves the three registers after it. leaves reads no argument of
  // its own, so the registers it leaves for bare are not known to be its
  // caller's, and ranged reads a word of its frame or its fifth argument's
  // slot, which shows no fifth argument for certain: odd takes the routine
  // and the register ranged tests. frames moves its fifth argument down
  // through a copy of the stack pointer it was entered with, as the kernel's
  // wider thunks do (`mov rax, rsp`); stores writes the routine's own word
  // through that copy before it calls through it, loses writes through RAX
  // after its second argument replaced the copy there, and narrow through
  // the low half of the stack pointer, which is no copy of it.
  constexpr va_t Forward = Text, Guarded = Text + 0x20, Third = Text + 0x40;
  constexpr va_t Changed = Text + 0x60, Dispatch = Text + 0x80;
  constexpr va_t Routine = Text + 0x90, First = Text + 0xA0;
  constexpr va_t Sets = Text + 0xC0, Local = Text + 0xE0, Twice = Text + 0x100;
  constexpr va_t GuardedFirst = Text + 0x120;
  constexpr va_t ChangedFirst = Text + 0x160, TwiceFirst = Text + 0x180;
  constexpr va_t Plain = Text + 0x1A0, Copies = Text + 0x1C0;
  constexpr va_t Overwrites = Text + 0x1F0, Caller = Text + 0x220;
  constexpr va_t Quiet = Text + 0x400, Passes = Text + 0x420;
  constexpr va_t Lone = Text + 0x440, Keeps = Text + 0x460;
  constexpr va_t Solo = Text + 0x480, Hands = Text + 0x4A0;
  constexpr va_t Bare = Text + 0x4C0, Leaves = Text + 0x4E0;
  constexpr va_t Odd = Text + 0x500, Ranged = Text + 0x520;
  constexpr va_t Frames = Text + 0x560, Stores = Text + 0x580;
  constexpr va_t Sends = Text + 0x5A0, Loses = Text + 0x5E0;
  constexpr va_t Narrow = Text + 0x600;
  std::vector<uint8_t> Code(0x620, 0xCC);
  const std::vector<uint8_t> Enter = {0x48, 0x83, 0xEC, 0x38, // sub rsp, 38h
                                      0x48, 0x8B, 0x44, 0x24,
                                      0x60}; // mov rax, [rsp+60h]
  const std::vector<uint8_t> Leave = {0x48, 0x83, 0xC4, 0x38, // add rsp, 38h
                                      0xC3};                  // ret
  const auto Join = [](std::vector<std::vector<uint8_t>> Parts) {
    std::vector<uint8_t> Bytes;
    for (const auto &Part : Parts)
      Bytes.insert(Bytes.end(), Part.begin(), Part.end());
    return Bytes;
  };
  put(Code, Forward, Join({Enter, {0xFF, 0xD0}, Leave})); // call rax
  put(Code, Quiet, Join({Enter, {0xFF, 0xD0}, Leave}));
  put(Code, Lone, Join({Enter, {0xFF, 0xD0}, Leave}));
  put(Code, Passes,
      Join({Enter,
            {0x48, 0x89, 0x44, 0x24, 0x20, 0xE8}, // mov [rsp+20h], rax; call
            rel32(Passes + 19, Quiet),
            Leave}));
  put(Code, Keeps,
      Join({{0x48, 0x83, 0xEC, 0x38, // sub rsp, 38h
             0x48, 0x8D, 0x05},      // lea rax, [rip+routine]
            rel32(Keeps + 11, Routine),
            {0x48, 0x89, 0x44, 0x24, 0x20, 0xE8}, // mov [rsp+20h], rax; call
            rel32(Keeps + 21, Lone),
            Leave}));
  put(Code, Guarded,
      Join({Enter, {0xE8}, rel32(Guarded + 14, Dispatch), Leave}));
  put(Code, Third,
      {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
       0x4C, 0x89, 0xC0,       // mov rax, r8
       0xFF, 0xD0,             // call rax
       0x48, 0x83, 0xC4, 0x28, // add rsp, 28h
       0xC3});                 // ret
  put(Code, Changed,
      Join({Enter,
            {0xFF, 0xD0,              // call rax
             0x48, 0x83, 0xC0, 0x01}, // add rax, 1
            Leave}));
  put(Code, First,
      {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
       0x48, 0x89, 0xC8,       // mov rax, rcx
       0xFF, 0xD0,             // call rax
       0x48, 0x83, 0xC4, 0x28, // add rsp, 28h
       0xC3});                 // ret
  put(Code, Sets,
      Join({Enter,
            {0xB9, 5, 0, 0, 0, // mov ecx, 5
             0xFF, 0xD0},      // call rax
            Leave}));
  put(Code, Local,
      {0x48, 0x83, 0xEC, 0x58,       // sub rsp, 58h
       0x48, 0x8B, 0x44, 0x24, 0x30, // mov rax, [rsp+30h]
       0xFF, 0xD0,                   // call rax
       0x48, 0x83, 0xC4, 0x58,       // add rsp, 58h
       0xC3});                       // ret
  put(Code, Copies,
      {0x48, 0x83, 0xEC, 0x48,                         // sub rsp, 48h
       0x4C, 0x8B, 0x54, 0x24, 0x78,                   // mov r10, [rsp+78h]
       0x48, 0x8B, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00, // mov rax, [rsp+80h]
       0x4C, 0x89, 0x54, 0x24, 0x28,                   // mov [rsp+28h], r10
       0x4C, 0x8B, 0x54, 0x24, 0x70,                   // mov r10, [rsp+70h]
       0x4C, 0x89, 0x54, 0x24, 0x20,                   // mov [rsp+20h], r10
       0xFF, 0xD0,                                     // call rax
       0x48, 0x83, 0xC4, 0x48,                         // add rsp, 48h
       0xC3});                                         // ret
  put(Code, Overwrites,
      Join({{0x48, 0x83, 0xEC, 0x38,        // sub rsp, 38h
             0x48, 0x89, 0x54, 0x24, 0x60}, // mov [rsp+60h], rdx
            {0x48, 0x8B, 0x44, 0x24, 0x60,  // mov rax, [rsp+60h]
             0xFF, 0xD0},                   // call rax
            Leave}));
  put(Code, Twice,
      Join({Enter,
            {0xFF, 0xD0,                   // call rax
             0x48, 0x8B, 0x44, 0x24, 0x60, // mov rax, [rsp+60h]
             0xFF, 0xD0},                  // call rax
            Leave}));
  const std::vector<uint8_t> EnterFirst = {0x48, 0x83, 0xEC,
                                           0x28,              // sub rsp, 28h
                                           0x48, 0x89, 0xC8}; // mov rax, rcx
  const std::vector<uint8_t> LeaveFirst = {0x48, 0x83, 0xC4,
                                           0x28,  // add rsp, 28h
                                           0xC3}; // ret
  for (const va_t Thunk : {Solo, Bare, Odd})
    put(Code, Thunk, Join({EnterFirst, {0xFF, 0xD0}, LeaveFirst})); // call rax
  put(Code, Hands,
      Join({{0x48, 0x83, 0xEC, 0x28,              // sub rsp, 28h
             0x48, 0x8B, 0x4C, 0x24, 0x50, 0xE8}, // mov rcx, [rsp+50h]; call
            rel32(Hands + 14, Solo),
            LeaveFirst}));
  put(Code, Leaves,
      Join({{0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
             0x48, 0x8D, 0x0D},      // lea rcx, [rip+routine]
            rel32(Leaves + 11, Routine),
            {0xE8},
            rel32(Leaves + 16, Bare),
            LeaveFirst}));
  put(Code, Ranged,
      Join({{0x48, 0x83, 0xEC, 0x28,       // sub rsp, 28h
             0x48, 0x8D, 0x44, 0x24, 0x10, // lea rax, [rsp+10h]
             0x4C, 0x8D, 0x54, 0x24, 0x50, // lea r10, [rsp+50h]
             0x85, 0xD2,                   // test edx, edx
             0x49, 0x0F, 0x45, 0xC2,       // cmovne rax, r10
             0x48, 0x8B, 0x00,             // mov rax, [rax]
             0x48, 0x8D, 0x0D},            // lea rcx, [rip+routine]
            rel32(Ranged + 30, Routine),
            {0xE8},
            rel32(Ranged + 35, Odd),
            LeaveFirst}));
  // The fifth argument's word, or the routine's, written through RAX.
  const auto Through = [&](uint8_t Displacement, bool Replaced,
                           bool Whole = true) {
    std::vector<uint8_t> Bytes;
    if (Whole)
      Bytes = {0x48, 0x8B, 0xC4}; // mov rax, rsp
    else
      Bytes = {0x8B, 0xC4}; // mov eax, esp
    Bytes.insert(Bytes.end(),
                 {0x48, 0x83, 0xEC, 0x48,         // sub rsp, 48h
                  0x4C, 0x8B, 0x54, 0x24, 0x70}); // mov r10, [rsp+70h]
    if (Replaced)
      Bytes.insert(Bytes.end(), {0x48, 0x8B, 0xC2}); // mov rax, rdx
    Bytes.insert(Bytes.end(),
                 {0x4C, 0x89, 0x50, Displacement, // mov [rax+disp], r10
                  0x48, 0x8B, 0x44, 0x24, 0x78,   // mov rax, [rsp+78h]
                  0xFF, 0xD0,                     // call rax
                  0x48, 0x83, 0xC4, 0x48,         // add rsp, 48h
                  0xC3});                         // ret
    return Bytes;
  };
  put(Code, Frames, Through(0xD8, false)); // [rax-28h]
  put(Code, Stores, Through(0x30, false)); // [rax+30h]
  put(Code, Loses, Through(0xD8, true));
  put(Code, Narrow, Through(0xD8, false, /*Whole=*/false));
  put(Code, Sends,
      Join({{0x48, 0x83, 0xEC, 0x38, // sub rsp, 38h
             0x48, 0x8D, 0x05},      // lea rax, [rip+routine]
            rel32(Sends + 11, Routine),
            {0x48, 0x89, 0x44, 0x24, 0x28,             // mov [rsp+28h], rax
             0x48, 0xC7, 0x44, 0x24, 0x20, 5, 0, 0, 0, // mov qword [rsp+20h], 5
             0x41, 0xB9, 4,    0,    0,    0,          // mov r9d, 4
             0x41, 0xB8, 3,    0,    0,    0,          // mov r8d, 3
             0xBA, 2,    0,    0,    0,                // mov edx, 2
             0xB9, 1,    0,    0,    0,                // mov ecx, 1
             0xE8},
            rel32(Sends + 52, Frames),
            Leave}));
  put(Code, GuardedFirst,
      Join({EnterFirst,
            {0xE8},
            rel32(GuardedFirst + 12, Dispatch),
            LeaveFirst}));
  put(Code, ChangedFirst,
      Join({EnterFirst,
            {0xFF, 0xD0,              // call rax
             0x48, 0x83, 0xC0, 0x01}, // add rax, 1
            LeaveFirst}));
  put(Code, TwiceFirst,
      Join({EnterFirst,
            {0xFF, 0xD0,       // call rax
             0x4C, 0x89, 0xC0, // mov rax, r8
             0xFF, 0xD0},      // call rax
            LeaveFirst}));
  put(Code, Plain,
      Join({EnterFirst, {0xE8}, rel32(Plain + 12, Routine), LeaveFirst}));
  put(Code, Dispatch, {0x48, 0xFF, 0xE0}); // jmp rax
  put(Code, Routine,
      {0x48, 0x8D, 0x04, 0x11, // lea rax, [rcx+rdx]
       0x4C, 0x01, 0xC0,       // add rax, r8
       0x4C, 0x01, 0xC8,       // add rax, r9
       0xC3});                 // ret
  // Each thunk in turn, with four arguments and the routine, or two and it.
  std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x38}; // sub rsp, 38h
  const auto Call = [&](va_t Thunk, bool Fifth) {
    const va_t At = Caller + Body.size();
    if (Fifth) {
      Body.insert(Body.end(), {0x48, 0x8D, 0x05}); // lea rax, [rip+routine]
      for (uint8_t B : rel32(At + 7, Routine))
        Body.push_back(B);
      Body.insert(Body.end(),
                  {0x48, 0x89, 0x44, 0x24, 0x20,         // mov [rsp+20h], rax
                   0x41, 0xB9, 4, 0, 0, 0});             // mov r9d, 4
      Body.insert(Body.end(), {0x41, 0xB8, 3, 0, 0, 0}); // mov r8d, 3
    } else {
      Body.insert(Body.end(), {0x4C, 0x8D, 0x05}); // lea r8, [rip+routine]
      for (uint8_t B : rel32(At + 7, Routine))
        Body.push_back(B);
    }
    Body.insert(Body.end(), {0xBA, 2, 0, 0, 0,   // mov edx, 2
                             0xB9, 1, 0, 0, 0}); // mov ecx, 1
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Caller + Body.size() + 4, Thunk))
      Body.push_back(B);
  };
  Call(Forward, true);
  Call(Guarded, true);
  Call(Third, false);
  Call(Changed, true);
  Call(Sets, true);
  Call(Local, true);
  Call(Twice, true);
  Call(Overwrites, true);
  {
    // Four registers, two stack arguments and the routine after them.
    const va_t At = Caller + Body.size();
    Body.insert(Body.end(), {0x48, 0x8D, 0x05}); // lea rax, [rip+routine]
    for (uint8_t B : rel32(At + 7, Routine))
      Body.push_back(B);
    Body.insert(Body.end(), {0x48, 0x89, 0x44, 0x24, 0x30, // mov [rsp+30h], rax
                             0x48, 0xC7, 0x44, 0x24, 0x28, 6,
                             0,    0,    0, // mov qword [rsp+28h], 6
                             0x48, 0xC7, 0x44, 0x24, 0x20, 5,
                             0,    0,    0, // mov qword [rsp+20h], 5
                             0x41, 0xB9, 4,    0,    0,    0, // mov r9d, 4
                             0x41, 0xB8, 3,    0,    0,    0, // mov r8d, 3
                             0xBA, 2,    0,    0,    0,       // mov edx, 2
                             0xB9, 1,    0,    0,    0});     // mov ecx, 1
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Caller + Body.size() + 4, Copies))
      Body.push_back(B);
  }
  // The routine first, then two or three registers.
  const auto CallFirst = [&](va_t Thunk, bool Fourth) {
    const va_t At = Caller + Body.size();
    Body.insert(Body.end(), {0x48, 0x8D, 0x0D}); // lea rcx, [rip+routine]
    for (uint8_t B : rel32(At + 7, Routine))
      Body.push_back(B);
    Body.insert(Body.end(), {0xBA, 2, 0, 0, 0,         // mov edx, 2
                             0x41, 0xB8, 3, 0, 0, 0}); // mov r8d, 3
    if (Fourth)
      Body.insert(Body.end(), {0x41, 0xB9, 4, 0, 0, 0}); // mov r9d, 4
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Caller + Body.size() + 4, Thunk))
      Body.push_back(B);
  };
  CallFirst(GuardedFirst, false);
  CallFirst(ChangedFirst, false);
  CallFirst(TwiceFirst, true);
  {
    // Two registers alone.
    Body.insert(Body.end(), {0xBA, 2, 0, 0, 0,   // mov edx, 2
                             0xB9, 1, 0, 0, 0}); // mov ecx, 1
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Caller + Body.size() + 4, Plain))
      Body.push_back(B);
  }
  {
    const va_t At = Caller + Body.size();
    Body.insert(Body.end(), {0x48, 0x8D, 0x0D}); // lea rcx, [rip+routine]
    for (uint8_t B : rel32(At + 7, Routine))
      Body.push_back(B);
    Body.insert(Body.end(), {0xBA, 2, 0, 0, 0,         // mov edx, 2
                             0x41, 0xB8, 3, 0, 0, 0}); // mov r8d, 3
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Caller + Body.size() + 4, First))
      Body.push_back(B);
  }
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
  ASSERT_LE(Caller + Body.size(), Quiet);
  put(Code, Caller, Body);
  const auto Img = makeImage(Code,
                             {{Forward, "forward"},
                              {Guarded, "guarded"},
                              {Third, "third"},
                              {Changed, "changed"},
                              {First, "first"},
                              {Sets, "sets"},
                              {Local, "local"},
                              {Twice, "twice"},
                              {GuardedFirst, "guardedfirst"},
                              {ChangedFirst, "changedfirst"},
                              {TwiceFirst, "twicefirst"},
                              {Plain, "plain"},
                              {Copies, "copies"},
                              {Overwrites, "overwrites"},
                              {Quiet, "quiet"},
                              {Passes, "passes"},
                              {Lone, "lone"},
                              {Keeps, "keeps"},
                              {Solo, "solo"},
                              {Hands, "hands"},
                              {Bare, "bare"},
                              {Leaves, "leaves"},
                              {Odd, "odd"},
                              {Ranged, "ranged"},
                              {Frames, "frames"},
                              {Stores, "stores"},
                              {Loses, "loses"},
                              {Narrow, "narrow"},
                              {Sends, "sends"},
                              {Dispatch, "_guard_dispatch_icall"},
                              {Routine, "routine"},
                              {Caller, "caller"}},
                             {});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.SourceProjection = true;
    Opts.LiftMode = LLVM;
    auto Result = Pipeline().run(Img, Context, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions C;
    C.TheArch = Img.Arch;
    C.Format = Img.Format;
    C.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      ASSERT_NE(Result.LlvmModule, nullptr);
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Result.LlvmModule, Out, C, nullptr, &Img));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
    }
    // The body of a definition.
    const auto Body = [&](llvm::StringRef Name) -> std::string {
      const std::string Key = " " + Name.str() + "(";
      for (size_t At = Source.find(Key); At != std::string::npos;
           At = Source.find(Key, At + 1)) {
        const size_t Open = Source.find('\n', At);
        if (Open == std::string::npos || Source[Open - 1] != '{')
          continue;
        return Source.substr(Open, Source.find("\n}", Open) - Open);
      }
      return {};
    };
    for (const char *Thunk : {"forward", "guarded", "changed"}) {
      SCOPED_TRACE(Thunk);
      const std::string Text = Body(Thunk);
      ASSERT_FALSE(Text.empty()) << Source;
      EXPECT_NE(Text.find("(arg0, arg1, arg2, arg3)"), std::string::npos)
          << Source;
    }
    const std::string ThirdText = Body("third");
    ASSERT_FALSE(ThirdText.empty()) << Source;
    EXPECT_NE(ThirdText.find("(arg0, arg1"), std::string::npos) << Source;
    // The routine itself, as the register still holds it, then the two.
    for (const char *Thunk : {"first", "changedfirst"}) {
      SCOPED_TRACE(Thunk);
      const std::string Text = Body(Thunk);
      ASSERT_FALSE(Text.empty()) << Source;
      EXPECT_NE(Text.find("arg0, arg1, arg2)"), std::string::npos) << Source;
    }
    const std::string GuardedFirstText = Body("guardedfirst");
    ASSERT_FALSE(GuardedFirstText.empty()) << Source;
    EXPECT_NE(GuardedFirstText.find("arg0, arg1, arg2)"), std::string::npos)
        << Source;
    // The line that opens a definition.
    const auto Signature = [&](llvm::StringRef Name) -> std::string {
      const std::string Key = " " + Name.str() + "(";
      for (size_t At = Source.find(Key); At != std::string::npos;
           At = Source.find(Key, At + 1)) {
        const size_t Begin = Source.rfind('\n', At) + 1;
        const std::string Line =
            Source.substr(Begin, Source.find('\n', At) - Begin);
        if (llvm::StringRef(Line).ends_with("{"))
          return Line;
      }
      return {};
    };
    // The callers pass a thunk what they set for its routine.
    const std::string CallerText = Body("caller");
    ASSERT_FALSE(CallerText.empty()) << Source;
    for (const char *Thunk :
         {"forward(1, 2, 3, 4,", "guarded(1, 2, 3, 4,", "changed(1, 2, 3, 4,",
          "copies(1, 2, 3, 4, 5, 6,"})
      EXPECT_NE(CallerText.find(Thunk), std::string::npos) << Thunk << Source;
    // The stack argument overwrites calls through is no longer its caller's.
    EXPECT_EQ(CallerText.find("overwrites(1, 2, 3, 4,"), std::string::npos)
        << Source;
    const std::string CopiesText = Body("copies");
    ASSERT_FALSE(CopiesText.empty()) << Source;
    EXPECT_NE(CopiesText.find("(arg0, arg1, arg2, arg3, arg4, arg5)"),
              std::string::npos)
        << Source;
    // A stack argument stands behind four registers.
    for (const char *Thunk : {"quiet", "lone", "solo"}) {
      SCOPED_TRACE(Thunk);
      const std::string Text = Body(Thunk);
      ASSERT_FALSE(Text.empty()) << Source;
      EXPECT_NE(Text.find("arg1, arg2, arg3)"), std::string::npos) << Source;
    }
    for (const char *Call :
         {"quiet(arg0, arg1, arg2, arg3,", "lone(arg0, arg1, arg2, arg3,"})
      EXPECT_NE(Source.find(Call), std::string::npos) << Call << Source;
    const std::string HandsText = Body("hands");
    ASSERT_FALSE(HandsText.empty()) << Source;
    EXPECT_NE(HandsText.find("solo("), std::string::npos) << Source;
    EXPECT_NE(HandsText.find(", arg1, arg2, arg3)"), std::string::npos)
        << Source;
    EXPECT_NE(Signature("keeps").find("arg3"), std::string::npos) << Source;
    // Without one for certain, only what a caller sets or reads itself.
    EXPECT_EQ(Signature("leaves").find("arg0"), std::string::npos) << Source;
    EXPECT_EQ(Signature("bare").find("arg1"), std::string::npos) << Source;
    EXPECT_NE(Signature("odd").find("arg1"), std::string::npos) << Source;
    EXPECT_EQ(Signature("odd").find("arg2"), std::string::npos) << Source;
    // The call of changedfirst supplies only the routine and two words.
    EXPECT_NE(Signature("changedfirst").find("arg2"), std::string::npos)
        << Source;
    EXPECT_EQ(Signature("changedfirst").find("arg3"), std::string::npos)
        << Source;
    // No caller's registers make parameters of these.
    EXPECT_EQ(Signature("local").find("arg0"), std::string::npos) << Source;
    EXPECT_EQ(Signature("twicefirst").find("arg3"), std::string::npos)
        << Source;
    // plain takes the four its callee reads, though its caller set two.
    EXPECT_NE(Signature("plain").find("arg3"), std::string::npos) << Source;
    for (const char *Other : {"sets", "local", "twice"}) {
      SCOPED_TRACE(Other);
      const std::string Text = Body(Other);
      ASSERT_FALSE(Text.empty()) << Source;
      // sets still passes the register after the one it writes.
      EXPECT_EQ(Text.find("arg2"), std::string::npos) << Source;
    }
    // A copy of the entry's stack pointer says where its stores go.
    const std::string FramesText = Body("frames");
    ASSERT_FALSE(FramesText.empty()) << Source;
    EXPECT_NE(FramesText.find("(arg0, arg1, arg2, arg3, arg4)"),
              std::string::npos)
        << Source;
    EXPECT_NE(Source.find("frames(1, 2, 3, 4, 5,"), std::string::npos)
        << Source;
    // loses stores through its second argument, which may reach the
    // routine's word: its call passes what it reads itself and no more.
    const std::string LosesText = Body("loses");
    ASSERT_FALSE(LosesText.empty()) << Source;
    EXPECT_EQ(LosesText.find("arg2"), std::string::npos) << Source;
    // The solve names the functions that hand on, and no other does.
    for (const va_t Thunk :
         {Forward, Guarded, Third, First, GuardedFirst, Changed, ChangedFirst,
          Copies, Quiet, Lone, Solo, Bare, Odd, Frames})
      EXPECT_TRUE(Result.CallArgumentForwarders.count(Thunk)) << Thunk;
    EXPECT_EQ(Result.CallArgumentForwarders.size(), 14u);
  }
  // A run of forward alone takes the decision with the image's summaries.
  llvm::LLVMContext Context;
  PipelineAnalysisCache Cache;
  PipelineOptions One;
  One.EmitDumpOutput = false;
  One.SourceProjection = true;
  One.OnlyFunctionEntries = {Forward};
  One.AnalysisCache = &Cache;
  ASSERT_TRUE(Pipeline().prepareCallSummaries(Img, One, nullptr));
  auto Prepared = Pipeline().run(Img, Context, One);
  ASSERT_TRUE(Prepared.Success) << Prepared.Error;
  EXPECT_TRUE(Prepared.CallArgumentForwarders.count(Forward));
  CEmitterOptions C;
  C.TheArch = Img.Arch;
  C.Format = Img.Format;
  C.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit(Prepared.HighFuncs, Out, C));
  EXPECT_NE(Source.find("(arg0, arg1, arg2, arg3)"), std::string::npos)
      << Source;
}

TEST(Win64CallContract, OnlyTheReturnedWordCanBeAdjustedBeforeReturning) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto Forwards = [&](NdOp Opcode, NdVar Result, NdVar Left,
                            NdVar Right) {
    LowFunc Func;
    Func.Entry = Text;
    auto &Block = Func.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Text;
    LowOp Call;
    Call.Addr = Text;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.addInput(NdVar::reg(x86reg::RCX, 8));
    LowOp Adjust;
    Adjust.Addr = Text + 2;
    Adjust.Opcode = Opcode;
    Adjust.Output = Result;
    Adjust.addInput(Left);
    Adjust.addInput(Right);
    LowOp Return;
    Return.Addr = Text + 6;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(NdVar::reg(x86reg::RAX, 8));
    Block.Ops = {Call, Adjust, Return};
    Block.EndAddr = Text + 7;
    return localRegisterEffect(Image, Func).ForwardsArguments;
  };
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto EAX = NdVar::reg(x86reg::RAX, 4);
  const auto AX = NdVar::reg(x86reg::RAX, 2);
  const auto R11 = NdVar::reg(x86reg::R11, 8);
  EXPECT_TRUE(Forwards(NdOp::INT_ADD, RAX, RAX, NdVar::scalar(7, 8)));
  EXPECT_TRUE(Forwards(NdOp::INT_SUB, EAX, EAX, NdVar::scalar(5, 4)));
  EXPECT_FALSE(Forwards(NdOp::INT_ADD, AX, AX, NdVar::scalar(7, 2)));
  EXPECT_FALSE(Forwards(NdOp::INT_ADD, RAX, RAX, R11));
  EXPECT_FALSE(Forwards(NdOp::INT_ADD, RAX, R11, NdVar::scalar(7, 8)));
  EXPECT_FALSE(Forwards(NdOp::INT_ADD, R11, RAX, NdVar::scalar(7, 8)));
  EXPECT_FALSE(Forwards(NdOp::INT_ADD, RAX, RAX, NdVar::address(Text, 8)));
}

TEST(Win64CallContract, OnlyTheReturnedWordCanBeSavedToAFixedObject) {
  constexpr va_t Data = Text + 0x1000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  auto &Object = Image.Segments.emplace_back();
  Object.VA = Data;
  Object.Size = 8;
  Object.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  LowFunc Func;
  Func.Entry = Text;
  auto &Block = Func.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Text;
  Block.EndAddr = Text + 10;
  Block.Ops.resize(3);
  auto &Call = Block.Ops.front();
  Call.Addr = Text;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.addInput(NdVar::reg(x86reg::RCX, 8));
  auto &Store = Block.Ops[1];
  Store.Addr = Text + 2;
  Store.Opcode = NdOp::STORE;
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto Address = NdVar::address(Data, 8);
  Store.addInput(Address);
  Store.addInput(RAX);
  auto &Return = Block.Ops.back();
  Return.Addr = Text + 9;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(RAX);
  const auto Forwards = [&](NdVar To, NdVar Value) {
    Store.Inputs[0] = To;
    Store.Inputs[1] = Value;
    return localRegisterEffect(Image, Func).ForwardsArguments;
  };
  EXPECT_TRUE(Forwards(Address, RAX));
  EXPECT_TRUE(
      Forwards(NdVar::dataAddress(Data + 4, 8), NdVar::reg(x86reg::RAX, 4)));
  EXPECT_FALSE(Forwards(Address, NdVar::reg(x86reg::RAX, 2)));
  EXPECT_FALSE(Forwards(Address, NdVar::reg(x86reg::R11, 8)));
  EXPECT_FALSE(Forwards(NdVar::reg(x86reg::RSP, 8), RAX));
  EXPECT_FALSE(Forwards(NdVar::scalar(Data, 8), RAX));
  EXPECT_FALSE(Forwards(NdVar::codeAddress(Data, 8), RAX));
  EXPECT_FALSE(Forwards(NdVar::address(Data + 1, 8), RAX));
  Store.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  EXPECT_FALSE(Forwards(Address, RAX));
  Store.MemoryAddressSpace = NdMemoryAddressSpace::Default;
  Store.MemoryOrdering = NdMemoryOrdering::Relaxed;
  EXPECT_FALSE(Forwards(Address, RAX));
  Store.MemoryOrdering = NdMemoryOrdering::None;
  Store.Opcode = NdOp::ATOMIC_XCHG;
  Store.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  Store.Output = NdVar::tmp(0x10008, 8);
  EXPECT_FALSE(Forwards(Address, RAX));
  Store.Opcode = NdOp::STORE;
  Store.MemoryOrdering = NdMemoryOrdering::None;
  Store.Output = {};
  Object.ReadOnlyAfterRelocations = true;
  EXPECT_FALSE(Forwards(Address, RAX));
  Object.ReadOnlyAfterRelocations = false;
  Object.Flags = SegmentFlags::Readable;
  EXPECT_FALSE(Forwards(Address, RAX));
  Object.Flags =
      Object.Flags | SegmentFlags::Writable | SegmentFlags::Executable;
  EXPECT_FALSE(Forwards(Address, RAX));

  // Only the address calculation of the store itself is evidence. A
  // reused temporary from an earlier instruction has another lifetime.
  Object.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  const NdVar Target = NdVar::tmp(0x10000, 8);
  LowOp Base, Add;
  Base.Addr = Add.Addr = Store.Addr;
  Base.Opcode = NdOp::COPY;
  Base.Output = Target;
  Base.addInput(NdVar::address(Text + 9, 8));
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = Target;
  Add.addInput(Target);
  Add.addInput(NdVar::scalar(Data - (Text + 9), 8));
  Store.Inputs[0] = Target;
  Block.Ops.insert(Block.Ops.begin() + 1, {Base, Add});
  const auto HandsOn = [&] {
    return localRegisterEffect(Image, Func).ForwardsArguments;
  };
  EXPECT_TRUE(HandsOn());
  Block.Ops[1].Addr = Text + 1;
  EXPECT_FALSE(HandsOn());
  Block.Ops[1] = Base;
  Block.Ops[2].Inputs[0] = NdVar::reg(x86reg::R10, 8);
  EXPECT_FALSE(HandsOn());
  Block.Ops[2] = Add;
  Block.Ops[2].Inputs[1] = NdVar::address(Data - (Text + 9), 8);
  EXPECT_FALSE(HandsOn());
}

TEST(Win64CallContract, ACallbackResultCanUseAWordReadAfterTheCall) {
  constexpr va_t Data = Text + 0x1000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  auto &Object = Image.Segments.emplace_back();
  Object.VA = Data;
  Object.Size = 8;
  Object.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto Value = NdVar::tmp(0x10008, 8);
  LowFunc Func;
  Func.Entry = Text;
  auto &Block = Func.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Text;
  Block.EndAddr = Text + 10;
  // The add snapshots its operands for the flags before updating RAX.
  Block.Ops = {{.Opcode = NdOp::INDIR_CALL,
                .Output = RAX,
                .Inputs = {RCX},
                .NumInputs = 1,
                .Addr = Text},
               {.Opcode = NdOp::LOAD,
                .Output = Value,
                .Inputs = {NdVar::dataAddress(Data, 8)},
                .NumInputs = 1,
                .Addr = Text + 2},
               {.Opcode = NdOp::COPY,
                .Output = NdVar::tmp(0x10010, 8),
                .Inputs = {RAX},
                .NumInputs = 1,
                .Addr = Text + 2},
               {.Opcode = NdOp::COPY,
                .Output = NdVar::tmp(0x10018, 8),
                .Inputs = {Value},
                .NumInputs = 1,
                .Addr = Text + 2},
               {.Opcode = NdOp::INT_ADD,
                .Output = RAX,
                .Inputs = {RAX, Value},
                .NumInputs = 2,
                .Addr = Text + 2},
               {.Opcode = NdOp::RETURN,
                .Inputs = {RAX},
                .NumInputs = 1,
                .Addr = Text + 9}};

  const auto Forwards = [&](auto Change) {
    auto Other = Func;
    Change(Other.Blocks.front().Ops);
    return localRegisterEffect(Image, Other).ForwardsArguments;
  };
  EXPECT_TRUE(Forwards([](auto &) {}));
  EXPECT_TRUE(Forwards([](auto &Ops) {
    Ops[4].Opcode = NdOp::INT_SUB;
    Ops.erase(Ops.begin() + 2, Ops.begin() + 4);
  }));
  EXPECT_FALSE(Forwards([&](auto &Ops) { Ops[1].Inputs[0] = RCX; }));
  EXPECT_FALSE(Forwards(
      [](auto &Ops) { Ops[1].Inputs[0] = NdVar::address(Data + 1, 8); }));
  EXPECT_FALSE(
      Forwards([](auto &Ops) { Ops[1].Inputs[0] = NdVar::scalar(Data, 8); }));
  EXPECT_FALSE(Forwards([](auto &Ops) {
    Ops[1].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  }));
  EXPECT_FALSE(Forwards(
      [](auto &Ops) { Ops[1].MemoryOrdering = NdMemoryOrdering::Relaxed; }));
  EXPECT_FALSE(Forwards([](auto &Ops) { Ops[1].Output.Size = 4; }));
  EXPECT_FALSE(Forwards([&](auto &Ops) { Ops[2].Output = Value; }));
  EXPECT_FALSE(Forwards([](auto &Ops) { Ops[2].Output.Size = 4; }));
  EXPECT_FALSE(Forwards([&](auto &Ops) { Ops[3].Inputs[0] = RCX; }));
  EXPECT_FALSE(Forwards([](auto &Ops) { Ops[4].Addr++; }));
  EXPECT_FALSE(Forwards([&](auto &Ops) { Ops[4].Inputs[0] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &Ops) { Ops[4].Inputs[1] = RCX; }));
  EXPECT_FALSE(Forwards([](auto &Ops) { Ops.erase(Ops.begin() + 4); }));
  // MOV can also put the word in an argument register. The add then
  // has its own instruction-local temporaries.
  auto &Ops = Block.Ops;
  Ops[2].Output = RCX;
  Ops[2].Inputs[0] = Value;
  Ops[3].Addr = Ops[4].Addr = Text + 7;
  Ops[3].Output = Value;
  Ops[3].Inputs[0] = Ops[4].Inputs[1] = RCX;
  EXPECT_TRUE(Forwards([](auto &) {}));
  EXPECT_FALSE(Forwards([&](auto &O) { O[2].Inputs[0] = RAX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[4].Inputs[1] = Value; }));
  EXPECT_FALSE(Forwards([](auto &O) { O[2].Output.Size = 4; }));
  EXPECT_FALSE(Forwards([](auto &O) { O[2].Addr++; }));
  EXPECT_FALSE(Forwards([](auto &O) {
    const auto Early = O[2];
    O.insert(O.begin(), Early);
  }));
  Block.Succs.push_back(Block.Id);
  Block.Preds.push_back(Block.Id);
  EXPECT_FALSE(Forwards([](auto &) {}));
  Block.Succs.clear();
  Block.Preds.clear();
  Object.Flags = SegmentFlags::Writable;
  EXPECT_FALSE(Forwards([](auto &) {}));
  Object.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  EXPECT_FALSE(Forwards([](auto &) {}));
}

TEST(Win64CallContract, ACallbackCanChangeTheWordAtAPreservedPointer) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto RSI = NdVar::reg(x86reg::RSI, 8);
  const auto SP = NdVar::reg(x86reg::RSP, 8);
  const auto A = NdVar::tmp(0x10000, 8);
  const auto B = NdVar::tmp(0x10008, 8);
  const auto Word = NdVar::scalar(8, 8);
  const auto Home = NdVar::scalar(32, 8);
  LowFunc Func;
  Func.Entry = Text;
  auto &Block = Func.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Text;
  Block.EndAddr = Text + 26;
  auto Emit = [&](unsigned Offset, NdOp Opcode, NdVar Out,
                  std::initializer_list<NdVar> Inputs) {
    auto &Op = Block.Ops.emplace_back();
    Op.Opcode = Opcode;
    Op.Addr = Text + Offset;
    Op.Output = Out;
    for (auto Input : Inputs)
      Op.addInput(Input);
    return Block.Ops.size() - 1;
  };
  Emit(0, NdOp::INT_SUB, SP, {SP, Word});
  const auto Save = Emit(0, NdOp::STORE, {}, {SP, RSI});
  Emit(1, NdOp::INT_SUB, SP, {SP, Home});
  const auto Address = Emit(5, NdOp::INT_ADD, A, {SP, NdVar::scalar(88, 8)});
  const auto Pointer = Emit(5, NdOp::LOAD, B, {A});
  Emit(5, NdOp::COPY, RSI, {B});
  Emit(10, NdOp::INT_ADD, A, {SP, NdVar::scalar(80, 8)});
  Emit(10, NdOp::LOAD, B, {A});
  const auto Call = Emit(10, NdOp::INDIR_CALL, RAX, {B});
  const auto Base = Emit(14, NdOp::COPY, A, {RSI});
  const auto Read = Emit(14, NdOp::LOAD, B, {A});
  Emit(14, NdOp::COPY, RCX, {B});
  const auto Update = Emit(17, NdOp::INT_ADD, RAX, {RAX, RCX});
  const auto Release = Emit(20, NdOp::INT_ADD, SP, {SP, Home});
  const auto Pop = Emit(24, NdOp::LOAD, A, {SP});
  Emit(24, NdOp::INT_ADD, B, {SP, Word});
  Emit(24, NdOp::COPY, SP, {B});
  const auto Restore = Emit(24, NdOp::COPY, RSI, {A});
  Emit(25, NdOp::RETURN, {}, {RAX});

  const auto Forwards = [&](auto Change) {
    auto Other = Func;
    Change(Other.Blocks.front().Ops);
    return localRegisterEffect(Image, Other).ForwardsArguments;
  };
  EXPECT_TRUE(Forwards([](auto &) {}));
  EXPECT_TRUE(Forwards([&](auto &O) { O[Update].Opcode = NdOp::INT_SUB; }));
  const auto ReadsField = [&](auto Change) {
    return Forwards([&](auto &O) {
      LowOp Add{.Opcode = NdOp::INT_ADD,
                .Output = A,
                .Inputs = {A, Word},
                .NumInputs = 2,
                .Addr = O[Read].Addr};
      Change(Add);
      O.insert(O.begin() + Read, Add);
    });
  };
  EXPECT_TRUE(ReadsField([](auto &) {}));
  EXPECT_TRUE(ReadsField(
      [](auto &Op) { Op.Inputs[1] = NdVar::scalar(uint64_t(-8), 8); }));
  EXPECT_FALSE(ReadsField([](auto &Op) { ++Op.Addr; }));
  EXPECT_FALSE(ReadsField([&](auto &Op) { Op.Output = B; }));
  EXPECT_FALSE(ReadsField([&](auto &Op) { Op.Inputs[0] = RSI; }));
  EXPECT_FALSE(ReadsField([&](auto &Op) { Op.Inputs[1] = RCX; }));
  EXPECT_FALSE(ReadsField([](auto &Op) { Op.Inputs[1].Size = 4; }));
  EXPECT_FALSE(
      ReadsField([](auto &Op) { Op.Inputs[1] = NdVar::dataAddress(8, 8); }));
  EXPECT_FALSE(ReadsField([](auto &Op) { Op.NumInputs = 1; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Save].Inputs[1] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Save].Inputs[0] = A; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Address].Inputs[1] = Home; }));
  EXPECT_FALSE(
      Forwards([&](auto &O) { O[Address].Inputs[1] = NdVar::scalar(89, 8); }));
  EXPECT_FALSE(Forwards(
      [&](auto &O) { O[Address].Inputs[1] = NdVar::dataAddress(88, 8); }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Call].Output = RSI; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O.back().Inputs[0] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Pointer].Inputs[0].Size = 4; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Pointer].Output.Size = 4; }));
  // The pointer is still a full stack word. The pointed-to value and
  // the addition can both be 32-bit. ADD EAX, [RSI] also defines RAX.
  const auto EAX = NdVar::reg(x86reg::RAX, 4);
  const auto Low = NdVar::tmp(B.Offset, 4);
  const auto AddLow = [&](auto &O, NdVar Value) {
    O[Read + 1] = {.Opcode = NdOp::INT_ADD,
                   .Output = EAX,
                   .Inputs = {EAX, Value},
                   .NumInputs = 2,
                   .Addr = O[Read].Addr};
    O[Read + 2] = {.Opcode = NdOp::INT_ZEXT,
                   .Output = RAX,
                   .Inputs = {EAX},
                   .NumInputs = 1,
                   .Addr = O[Read].Addr};
  };
  const auto ReadsLow = [&](auto Change) {
    return Forwards([&](auto &O) {
      O[Read].Output = Low;
      AddLow(O, Low);
      Change(O);
    });
  };
  EXPECT_TRUE(ReadsLow([](auto &) {}));
  EXPECT_FALSE(ReadsLow([&](auto &O) { O[Read].Output = B; }));
  EXPECT_FALSE(ReadsLow([&](auto &O) { O[Read + 2].Addr++; }));
  EXPECT_FALSE(ReadsLow([&](auto &O) { O[Read + 2].Inputs[0] = Low; }));
  EXPECT_FALSE(ReadsLow([&](auto &O) { O.erase(O.begin() + Read + 2); }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    O[Pointer].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Base].Inputs[0] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Inputs[0] = B; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Addr++; }));
  EXPECT_FALSE(Forwards(
      [&](auto &O) { O[Read].MemoryOrdering = NdMemoryOrdering::Relaxed; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Update].Inputs[1] = RSI; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Release].Inputs[1] = Word; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Pop].Inputs[0] = RSI; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Restore].Inputs[0] = B; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Restore].Output = RCX; }));

  const auto WriteBack = Release;
  const auto UpdatesWord = [&](auto Change) {
    return Forwards([&](auto &O) {
      const auto Sum = NdVar::tmp(0x10010, 8);
      const auto At = O[Read].Addr;
      O[Read + 1] = {.Opcode = NdOp::INT_ADD,
                     .Output = Sum,
                     .Inputs = {B, RAX},
                     .NumInputs = 2,
                     .Addr = At};
      O[Read + 2] = O[Base];
      O.insert(O.begin() + WriteBack, LowOp{.Opcode = NdOp::STORE,
                                            .Inputs = {A, Sum},
                                            .NumInputs = 2,
                                            .Addr = At});
      Change(O);
    });
  };
  EXPECT_TRUE(UpdatesWord([](auto &) {}));
  const auto UpdatesField = [&](NdVar Offset) {
    return UpdatesWord([&](auto &O) {
      LowOp Step{.Opcode = NdOp::INT_ADD,
                 .Output = A,
                 .Inputs = {A, Word},
                 .NumInputs = 2,
                 .Addr = O[Read].Addr};
      if (Offset.Size) {
        Step.Inputs[1] = Offset;
        O.insert(O.begin() + WriteBack, Step);
      }
      Step.Inputs[1] = Word;
      O.insert(O.begin() + Read, Step);
    });
  };
  EXPECT_TRUE(UpdatesField(Word));
  EXPECT_FALSE(UpdatesField({}));
  EXPECT_FALSE(UpdatesField(NdVar::scalar(16, 8)));
  EXPECT_FALSE(UpdatesField(NdVar::dataAddress(8, 8)));
  EXPECT_FALSE(UpdatesField(RCX));
  EXPECT_TRUE(
      UpdatesWord([&](auto &O) { O[Read + 1].Opcode = NdOp::INT_SUB; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) { O[Read + 1].Inputs[0] = A; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) { O[Read + 1].Inputs[1] = RCX; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) { O[Read + 1].Output = RAX; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) { O[Read + 2].Inputs[0] = RCX; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) { ++O[WriteBack].Addr; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) { O[WriteBack].Inputs[1] = B; }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) {
    O[WriteBack].MemoryOrdering = NdMemoryOrdering::Relaxed;
  }));
  EXPECT_FALSE(UpdatesWord([&](auto &O) {
    auto Overwrite = O[Read + 2];
    Overwrite.Output = O[Read + 1].Output;
    O.insert(O.begin() + Read + 2, Overwrite);
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Pop + 1].Output = A; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Save].Output = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    auto Extra = O[Save];
    O.insert(O.begin() + Call, Extra);
  }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    const auto Volatile = NdVar::reg(x86reg::R11, 8);
    for (auto &Op : O) {
      if (Op.Output == RSI)
        Op.Output = Volatile;
      for (auto &In : Op.Inputs)
        if (In == RSI)
          In = Volatile;
    }
  }));
  Block.ExceptionalSuccs.emplace_back();
  EXPECT_FALSE(Forwards([](auto &) {}));
  Block.ExceptionalSuccs.clear();

  // Insert a sign test just after the call. The update falls through
  // to the release, which also receives the edge that skips the access.
  const auto Guarded = [&](size_t Common, auto Change) {
    LowFunc Other = Func;
    Other.Blocks.resize(3);
    auto &Entry = Other.Blocks[0];
    auto &Step = Other.Blocks[1];
    auto &Done = Other.Blocks[2];
    Step.Id = 1;
    Done.Id = 2;
    Entry.EndAddr = Step.StartAddr = Text + 19;
    Step.EndAddr = Done.StartAddr = Text + 25;
    Done.EndAddr = Text + 31;
    Entry.Succs = {Step.Id, Done.Id};
    Step.Preds = {Entry.Id};
    Step.Succs = {Done.Id};
    Done.Preds = {Entry.Id, Step.Id};
    Entry.Ops.resize(Call + 1);
    const auto SF = NdVar::reg(x86reg::SF, 1);
    Entry.Ops.push_back({.Opcode = NdOp::INT_SLESS,
                         .Output = SF,
                         .Inputs = {RAX, NdVar::scalar(0, 8)},
                         .NumInputs = 2,
                         .Addr = Text + 14});
    Entry.Ops.push_back({.Opcode = NdOp::COND_BR,
                         .Inputs = {NdVar::address(Done.StartAddr, 8), SF},
                         .NumInputs = 2,
                         .Addr = Text + 17});
    for (size_t I = Base; I < Block.Ops.size(); ++I) {
      auto Op = Block.Ops[I];
      Op.Addr += 5;
      (I < Common ? Step : Done).Ops.push_back(Op);
    }
    Change(Other);
    return localRegisterEffect(Image, Other).ForwardsArguments;
  };
  EXPECT_TRUE(Guarded(Release, [](auto &) {}));
  EXPECT_FALSE(Guarded(Release, [](auto &F) {
    F.ModuleAnalysisRoots.insert(F.Blocks[1].StartAddr);
  }));
  EXPECT_FALSE(Guarded(
      Release, [](auto &F) { F.Blocks[2].ExceptionalPreds.emplace_back(); }));
  EXPECT_FALSE(Guarded(Release, [](auto &F) {
    auto &Step = F.Blocks[1].Ops;
    auto &Done = F.Blocks[2].Ops;
    Step.push_back(Done.front());
    Done.erase(Done.begin());
  }));
  EXPECT_FALSE(Guarded(Release, [](auto &F) {
    auto &Entry = F.Blocks[0].Ops;
    Entry.insert(Entry.end() - 2, F.Blocks[2].Ops.front());
  }));
  EXPECT_FALSE(Guarded(
      Release, [&](auto &F) { F.Blocks[2].Ops.front().Inputs[1] = Word; }));

  // The same saved pointer can receive the callback's result. Replace
  // MOV RCX, [RSI] and ADD RAX, RCX with MOV [RSI], RAX and INC RAX.
  auto &Ops = Block.Ops;
  auto &Write = Ops[Read];
  Write.Opcode = NdOp::STORE;
  Write.Output = {};
  Write.addInput(RAX);
  Ops[Update].Inputs[1] = NdVar::scalar(1, 8);
  Ops.erase(Ops.begin() + Read + 1);
  EXPECT_TRUE(Guarded(Release - 1, [](auto &) {}));
  EXPECT_FALSE(Guarded(Release - 1,
                       [&](auto &F) { F.Blocks[1].Ops[1].Inputs[1] = RCX; }));
  EXPECT_TRUE(Forwards([](auto &) {}));
  EXPECT_TRUE(Forwards([&](auto &O) {
    O[Read].Inputs[0] = RSI;
    O.erase(O.begin() + Base);
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Inputs[0] = SP; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Inputs[0].Size = 4; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Inputs[1] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Inputs[1].Size = 4; }));
  const auto SavesLow = [&](auto Change) {
    return Forwards([&](auto &O) {
      O[Read].Inputs[1] = EAX;
      O.insert(O.begin() + Read + 1, LowOp{});
      AddLow(O, NdVar::scalar(1, 4));
      O[Read + 1].Addr = O[Read + 2].Addr = Text + 17;
      Change(O);
    });
  };
  EXPECT_TRUE(SavesLow([](auto &) {}));
  EXPECT_FALSE(SavesLow([&](auto &O) { O[Read].Inputs[1].Size = 2; }));
  EXPECT_FALSE(SavesLow([&](auto &O) { O[Read + 1].Inputs[1] = Low; }));
  EXPECT_FALSE(SavesLow([&](auto &O) { O[Read + 2].Output = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Output = B; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].NumInputs = 1; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Addr++; }));
  EXPECT_FALSE(Forwards(
      [&](auto &O) { O[Read].MemoryOrdering = NdMemoryOrdering::Relaxed; }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    O[Read].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Read].Opcode = NdOp::ATOMIC_XCHG; }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    auto Extra = O[Read];
    O.insert(O.begin() + Read, Extra);
  }));
}

TEST(Win64CallContract, AResultTestCanGuardTheLoadOfThePointerItself) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto SP = NdVar::reg(x86reg::RSP, 8);
  const auto SF = NdVar::reg(x86reg::SF, 1);
  const auto A = NdVar::tmp(0x10000, 8);
  const auto B = NdVar::tmp(0x10008, 8);
  const auto Frame = NdVar::scalar(40, 8);
  LowFunc Func;
  Func.Entry = Text;
  Func.Blocks.resize(3);
  auto &Entry = Func.Blocks[0], &Step = Func.Blocks[1], &Done = Func.Blocks[2];
  Entry.Id = 0;
  Step.Id = 1;
  Done.Id = 2;
  Entry.StartAddr = Text;
  Entry.EndAddr = Step.StartAddr = Text + 13;
  Step.EndAddr = Done.StartAddr = Text + 24;
  Done.EndAddr = Text + 29;
  Entry.Succs = {Step.Id, Done.Id};
  Step.Preds = {Entry.Id};
  Step.Succs = {Done.Id};
  Done.Preds = {Step.Id, Entry.Id};
  auto Emit = [&](LowBlock &Block, unsigned Offset, NdOp Opcode, NdVar Out,
                  std::initializer_list<NdVar> Inputs) {
    auto &Op = Block.Ops.emplace_back();
    Op.Opcode = Opcode;
    Op.Addr = Block.StartAddr + Offset;
    Op.Output = Out;
    for (auto Input : Inputs)
      Op.addInput(Input);
  };
  Emit(Entry, 0, NdOp::INT_SUB, SP, {SP, Frame});
  Emit(Entry, 4, NdOp::INT_ADD, A, {SP, NdVar::scalar(80, 8)});
  Emit(Entry, 4, NdOp::LOAD, B, {A});
  Emit(Entry, 4, NdOp::INDIR_CALL, RAX, {B});
  Emit(Entry, 8, NdOp::INT_SLESS, SF, {RAX, NdVar::scalar(0, 8)});
  Emit(Entry, 11, NdOp::COND_BR, {}, {NdVar::address(Done.StartAddr, 8), SF});
  // Neither the pointer nor its pointee is read on the taken path.
  Emit(Step, 0, NdOp::COPY, A, {SP});
  Emit(Step, 0, NdOp::INT_ADD, A, {A, NdVar::scalar(88, 8)});
  Emit(Step, 0, NdOp::LOAD, B, {A});
  Emit(Step, 0, NdOp::COPY, RCX, {B});
  Emit(Step, 5, NdOp::COPY, A, {RCX});
  Emit(Step, 5, NdOp::LOAD, B, {A});
  Emit(Step, 5, NdOp::COPY, RCX, {B});
  Emit(Step, 8, NdOp::INT_ADD, RAX, {RAX, RCX});
  Emit(Done, 0, NdOp::INT_ADD, SP, {SP, Frame});
  Emit(Done, 4, NdOp::RETURN, {}, {RAX});
  const auto Forwards = [&](auto Change) {
    auto Other = Func;
    Change(Other.Blocks[1].Ops);
    return localRegisterEffect(Image, Other).ForwardsArguments;
  };
  EXPECT_TRUE(Forwards([](auto &) {}));
  EXPECT_TRUE(Forwards([&](auto &O) {
    O.resize(5);
    O.emplace_back() = {.Opcode = NdOp::STORE,
                        .Inputs = {A, RAX},
                        .NumInputs = 2,
                        .Addr = Step.StartAddr + 5};
  }));
  EXPECT_TRUE(Forwards([&](auto &O) {
    O.resize(5);
    O.emplace_back() = {.Opcode = NdOp::INT_ADD,
                        .Output = A,
                        .Inputs = {A, NdVar::scalar(8, 8)},
                        .NumInputs = 2,
                        .Addr = Step.StartAddr + 5};
    O.emplace_back() = {.Opcode = NdOp::STORE,
                        .Inputs = {A, RAX},
                        .NumInputs = 2,
                        .Addr = Step.StartAddr + 5};
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[0].Inputs[0] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[1].Inputs[1] = Frame; }));
  EXPECT_FALSE(
      Forwards([](auto &O) { O[1].Inputs[1] = NdVar::scalar(87, 8); }));
  EXPECT_FALSE(
      Forwards([](auto &O) { O[1].Inputs[1] = NdVar::dataAddress(88, 8); }));
  EXPECT_FALSE(Forwards([](auto &O) { O[2].Output.Size = 4; }));
  EXPECT_FALSE(Forwards(
      [](auto &O) { O[2].MemoryAddressSpace = NdMemoryAddressSpace::X86GS; }));
  EXPECT_FALSE(Forwards(
      [](auto &O) { O[2].MemoryOrdering = NdMemoryOrdering::Relaxed; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[2].Inputs[0] = SP; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[3].Inputs[0] = A; }));
  EXPECT_FALSE(Forwards([](auto &O) { ++O[3].Addr; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[4].Inputs[0] = SP; }));
  EXPECT_FALSE(Forwards([](auto &O) { O.resize(4); }));
  EXPECT_FALSE(Forwards([](auto &O) { O.resize(5); }));
  EXPECT_FALSE(Forwards([&](auto &O) { O.push_back(Done.Ops.front()); }));
  // A guard cannot also change the callback result before the access.
  Entry.Ops.insert(Entry.Ops.end() - 2,
                   LowOp{.Opcode = NdOp::INT_ADD,
                         .Output = RAX,
                         .Inputs = {RAX, NdVar::scalar(1, 8)},
                         .NumInputs = 2,
                         .Addr = Text + 8});
  EXPECT_FALSE(Forwards([](auto &) {}));
  Entry.Ops.erase(Entry.Ops.end() - 3);
  Done.Ops.front().Inputs[1] = NdVar::scalar(32, 8);
  EXPECT_FALSE(Forwards([](auto &) {}));
  Done.Ops.front().Inputs[1] = Frame;

  // The same load can also follow the call unconditionally.
  Entry.Ops.resize(4);
  Entry.Ops.insert(Entry.Ops.end(), Step.Ops.begin(), Step.Ops.end());
  Entry.Ops.insert(Entry.Ops.end(), Done.Ops.begin(), Done.Ops.end());
  Entry.Succs.clear();
  Entry.EndAddr = Done.EndAddr;
  Func.Blocks.resize(1);
  EXPECT_TRUE(localRegisterEffect(Image, Func).ForwardsArguments);
  Entry.Ops[5].Inputs[1] = Frame;
  EXPECT_FALSE(localRegisterEffect(Image, Func).ForwardsArguments);
}

TEST(Win64CallContract, ForwardedStackWordsKeepTheArgumentsBeforeThem) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto RBX = NdVar::reg(x86reg::RBX, 8);
  const auto SP = NdVar::reg(x86reg::RSP, 8);
  const auto A = NdVar::tmp(0x10000, 8);
  const auto B = NdVar::tmp(0x10008, 8);
  const auto Word = NdVar::scalar(8, 8);
  const auto Frame = NdVar::scalar(48, 8);
  LowFunc Func;
  Func.Entry = Text;
  auto &Block = Func.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Text;
  Block.EndAddr = Text + 43;
  auto Emit = [&](unsigned Offset, NdOp Opcode, NdVar Out,
                  std::initializer_list<NdVar> Inputs) {
    auto &Op = Block.Ops.emplace_back();
    Op.Opcode = Opcode;
    Op.Addr = Text + Offset;
    Op.Output = Out;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    return Block.Ops.size() - 1;
  };
  const auto Slot = [&](unsigned At, unsigned Offset) {
    Emit(At, NdOp::COPY, A, {SP});
    return Emit(At, NdOp::INT_ADD, A, {A, NdVar::scalar(Offset, 8)});
  };
  Emit(0, NdOp::INT_SUB, SP, {SP, Word});
  Emit(0, NdOp::STORE, {}, {SP, RBX});
  Emit(1, NdOp::INT_SUB, SP, {SP, Frame});
  // Argument five is the target and argument six becomes its fifth.
  const auto Source = Slot(5, 104);
  Emit(5, NdOp::LOAD, B, {A});
  const auto Hold = Emit(5, NdOp::COPY, RBX, {B});
  const auto Dest = Slot(10, 32);
  const auto Write = Emit(10, NdOp::STORE, {}, {A, RBX});
  const auto Target = Slot(15, 96);
  Emit(15, NdOp::LOAD, B, {A});
  const auto Call = Emit(15, NdOp::INDIR_CALL, RAX, {B});
  // Reusing RCX after the call does not initialize the first argument.
  const auto Access = Emit(20, NdOp::LOAD, A, {RAX});
  Emit(20, NdOp::COPY, RCX, {A});
  Emit(25, NdOp::INT_XOR, RAX, {RAX, RCX});
  const auto Release = Emit(30, NdOp::INT_ADD, SP, {SP, Frame});
  Emit(35, NdOp::LOAD, A, {SP});
  Emit(35, NdOp::INT_ADD, B, {SP, Word});
  Emit(35, NdOp::COPY, SP, {B});
  const auto Restore = Emit(35, NdOp::COPY, RBX, {A});
  Emit(42, NdOp::RETURN, {}, {RAX});
  const auto Forwards = [&](auto Change) {
    LowFunc Variant = Func;
    Change(Variant.Blocks.front().Ops);
    return localRegisterEffect(Image, Variant).ForwardsArguments;
  };
  EXPECT_TRUE(Forwards([](auto &) {}));
  EXPECT_FALSE(
      Forwards([&](auto &O) { O[Source].Inputs[1] = NdVar::scalar(96, 8); }));
  EXPECT_FALSE(
      Forwards([&](auto &O) { O[Dest].Inputs[1] = NdVar::scalar(40, 8); }));
  EXPECT_FALSE(
      Forwards([&](auto &O) { O[Target].Inputs[1] = NdVar::scalar(88, 8); }));
  EXPECT_FALSE(Forwards(
      [&](auto &O) { O[Source].Inputs[1] = NdVar::dataAddress(104, 8); }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Write].Inputs[1].Size = 4; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Write].Inputs[1] = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Hold].Output = RCX; }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    auto Kill = O[Hold];
    Kill.Output = NdVar::reg(x86reg::RBX, 1);
    Kill.Inputs[0] = NdVar::scalar(1, 1);
    O.insert(O.begin() + Hold + 1, Kill);
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Access].Output.Size = 0; }));
  EXPECT_FALSE(Forwards([&](auto &O) {
    auto Change = O[Hold];
    Change.Output = RCX;
    Change.Inputs[0] = NdVar::scalar(12, 8);
    O.insert(O.begin() + Hold + 1, Change);
  }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Call].Inputs[0] = A; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Access].Opcode = NdOp::INTRINSIC; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Release].Inputs[1] = Word; }));
  EXPECT_FALSE(Forwards([&](auto &O) { O[Restore].Output = RCX; }));
  Block.Succs.push_back(Block.Id);
  EXPECT_FALSE(Forwards([](auto &) {}));
}

TEST(Win64CallContract, AResultTestCanSkipAnUpdateBeforeTheCommonReturn) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto SF = NdVar::reg(x86reg::SF, 1);
  const auto One = NdVar::scalar(1, 8);
  LowFunc Func;
  Func.Entry = Text;
  Func.Blocks.resize(3);
  LowBlock &Call = Func.Blocks[0], &Step = Func.Blocks[1],
           &Done = Func.Blocks[2];
  Call.Id = 7;
  Step.Id = 11;
  Done.Id = 13;
  Call.StartAddr = Text;
  Call.EndAddr = Step.StartAddr = Text + 7;
  Step.EndAddr = Done.StartAddr = Text + 11;
  Done.EndAddr = Text + 12;
  Call.Succs = {Done.Id, Step.Id};
  Step.Preds = {Call.Id};
  Step.Succs = {Done.Id};
  Done.Preds = {Call.Id, Step.Id};
  Call.Ops = {{.Opcode = NdOp::INDIR_CALL,
               .Output = RAX,
               .Inputs = {NdVar::reg(x86reg::RCX, 8)},
               .NumInputs = 1,
               .Addr = Text},
              {.Opcode = NdOp::INT_SLESS,
               .Output = SF,
               .Inputs = {RAX, NdVar::scalar(0, 8)},
               .NumInputs = 2,
               .Addr = Text + 2},
              {.Opcode = NdOp::COND_BR,
               .Inputs = {NdVar::address(Done.StartAddr, 8), SF},
               .NumInputs = 2,
               .Addr = Text + 5}};
  Step.Ops = {{.Opcode = NdOp::INT_SUB,
               .Output = RAX,
               .Inputs = {RAX, One},
               .NumInputs = 2,
               .Addr = Step.StartAddr}};
  Done.Ops = {{.Opcode = NdOp::RETURN,
               .Inputs = {RAX},
               .NumInputs = 1,
               .Addr = Done.StartAddr}};
  const auto Forwards = [&](const LowFunc &F) {
    return localRegisterEffect(Image, F).ForwardsArguments;
  };
  EXPECT_TRUE(Forwards(Func));
  Call.Ops[1].Opcode = NdOp::INT_EQUAL;
  EXPECT_TRUE(Forwards(Func));
  std::swap(Call.Succs.front(), Call.Succs.back());
  EXPECT_TRUE(Forwards(Func));

  const auto Reject = [&](auto Mutate) {
    LowFunc Changed = Func;
    Mutate(Changed.Blocks[0], Changed.Blocks[1], Changed.Blocks[2]);
    return !Forwards(Changed);
  };
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &) {
    A.Ops[1].Inputs[0] = NdVar::reg(x86reg::R11, 8);
  }));
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &) {
    A.Ops.back().Inputs[0] = NdVar::address(Text, 8);
  }));
  EXPECT_TRUE(Reject([](auto &, auto &B, auto &) {
    B.Ops.front().Output = NdVar::reg(x86reg::R10, 8);
  }));
  EXPECT_TRUE(Reject([](auto &, auto &B, auto &) { B.Succs.front() = B.Id; }));
  EXPECT_TRUE(Reject(
      [](auto &, auto &, auto &C) { C.ExceptionalPreds.emplace_back(); }));
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &C) {
    C.Ops.insert(C.Ops.begin(), A.Ops.front());
  }));
  EXPECT_TRUE(Reject([](auto &, auto &, auto &C) {
    C.Ops.insert(C.Ops.begin(), LowOp{.Opcode = NdOp::LOAD,
                                      .Output = NdVar::tmp(0, 8),
                                      .Inputs = {NdVar::reg(x86reg::RAX, 8)},
                                      .NumInputs = 1,
                                      .Addr = C.StartAddr});
  }));

  // On the fall-through path, MOV reuses a register that was live at
  // the call. Its value cannot reach the call on either way to RET.
  constexpr va_t Data = Text + 0x1000;
  auto &Object = Image.Segments.emplace_back();
  Object.VA = Data;
  Object.Size = 8;
  Object.Flags = SegmentFlags::Readable;
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto Value = NdVar::tmp(0x10008, 8);
  Step.EndAddr = Done.StartAddr = Text + 17;
  Done.EndAddr = Done.StartAddr + 1;
  Done.Ops.back().Addr = Done.StartAddr;
  Call.Ops.back().Inputs[0] = NdVar::address(Done.StartAddr, 8);
  Step.Ops = {{.Opcode = NdOp::LOAD,
               .Output = Value,
               .Inputs = {NdVar::dataAddress(Data, 8)},
               .NumInputs = 1,
               .Addr = Step.StartAddr},
              {.Opcode = NdOp::COPY,
               .Output = RCX,
               .Inputs = {Value},
               .NumInputs = 1,
               .Addr = Step.StartAddr},
              {.Opcode = NdOp::INT_ADD,
               .Output = RAX,
               .Inputs = {RAX, RCX},
               .NumInputs = 2,
               .Addr = Step.StartAddr + 7}};
  EXPECT_TRUE(Forwards(Func));
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &C) {
    C.Succs.push_back(A.Id);
    A.Preds.push_back(C.Id);
  }));
  EXPECT_TRUE(Reject([](auto &A, auto &, auto &) { A.Preds.push_back(17); }));
  EXPECT_TRUE(Reject(
      [](auto &, auto &B, auto &) { B.ExceptionalSuccs.emplace_back(); }));
  EXPECT_TRUE(
      Reject([&](auto &, auto &B, auto &) { B.Ops[0].Inputs[0] = RCX; }));
  EXPECT_TRUE(Reject(
      [](auto &A, auto &B, auto &) { A.Ops.insert(A.Ops.begin(), B.Ops[1]); }));
  Func.ModuleAnalysisRoots.insert(Step.StartAddr);
  EXPECT_FALSE(Forwards(Func));
}

TEST(Win64CallContract, ADirectCallCanTakeTheWholeResultOfACallback) {
  constexpr va_t Target = Text + 0x80;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  auto &Code = Image.Segments.emplace_back();
  Code.VA = Text;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Size = 0x100;
  Code.Data.assign(Code.Size, 0xC3);
  const auto RAX = NdVar::reg(x86reg::RAX, 8);
  const auto RCX = NdVar::reg(x86reg::RCX, 8);
  const auto RDX = NdVar::reg(x86reg::RDX, 8);
  LowFunc Func;
  Func.Entry = Text;
  auto &B = Func.Blocks.emplace_back();
  B.Id = 0;
  B.StartAddr = Text;
  B.EndAddr = Text + 11;
  B.Ops = {{.Opcode = NdOp::INDIR_CALL,
            .Output = RAX,
            .Inputs = {RDX},
            .NumInputs = 1,
            .Addr = Text},
           {.Opcode = NdOp::COPY,
            .Output = RCX,
            .Inputs = {RAX},
            .NumInputs = 1,
            .Addr = Text + 2},
           {.Opcode = NdOp::CALL,
            .Output = RAX,
            .Inputs = {NdVar::address(Target, 8)},
            .NumInputs = 1,
            .Addr = Text + 5},
           {.Opcode = NdOp::RETURN,
            .Inputs = {RAX},
            .NumInputs = 1,
            .Addr = Text + 10}};
  const auto Effect = localRegisterEffect(Image, Func);
  EXPECT_TRUE(Effect.ForwardsArguments);
  EXPECT_EQ(Effect.Callees, std::set<va_t>{Target});
  EXPECT_EQ(Effect.ForwardsThrough, InvalidVA);
  const auto Reject = [&](auto Change) {
    auto Other = Func;
    Change(Other.Blocks.front());
    return !localRegisterEffect(Image, Other).ForwardsArguments;
  };
  EXPECT_TRUE(Reject([&](LowBlock &A) { A.Ops[1].Inputs[0] = RDX; }));
  EXPECT_TRUE(Reject([&](LowBlock &A) { A.Ops[1].Output = RDX; }));
  EXPECT_TRUE(Reject([](LowBlock &A) { A.Ops[1].Inputs[0].Size = 4; }));
  EXPECT_TRUE(Reject([](LowBlock &A) { A.Ops[1].Output.Size = 4; }));
  EXPECT_TRUE(Reject([](LowBlock &A) { A.Ops[0].Output.Size = 4; }));
  EXPECT_TRUE(Reject([](LowBlock &A) { A.Ops[0].Inputs[0].Size = 4; }));
  EXPECT_TRUE(Reject([](LowBlock &A) { A.Ops[2].Inputs[0].Size = 4; }));
  EXPECT_TRUE(Reject([&](LowBlock &A) { A.Ops[2].addInput(RDX); }));
  EXPECT_TRUE(Reject([&](LowBlock &A) { A.Ops[2].addInput(RAX); }));
  EXPECT_TRUE(Reject([&](LowBlock &A) {
    A.Ops[2].Opcode = NdOp::INDIR_CALL;
    A.Ops[2].Inputs[0] = RAX;
  }));
  EXPECT_TRUE(Reject(
      [](LowBlock &A) { A.Ops[2].Inputs[0] = NdVar::address(Text, 8); }));
  EXPECT_TRUE(Reject(
      [](LowBlock &A) { A.Ops[2].Inputs[0] = NdVar::address(Text + 2, 8); }));
  EXPECT_TRUE(Reject([](LowBlock &A) {
    A.Ops[2].Inputs[0] = NdVar::address(Text + 0x100, 8);
  }));
  EXPECT_TRUE(Reject([](LowBlock &A) { A.ExceptionalSuccs.emplace_back(); }));
  EXPECT_TRUE(Reject([](LowBlock &A) {
    const LowOp Set = A.Ops[1];
    A.Ops.insert(A.Ops.begin(), Set);
  }));
}

TEST(Win64CallContract, SelectedWordCalleesKeepTheirPointerDeclarations) {
  constexpr va_t Target = Text + 0x80;
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(int(Architecture));
      SCOPED_TRACE(int(Format));
      std::vector<uint8_t> Code(0x90);
      if (Architecture == Arch::X64) {
        put(Code, Text,
            {0x48, 0x83, 0xec, 0x28, 0xe8, 0x77, 0, 0, 0, 0x48, 0x83, 0xc4,
             0x28, 0xc3});
        // mov rax,[rcx/rdi]; ret
        put(Code, Target,
            {0x48, 0x8b,
             static_cast<uint8_t>(Format == BinaryFormat::COFF ? 0x01 : 0x07),
             0xc3});
      } else {
        put(Code, Text,
            {0xfd, 0x7b, 0xbf, 0xa9,   // stp x29,x30,[sp,#-16]!
             0x1f, 0x00, 0x00, 0x94,   // bl read_pointer
             0xfd, 0x7b, 0xc1, 0xa8,   // ldp x29,x30,[sp],#16
             0xc0, 0x03, 0x5f, 0xd6}); // ret
        put(Code, Target,
            {0x00, 0x00, 0x40, 0xf9, // ldr x0,[x0]
             0xc0, 0x03, 0x5f, 0xd6});
      }
      auto Image = makeImage(
          Code, {{Text, "forward_pointer"}, {Target, "read_pointer"}}, {});
      Image.Arch = Architecture;
      Image.Format = Format;
      PipelineAnalysisCache Cache;
      for (bool Selected : {false, true}) {
        SCOPED_TRACE(Selected);
        for (unsigned Round = 0; Round != 2; ++Round) {
          SCOPED_TRACE(Round);
          std::string Source;
          bool CallerTakesPointer = false;
          const std::vector<va_t> Entries =
              Selected ? std::vector<va_t>{Text, Target} : std::vector<va_t>{0};
          for (va_t Entry : Entries) {
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.SourceProjection = true;
            Options.LiftMode = true;
            Options.AnalysisCache = &Cache;
            Options.OnlyFunctionEntries =
                Entry ? std::set<va_t>{Entry} : std::set<va_t>{Text, Target};
            auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            ASSERT_TRUE(Result.LlvmModule);
            if (Entry != Target) {
              auto *Callee = Result.LlvmModule->getFunction("read_pointer");
              ASSERT_TRUE(Callee);
              ASSERT_EQ(Callee->arg_size(), 1u);
              EXPECT_TRUE(Callee->getArg(0)->getType()->isPointerTy());
              EXPECT_EQ(Callee->isDeclaration(), Selected);
              const auto *Caller =
                  Result.LlvmModule->getFunction("forward_pointer");
              ASSERT_TRUE(Caller);
              ASSERT_EQ(Caller->arg_size(), 1u);
              CallerTakesPointer = Caller->getArg(0)->getType()->isPointerTy();
            }
            CEmitterOptions COptions;
            COptions.TheArch = Architecture;
            COptions.Format = Format;
            COptions.PreserveLLVMFunctionTypes = true;
            llvm::raw_string_ostream Output(Source);
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          }
          const std::string Oracle = R"(
int main(void) {
  uint64_t values[] = {0, 37, UINT64_C(0xFEDCBA9876543210)};
  for (unsigned i = 0; i != 3; ++i)
    if (forward_pointer((uintptr_t)&values[i]) != values[i]) return 1;
  return 0;
}
)";
          // The public caller retains a machine-word input unless a whole-unit
          // projection sees its pointer use. Cast at this harness boundary
          // only; the emitted caller and callee must agree without source
          // rewriting.
          std::string Harness = Oracle;
          if (CallerTakesPointer)
            Harness.replace(Harness.find("(uintptr_t)&values[i]"),
                            std::string("(uintptr_t)&values[i]").size(),
                            "(void *)&values[i]");
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Harness,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
      }
    }
}

TEST(MedFlagConstants, GeneratedComparisonZeroIsScalar) {
  for (Arch Architecture : {Arch::X64, Arch::X86, Arch::AArch64, Arch::ARM})
    for (unsigned Producer = 0; Producer != 4; ++Producer)
      for (bool Select : {false, true}) {
        // SELECT currently folds SUB and AND producers, while branches also
        // recover zero tests of other arithmetic results.
        if (Select && Producer == 2)
          continue;
        SCOPED_TRACE(Select);
        SCOPED_TRACE(unsigned(Architecture));
        SCOPED_TRACE(Producer);
        const auto &TRI = getTargetRegInfo(Architecture);
        const uint16_t Width = TRI.PointerSize;
        const NdVar Value = NdVar::reg(TRI.IntReturnReg, Width);
        const NdVar Result = NdVar::tmp(0x10000, Width);
        const NdVar Condition = NdVar::tmp(0x10020, 1);
        const NdVar Flag = NdVar::reg(TRI.FlagZF, 1);
        LowFunc Low;
        Low.Entry = Text;
        LowBlock Block;
        Block.Id = 0;
        Block.StartAddr = Text;
        Block.EndAddr = Text + 16;
        const auto Add = [&](NdOp Opcode, NdVar Output,
                             std::initializer_list<NdVar> Inputs) {
          LowOp Op;
          Op.Opcode = Opcode;
          Op.Addr = Text;
          Op.Output = Output;
          for (const auto &Input : Inputs)
            Op.addInput(Input);
          Block.Ops.push_back(Op);
        };
        Add(NdOp::COPY, Value, {Value});
        const auto Other = Producer == 0   ? Value
                           : Producer == 3 ? NdVar::dataAddress(0, Width)
                                           : NdVar::scalar(7, Width);
        Add(Producer < 2    ? NdOp::INT_AND
            : Producer == 2 ? NdOp::INT_ADD
                            : NdOp::INT_SUB,
            Result, {Value, Other});
        Add(NdOp::INT_EQUAL, Flag, {Result, NdVar::scalar(0, Width)});
        Add(NdOp::COPY, Condition, {Flag});
        if (Select) {
          Add(NdOp::SELECT, Value,
              {Condition, NdVar::scalar(11, Width), NdVar::scalar(23, Width)});
          Add(NdOp::RETURN, NdVar(), {Value});
          Low.Blocks.push_back(std::move(Block));
        } else {
          Add(NdOp::COND_BR, NdVar(),
              {NdVar::codeAddress(Text + 32, Width), Condition});
          Block.Succs = {1, 2};
          Low.Blocks.push_back(std::move(Block));
          for (int I : {1, 2}) {
            Block = {};
            Block.Id = I;
            Block.StartAddr = Text + I * 16;
            Block.EndAddr = Block.StartAddr + 16;
            Block.Preds = {0};
            Add(NdOp::RETURN, NdVar(),
                {NdVar::scalar(I == 1 ? 11 : 23, Width)});
            Block.Ops.back().Addr = Block.StartAddr;
            Low.Blocks.push_back(std::move(Block));
          }
        }
        const auto Med = LowToMedConverter().convert(Low, Architecture);
        ASSERT_EQ(Med.Blocks.size(), Select ? 1u : 3u);
        const auto &Ops = Med.Blocks.front().Ops;
        const auto Comparison =
            std::find_if(Ops.begin(), Ops.end(), [](const MedOp &Op) {
              return Op.Opcode == NdOp::INT_EQUAL &&
                     Op.Output.Kind == MedVar::Temp;
            });
        ASSERT_NE(Comparison, Ops.end());
        ASSERT_EQ(Comparison->NumInputs, 2);
        const auto &Zero = Comparison->Inputs[1];
        ASSERT_TRUE(Zero.isConst());
        EXPECT_EQ(Zero.ConstVal, 0u);
        EXPECT_EQ(Zero.Size, Width);
        // A real subtraction keeps its operand's address identity. Only the
        // zero invented for an arithmetic result is a new scalar constant.
        EXPECT_EQ(Zero.Provenance, Producer == 3
                                       ? ConstantAddressProvenance::DataAddress
                                       : ConstantAddressProvenance::Scalar);
      }
}

TEST(Win64CallContract, ACallCanReadTheCalleeSaveItIsHanded) {
  constexpr va_t Consumer = Text + 0x80;
  enum class Access { Before, Saved, Interior, External };
  for (const auto Read :
       {Access::Before, Access::Saved, Access::Interior, Access::External}) {
    SCOPED_TRACE(int(Read));
    std::vector<uint8_t> Code(0x90, 0xCC);
    // Pass a pointer to the saved RBX (or its high half). Only the first
    // reader can be proved to touch just the initialized word below it.
    std::vector<uint8_t> Caller = {
        0x53, // push rbx
        0x48,
        0x83,
        0xEC,
        0x30, // sub rsp,30h
        0xC7,
        0x44,
        0x24,
        0x28,
        42,
        0,
        0,
        0, // mov dword [rsp+28h],42
        0x48,
        0x8D,
        0x4C,
        0x24,
        uint8_t(Read == Access::Interior ? 0x34 : 0x30)}; // lea rcx,[rsp+...]
    if (Read == Access::External) {
      const auto Call = throughSlot(Text + Caller.size(), Iat);
      Caller.insert(Caller.end(), Call.begin(), Call.end());
    } else {
      Caller.push_back(0xE8);
      const auto Disp = rel32(Text + Caller.size() + 4, Consumer);
      Caller.insert(Caller.end(), Disp.begin(), Disp.end());
    }
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3});
    put(Code, Text, Caller);
    // mov eax,[rcx-8] or mov eax,[rcx]; ret
    put(Code, Consumer,
        Read == Access::Before ? std::vector<uint8_t>{0x8B, 0x41, 0xF8, 0xC3}
                               : std::vector<uint8_t>{0x8B, 0x01, 0xC3});
    const auto Image = makeImage(
        Code, {{Text, "pass_save"}, {Consumer, "read_save"}}, {"strlen"});
    for (bool NoOpt : {false, true})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        if (Read != Access::External)
          Options.OnlyFunctionEntries.insert(Consumer);
        Options.NoOpt = NoOpt;
        Options.SourceProjection = true;
        Options.LiftMode = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                       nullptr, &Image)
                 : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
        const bool HasUnknown =
            Source.find("__builtin_trap") != std::string::npos;
        EXPECT_EQ(HasUnknown, Read != Access::Before) << Source;
        if (!HasUnknown && Read == Access::Before)
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + "\nint main(void) { return pass_save() != 42; }\n",
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
  }
}

TEST(Win64CallContract, NullGuardedBorrowKeepsItsActualReadExtent) {
  constexpr va_t Consumer = Text + 0x80;
  for (bool ReadsNeighbor : {false, true}) {
    SCOPED_TRACE(ReadsNeighbor);
    std::vector<uint8_t> Code(0xA0, 0xCC);
    std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x38};
    const auto Random = throughSlot(Text + Caller.size(), Iat);
    Caller.insert(Caller.end(), Random.begin(), Random.end());
    Caller.insert(Caller.end(),
                  {0x31, 0xC0,             // xor eax,eax
                   0x0F, 0xBD, 0xC8,       // bsr ecx,eax: unavailable old ECX
                   0x89, 0x4C, 0x24, 0x20, // mov [rsp+20h],ecx
                   0xC7, 0x44, 0x24, 0x24, 37,   0,    0,
                   0,    0x48, 0x8D, 0x4C, 0x24, 0x24, // lea rcx,[rsp+24h]
                   0xE8});
    const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> Reader = {0x48, 0x85, 0xC9, // test rcx,rcx
                                   0x74, uint8_t(ReadsNeighbor ? 4 : 3)};
    if (ReadsNeighbor)
      Reader.insert(Reader.end(), {0x8B, 0x41, 0xFC}); // mov eax,[rcx-4]
    else
      Reader.insert(Reader.end(), {0x8B, 0x01}); // mov eax,[rcx]
    Reader.insert(Reader.end(), {0xC3, 0x31, 0xC0, 0xC3});
    put(Code, Consumer, Reader);
    const auto Image = makeImage(
        Code, {{Text, "guarded_borrow_caller"}, {Consumer, "nullable_reader"}},
        {"rand"});
    for (bool OmitCallee : {false, true})
      for (bool NoOpt : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(OmitCallee);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee)
            Options.OnlyFunctionEntries.insert(Consumer);
          Options.NoOpt = NoOpt;
          Options.SourceProjection = true;
          Options.LiftMode = LLVM;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          const bool HasUnknown =
              Source.find("__builtin_trap") != std::string::npos;
          if (HasUnknown != ReadsNeighbor) {
            std::string Facts;
            llvm::raw_string_ostream FactsOut(Facts);
            Pipeline::dumpMedIR(Result.MedFuncs, FactsOut);
            ADD_FAILURE() << Source << Facts;
          }
        }
  }
}

TEST(Win64CallContract, PrivateBorrowSpillsKeepNativeReadExtents) {
  constexpr va_t Consumer = Text + 0x80;
  for (unsigned Case = 0; Case != 3; ++Case) {
    SCOPED_TRACE(Case);
    const bool ReadsNeighbor = Case != 0;
    const bool AliasedSlot = Case == 2;
    std::vector<uint8_t> Code(0xB0, 0xCC);
    std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x38};
    const auto Random = throughSlot(Text + Caller.size(), Iat);
    Caller.insert(Caller.end(), Random.begin(), Random.end());
    Caller.insert(Caller.end(),
                  {0x31, 0xC0,             // xor eax,eax
                   0x0F, 0xBD, 0xC8,       // bsr ecx,eax: unavailable old ECX
                   0x89, 0x4C, 0x24, 0x20, // mov [rsp+20h],ecx
                   0xC7, 0x44, 0x24, 0x24, 37,   0,   0,
                   0,    0x48, 0x8D, 0x4C, 0x24, 0x24}); // lea rcx,[rsp+24h]
    if (AliasedSlot)
      Caller.insert(Caller.end(), {0x48, 0x8D, 0x54, 0x24, 0xF0});
    Caller.push_back(0xE8);
    const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> Reader = {0x48, 0x83, 0xEC, 0x08,  // sub rsp,8
                                   0x48, 0x89, 0x0C, 0x24}; // mov [rsp],rcx
    if (AliasedSlot)
      Reader.insert(Reader.end(), {0x48, 0x8B, 0x12}); // mov rdx,[rdx]
    else
      Reader.insert(Reader.end(), {0x48, 0x8B, 0x14, 0x24}); // mov rdx,[rsp]
    if (ReadsNeighbor)
      Reader.insert(Reader.end(), {0x8B, 0x42, 0xFC}); // mov eax,[rdx-4]
    else
      Reader.insert(Reader.end(), {0x8B, 0x02}); // mov eax,[rdx]
    Reader.insert(Reader.end(), {0x48, 0x83, 0xC4, 0x08, 0xC3});
    put(Code, Consumer, Reader);
    const auto Image = makeImage(
        Code, {{Text, "borrow_spill_caller"}, {Consumer, "spill_reader"}},
        {"rand"});
    // Static projection only: neither the specimen nor emitted C is executed.
    for (bool OmitCallee : {false, true})
      for (bool NoOpt : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(OmitCallee);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee)
            Options.OnlyFunctionEntries.insert(Consumer);
          Options.NoOpt = NoOpt;
          Options.SourceProjection = true;
          Options.LiftMode = LLVM;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          EXPECT_EQ(Source.find("__builtin_trap") != std::string::npos,
                    ReadsNeighbor)
              << Source;
        }
  }
}

TEST(Win64CallContract, BoundedCalleeReadDoesNotExposeAdjacentUnknownBytes) {
  constexpr va_t Consumer = Text + 0x80;
  for (bool ReadsNeighbor : {false, true}) {
    SCOPED_TRACE(ReadsNeighbor);
    std::vector<uint8_t> Code(0x90, 0xCC);
    std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x38};
    const auto Random = throughSlot(Text + Caller.size(), Iat);
    Caller.insert(Caller.end(), Random.begin(), Random.end());
    Caller.insert(Caller.end(),
                  {0x31, 0xC0,             // xor eax,eax
                   0x0F, 0xBD, 0xC8,       // bsr ecx,eax: old ECX
                   0x89, 0x4C, 0x24, 0x20, // mov [rsp+20h],ecx
                   0xC7, 0x44, 0x24, 0x24, 37,   0,    0,
                   0,    0x48, 0x8D, 0x4C, 0x24, 0x24, // lea rcx,[rsp+24h]
                   0xE8});
    const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
    put(Code, Text, Caller);
    // The control reads the preceding unknown word. A pointer type or the
    // positive offset at the call alone cannot bound the callee's accesses.
    put(Code, Consumer,
        ReadsNeighbor ? std::vector<uint8_t>{0x8B, 0x41, 0xFC, 0xC3}
                      : std::vector<uint8_t>{0x8B, 0x01, 0xC3});
    const auto Image =
        makeImage(Code, {{Text, "read_neighbor"}, {Consumer, "bounded_reader"}},
                  {"rand"});
    for (bool OmitCallee : {false, true})
      for (bool NoOpt : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(OmitCallee);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee)
            Options.OnlyFunctionEntries.insert(Consumer);
          Options.NoOpt = NoOpt;
          Options.SourceProjection = true;
          Options.LiftMode = LLVM;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Facts;
          llvm::raw_string_ostream FactsOut(Facts);
          for (const auto &Function : Result.MedFuncs) {
            FactsOut << Function.Name << " cc=" << int(Function.CC)
                     << " frame=" << Function.FrameSize
                     << " calls=" << Function.CallInfos.size() << "\n";
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops)
                if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
                  FactsOut << "call " << Op.Addr
                           << " regs=" << int(Op.CalleeRegisterArgs)
                           << " stack=" << int(Op.CalleeStackArgs)
                           << " vectors=" << int(Op.CalleeVectorArgs) << "\n";
          }
          Pipeline::dumpMedIR(Result.MedFuncs, FactsOut);
          SCOPED_TRACE(Facts);
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          const bool HasUnknown =
              Source.find("__builtin_trap") != std::string::npos;
          EXPECT_EQ(HasUnknown, ReadsNeighbor) << Source;
          if (ReadsNeighbor || HasUnknown)
            continue;
          std::string Oracle;
          if (OmitCallee)
            Oracle = R"(
#define SYMBOL_PREFIX_(prefix) #prefix
#define SYMBOL_PREFIX(prefix) SYMBOL_PREFIX_(prefix)
uint64_t read_provider(uint64_t address)
    __asm__(SYMBOL_PREFIX(__USER_LABEL_PREFIX__) "bounded_reader");
uint64_t read_provider(uint64_t address) {
  return *(uint32_t *)(uintptr_t)address;
}
)";
          Oracle += R"(
static unsigned observed;
int rand(void) { ++observed; return 17; }
int main(void) { return read_neighbor() != 37 || observed != 1; }
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
  }
}

TEST(Win64CallContract,
     ParameterCopiesDistinguishEntrySeedsFromFirstDefinitions) {
  for (unsigned Mode = 0; Mode < 4; ++Mode) {
    SCOPED_TRACE(Mode);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    const auto Register = [](int Id, uint64_t Offset, int Version = 0) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.TheArch = Arch::X64;
      V.Id = Id;
      V.RegOff = Offset;
      V.SSAVer = Version;
      V.Size = 8;
      return V;
    };
    const auto RCX = Register(10, x86reg::RCX);
    const auto RDX = Register(11, x86reg::RDX);
    const auto RDI = Register(12, x86reg::RDI, 1);
    MedFunc Func;
    Func.Entry = Text;
    Func.Name = "copy_value";
    Func.CC = CallingConv::Win64;
    Func.ReturnType = NdType::makeInt(8, false);
    for (const auto &Input : {RCX, RDX}) {
      auto Param = Input;
      Param.Kind = MedVar::Param;
      Func.Params.push_back(Param);
    }
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    const auto Append = [&](NdOp Opcode, MedVar Output, MedVar Input) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.addInput(Input);
      Block.Ops.push_back(Op);
    };
    if (Mode == 1)
      Append(NdOp::COPY, RCX, RCX);
    if (Mode == 2) {
      Append(NdOp::COPY, RDX, RDX);
      Append(NdOp::INT_NEGATE, RCX, RDX);
    }
    if (Mode == 3) {
      Append(NdOp::COPY, RDX, RDX);
      Append(NdOp::BRANCH, {}, MedVar::makeConst(Text + 0x10, 8));
      Block.Succs = {1};
      Func.Blocks.push_back(std::move(Block));
      Block = MedBlock{};
      Block.Id = 1;
      Block.StartAddr = Text + 0x10;
      Block.Preds = {0};
      PhiNode Phi;
      Phi.Output = RCX;
      Phi.Args = {{0, RDX}};
      Block.Phis.push_back(std::move(Phi));
    }
    Append(NdOp::COPY, RDI, RCX);
    Append(NdOp::RETURN, {}, RDI);
    Func.Blocks.push_back(std::move(Block));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      if (LLVM) {
        llvm::LLVMContext Context;
        auto Module =
            MedLLVMEmitter().emit({Func}, Context, "entry_copies", Arch::X64,
                                  {}, &Image, BinaryFormat::COFF);
        ASSERT_TRUE(Module);
        ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, Output, Options));
      } else {
        MedToHighConverter Converter;
        Converter.setBinaryImage(&Image);
        auto High = Converter.convert(Func, Arch::X64);
        ASSERT_TRUE(HighCEmitter().emit({High}, Output, Options));
      }
      const std::string Harness = R"(
int main(void) {
  uint64_t a = UINT64_C(0xfedcba9876543210);
  for (unsigned i = 0; i < 64; ++i) {
    uint64_t b = a ^ UINT64_C(0x1020304050607080);
    uint64_t expected = MODE == 3 ? b : MODE == 2 ? ~b : a;
    if ((uint64_t)copy_value(a, b) != expected) return 1;
    a ^= a << 13;
    a ^= a >> 7;
    a ^= a << 17;
  }
  return 0;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + "\n#define MODE " + std::to_string(Mode) + "\n" + Harness,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}

TEST(Win64CallContract, SavedParameterReplacedByCallResultKeepsTheNewValue) {
  constexpr va_t Provider = Text + 0x80;
  for (bool Narrow : {false, true}) {
    SCOPED_TRACE(Narrow);
    std::vector<uint8_t> Code(0x90, 0xCC);
    std::vector<uint8_t> Caller = {
        0x57, // push rdi
        0x48, 0x83,
        0xEC, 0x20, // sub rsp,32
        0x48, 0x89,
        0xCF,       // mov rdi,rcx: save the incoming parameter
        0x85, 0xD2, // test edx,edx
        0x74, uint8_t(Narrow ? 7 : 8),
        0xE8};
    const auto Displacement = rel32(Text + Caller.size() + 4, Provider);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    if (!Narrow)
      Caller.push_back(0x48);
    Caller.insert(Caller.end(), {0x89, 0xC7}); // mov [e/r]di,[e/r]ax
    if (!Narrow)
      Caller.push_back(0x48);
    Caller.insert(Caller.end(),
                  {0x89, 0xF8,             // mov [e/r]ax,[e/r]di: observe join
                   0x48, 0x83, 0xC4, 0x20, // add rsp,32
                   0x5F, 0xC3});
    put(Code, Text, Caller);
    put(Code, Provider,
        {0x48, 0x89, 0xC8,         // mov rax,rcx
         0x48, 0xF7, 0xD0, 0xC3}); // not rax; ret
    const auto Image = makeImage(
        Code, {{Text, "replace_saved"}, {Provider, "replacement_value"}}, {});
    std::string Native;
    llvm::raw_string_ostream Oracle(Native);
    Oracle << R"(
#include <string.h>
#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>
static int check_native(uint64_t value, uint32_t flag, uint64_t expected) {
  static const uint8_t bytes[] = {)";
    for (uint8_t Byte : Code)
      Oracle << unsigned(Byte) << ',';
    Oracle << R"(};
  uint8_t *mapping = mmap(0, sizeof(bytes) + 16,
      PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, bytes, sizeof(bytes));
  __builtin___clear_cache((char *)code, (char *)code + sizeof(bytes));
  uint64_t actual = ((uint64_t (__attribute__((ms_abi)) *)(uint64_t, uint32_t))code)(value, flag);
  int bad = actual != expected;
  return munmap(mapping, sizeof(bytes) + 16) ? 1 : bad;
}
#else
static int check_native(uint64_t value, uint32_t flag, uint64_t expected) { return 0; }
#endif
)";
    for (bool OmitCallee : {false, true})
      for (bool NoOpt : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << OmitCallee << ':' << NoOpt << ':' << LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee)
            Options.OnlyFunctionEntries.insert(Provider);
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          Options.LiftMode = LLVM;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          const std::string ProviderSource =
              OmitCallee ? (LLVM ? "uint64_t replacement_value(uint64_t value) "
                                   "{ return ~value; }\n"
                                 : "int64_t replacement_value(int64_t value) { "
                                   "return ~value; }\n")
                         : "";
          const std::string Harness = R"(
int main(void) {
  uint64_t value = UINT64_C(0xfedcba9876543210);
  for (unsigned i = 0; i < 64; ++i) {
    for (uint32_t flag = 0; flag < 2; ++flag) {
      uint64_t expected = flag ? ~value : value;
      if (NARROW_RESULT) expected = (uint32_t)expected;
      if (check_native(value, flag, expected)) return 1;
      uint64_t actual = (uint64_t)replace_saved(value, flag);
      if (NARROW_RESULT) actual = (uint32_t)actual;
      if (actual != expected) return 2;
    }
    value ^= value << 13;
    value ^= value >> 7;
    value ^= value << 17;
  }
  return 0;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + ProviderSource + Native + "\n#define NARROW_RESULT " +
                    std::to_string(Narrow) + "\n" + Harness,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
  }
}

void checkPartialOverwriteBorrow(bool ScalarStackCall) {
  constexpr va_t Consumer = Text + 0x80;
  const std::vector<unsigned> Depths = ScalarStackCall
                                           ? std::vector<unsigned>{2}
                                           : std::vector<unsigned>{1, 2, 3};
  for (unsigned Depth : Depths)
    for (bool Home : {false, true})
      for (bool ReadsNeighbor : {false, true}) {
        SCOPED_TRACE(Depth);
        SCOPED_TRACE(Home);
        SCOPED_TRACE(ReadsNeighbor);
        std::vector<uint8_t> Code(0x120, 0xCC);
        std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x38};
        const auto Random = throughSlot(Text + Caller.size(), Iat);
        Caller.insert(Caller.end(), Random.begin(), Random.end());
        // The call leaves RCX unavailable. Only the low byte of its spill is
        // overwritten before this complete bounded borrow. Positive offsets use
        // the caller's incoming home storage, outside the nested call's home.
        const uint8_t Slot = Home ? 0x40 : 0x28;
        Caller.insert(Caller.end(),
                      {0x48, 0x89, 0x4C, 0x24, Slot, 0xC6, 0x44, 0x24, Slot, 37,
                       0x48, 0x8D, 0x4C, 0x24, Slot, 0xE8});
        const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
        Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
        Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
        put(Code, Text, Caller);
        const va_t Leaf = Consumer + 0x40 * (Depth - 1);
        if (ScalarStackCall) {
          // Read just the initialized byte, then pass it as the fifth scalar
          // argument. Native and selected bodies must share the same stack
          // footprint, including the scalar slot the helper actually reads.
          std::vector<uint8_t> Reader = {0x48, 0x83, 0xEC, 0x38};
          const std::vector<uint8_t> Load =
              ReadsNeighbor ? std::vector<uint8_t>{0x0F, 0xB6, 0x41, 1}
                            : std::vector<uint8_t>{0x0F, 0xB6, 0x01};
          Reader.insert(Reader.end(), Load.begin(), Load.end());
          Reader.insert(Reader.end(),
                        {0x89, 0x44, 0x24, 0x20,       // mov [rsp+20h],eax
                         0xB9, 1,    0,    0,    0,    // mov ecx,1
                         0xBA, 2,    0,    0,    0,    // mov edx,2
                         0x41, 0xB8, 3,    0,    0, 0, // mov r8d,3
                         0x41, 0xB9, 4,    0,    0, 0,
                         0xE8}); // mov r9d,4; call
          const auto Jump = rel32(Consumer + Reader.size() + 4, Leaf);
          Reader.insert(Reader.end(), Jump.begin(), Jump.end());
          Reader.insert(Reader.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
          put(Code, Consumer, Reader);
          put(Code, Leaf,
              {0x8B, 0x44, 0x24, 0x28, // mov eax,[rsp+28h]
               0x01, 0xC8,             // add eax,ecx
               0x01, 0xD0,             // add eax,edx
               0x44, 0x01, 0xC0,       // add eax,r8d
               0x44, 0x01, 0xC8,       // add eax,r9d
               0xC3});
        } else {
          for (unsigned Level = 0; Level + 1 < Depth; ++Level) {
            const va_t Relay = Consumer + 0x40 * Level;
            std::vector<uint8_t> Forward = {0x48, 0x83, 0xEC, 0x28, 0xE8};
            const auto Jump = rel32(Relay + Forward.size() + 4, Relay + 0x40);
            Forward.insert(Forward.end(), Jump.begin(), Jump.end());
            Forward.insert(Forward.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
            put(Code, Relay, Forward);
          }
          put(Code, Leaf,
              ReadsNeighbor ? std::vector<uint8_t>{0x0F, 0xB6, 0x41, 1, 0xC3}
                            : std::vector<uint8_t>{0x0F, 0xB6, 0x01, 0xC3});
        }
        std::vector<std::pair<va_t, const char *>> Names{
            {Text, "partial_borrow"}, {Consumer, "byte_reader"}};
        const char *RelayNames[] = {"byte_reader", "byte_relay_one",
                                    "byte_relay_two"};
        for (unsigned Level = 1; Level < Depth; ++Level)
          Names.emplace_back(Consumer + 0x40 * Level, RelayNames[Level]);
        const auto Image = makeImage(Code, Names, {"rand"});
        std::string NativeOracle;
        llvm::raw_string_ostream Native(NativeOracle);
        Native << R"(
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#include <string.h>
static uint64_t native_seed;
static __attribute__((ms_abi)) int machine_rand(void) {
  ++observed;
  __asm__ volatile("mov %0, %%rcx" : : "r"(native_seed) : "rcx");
  return 17;
}
static int check_native(uint64_t seed) {
  static const uint8_t original[] = {
)";
        for (uint8_t Byte : Code)
          Native << unsigned(Byte) << ',';
        Native << "};\n  const size_t size = " << Iat - Text + 8 << R"(;
  uint8_t *mapping = mmap(0, size + 16, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  uintptr_t random = (uintptr_t)machine_rand;
)";
        Native << "  memcpy(code + " << Iat - Text << ", &random, 8);\n";
        Native << R"(
  native_seed = seed;
  observed = 0;
  __builtin___clear_cache((char *)code, (char *)code + size);
  uint64_t actual = ((uint64_t (__attribute__((ms_abi)) *)(void))code)();
  int bad = actual != BORROW_EXPECTED || observed != 1;
  if (munmap(mapping, size + 16)) return 1;
  return bad;
}
#else
static int check_native(uint64_t seed) { return 0; }
#endif
)";
        for (bool OmitCallee : {false, true})
          for (bool NoOpt : {false, true})
            for (bool LLVM : {false, true}) {
              SCOPED_TRACE(OmitCallee);
              SCOPED_TRACE(NoOpt);
              SCOPED_TRACE(LLVM);
              llvm::LLVMContext Context;
              PipelineOptions Options;
              Options.EmitDumpOutput = false;
              Options.OnlyFunctionEntries = {Text};
              if (!OmitCallee)
                for (unsigned Level = 0; Level < Depth; ++Level)
                  Options.OnlyFunctionEntries.insert(Consumer + 0x40 * Level);
              Options.NoOpt = NoOpt;
              Options.SourceProjection = true;
              Options.LiftMode = LLVM;
              auto Result = Pipeline().run(Image, Context, Options);
              ASSERT_TRUE(Result.Success) << Result.Error;
              std::string Source;
              llvm::raw_string_ostream Output(Source);
              CEmitterOptions COptions;
              COptions.TheArch = Image.Arch;
              COptions.Format = Image.Format;
              COptions.Image = &Image;
              ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                                     COptions, nullptr, &Image)
                               : HighCEmitter().emit(Result.HighFuncs, Output,
                                                     COptions));
              const bool Unknown =
                  Source.find("__builtin_trap") != std::string::npos;
              EXPECT_EQ(Unknown, ReadsNeighbor) << Source;
              if (ReadsNeighbor || Unknown)
                continue;
              std::string Oracle;
              if (OmitCallee)
                Oracle = R"(
#define SYMBOL_PREFIX_(prefix) #prefix
#define SYMBOL_PREFIX(prefix) SYMBOL_PREFIX_(prefix)
uint64_t byte_provider(uint64_t address)
    __asm__(SYMBOL_PREFIX(__USER_LABEL_PREFIX__) "byte_reader");
uint64_t byte_provider(uint64_t address) {
  return *(uint8_t *)(uintptr_t)address + BORROW_EXPECTED - 37;
}
)";
              Oracle += R"(
static unsigned observed;
int rand(void) { ++observed; return 17; }
static int check_native(uint64_t seed);
int main(void) {
  for (unsigned i = 0; i < 32; ++i) {
    observed = 0;
    if (partial_borrow() != BORROW_EXPECTED || observed != 1) return 1;
    if (check_native(UINT64_C(0xFEDCBA9876543210) ^
                     (uint64_t)i * UINT64_C(0x100010001))) return 2;
  }
  return 0;
}
)";
              for (llvm::StringRef Level : {"-O0", "-O2"})
                source_call_execution_test::compileAndRun(
                    Source + "\n#define BORROW_EXPECTED " +
                        std::to_string(ScalarStackCall ? 47 : 37) + "\n" +
                        Oracle + NativeOracle,
                    {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
            }
      }
}

TEST(Win64CallContract, PartialOverwriteBeforeBorrowDropsOnlyUnreadBytes) {
  checkPartialOverwriteBorrow(false);
}

TEST(Win64CallContract, ScalarStackCallKeepsBorrowedReadExtent) {
  checkPartialOverwriteBorrow(true);
}

TEST(Win64CallContract, BoundIntegerOperandsAgreeAcrossSourceRoutes) {
  constexpr va_t Consumer = Text + 0x80;
  std::vector<uint8_t> Code(0xA0, 0xCC);
  std::vector<uint8_t> Invoke = {
      0xB9, 0x0D, 0x00, 0x00, 0x00,       // mov ecx,13
      0xBA, 0x01, 0x01, 0x00, 0x00,       // mov edx,257
      0x41, 0xB8, 0x03, 0x00, 0x01, 0x00, // mov r8d,65539
      0x49, 0xB9, 0x07, 0x00, 0x00, 0x00, // mov r9,100000007h
      0x01, 0x00, 0x00, 0x00, 0xE8};
  const auto Displacement = rel32(Text + 4 + Invoke.size() + 4, Consumer);
  Invoke.insert(Invoke.end(), Displacement.begin(), Displacement.end());
  put(Code, Text, framed({Invoke}));
  put(Code, Consumer,
      {0x48, 0x8D, 0x04, 0x11, // lea rax,[rcx+rdx]
       0x4C, 0x01, 0xC0,       // add rax,r8
       0x4C, 0x31, 0xC8,       // xor rax,r9
       0xC3});
  const BinaryImage Image = makeImage(
      Code, {{Text, "call_bound_values"}, {Consumer, "combine_values"}}, {});
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text, Consumer};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
      } else
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      const std::string Oracle = R"(
int main(void) {
  const uint64_t expected = (UINT64_C(13) + 257 + 65539) ^ UINT64_C(0x100000007);
  return (uint64_t)call_bound_values() != expected;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(Win64CallContract, StackInputRequiresPhysicalDirectCallAndSlot) {
  constexpr va_t Target = Text + 5;
  auto Image = makeImage({0xe8, 0, 0, 0, 0, 0xc3},
                         {{Text, "caller"}, {Target, "callee"}}, {});
  int LastVersion = 0;
  const auto Input = [&](va_t Site, va_t Callee, int64_t Offset,
                         uint16_t Bytes) {
    auto V = MedVar::makeUnspecified(Bytes, Arch::X64);
    Win64CallStackInput::bind(V, &Image, Site, Callee, Offset, LastVersion);
    return V;
  };
  const auto Fifth = Input(Text, Target, 32, 8);
  const auto Sixth = Input(Text, Target, 40, 8);
  ASSERT_TRUE(Win64CallStackInput::from(Fifth));
  EXPECT_NE(Fifth, Sixth);
  auto HighFifth = HighExpr::makeUndef(8);
  auto HighSixth = HighExpr::makeUndef(8);
  HighFifth->Var = Fifth;
  HighSixth->Var = Sixth;
  EXPECT_TRUE(HighFifth->structuralEq(*HighFifth));
  EXPECT_FALSE(HighFifth->structuralEq(*HighSixth));
  EXPECT_FALSE(HighFifth->structuralEq(*HighExpr::makeUndef(8)));
  EXPECT_FALSE(Win64CallStackInput::from(Input(Text, Target, 24, 8)));
  EXPECT_FALSE(Win64CallStackInput::from(Input(Text, Target, 33, 8)));
  EXPECT_FALSE(Win64CallStackInput::from(Input(Text, Target, 32, 4)));
  EXPECT_FALSE(Win64CallStackInput::from(Input(Text, Text, 32, 8)));
  EXPECT_FALSE(Win64CallStackInput::from(Input(Target, Target, 32, 8)));
  Image.IsRelocatable = true;
  EXPECT_FALSE(Win64CallStackInput::from(Input(Text, Target, 32, 8)));
  EXPECT_EQ(LastVersion, 2);
}

TEST(Win64CallContract, UnusedOriginalStackWordRequiresNoBinding) {
  llvm::LLVMContext Context;
  llvm::Module Module("unused-slot", Context);
  llvm::IRBuilder<> B(Context);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), false),
      llvm::GlobalValue::ExternalLinkage, "ignore_original_word", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  auto *Word = llvm_win64_call_stack::create(B, {Text, 32});
  EXPECT_TRUE(llvm_source_unknown::isValue(Word));
  B.CreateRetVoid();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, {}));
  EXPECT_EQ(Source.find("NEVERD_WIN64_CALL_STACK_U64"), std::string::npos);
  EXPECT_EQ(Source.find(llvm_win64_call_stack::Name.str()), std::string::npos);
}

TEST(Win64CallContract, JoinedSourceObservationsKeepTheirCallCoordinates) {
  llvm::LLVMContext Context;
  llvm::Module Module("original-slots", Context);
  llvm::IRBuilder<> B(Context);
  // The image can already own this spelling. It keeps its own signature.
  auto *Collision = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), false),
      llvm::GlobalValue::ExternalLinkage, llvm_win64_call_stack::Name, Module);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt1Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "choose_original_slot", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", F);
  auto *Left = llvm::BasicBlock::Create(Context, "left", F);
  auto *Right = llvm::BasicBlock::Create(Context, "right", F);
  B.SetInsertPoint(Entry);
  B.CreateCondBr(F->getArg(0), Left, Right);
  B.SetInsertPoint(Left);
  B.CreateRet(llvm_win64_call_stack::create(B, {Text, 32}));
  B.SetInsertPoint(Right);
  B.CreateRet(llvm_win64_call_stack::create(B, {Text + 17, 32}));
  EXPECT_FALSE(llvm_win64_call_stack::isProvider(*Collision));
  Pipeline::optimizeOrPromoteModule(Module);
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));

  std::set<va_t> Sites;
  auto Note = [&](const llvm::Value *V) {
    const auto *I = llvm::dyn_cast<llvm::ConstantInt>(V);
    ASSERT_NE(I, nullptr);
    Sites.insert(I->getZExtValue());
  };
  const auto *Optimized = Module.getFunction("choose_original_slot");
  ASSERT_NE(Optimized, nullptr);
  for (const auto &Block : *Optimized)
    for (const auto &Inst : Block) {
      const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
      if (!Call || !Call->getCalledFunction() ||
          !llvm_win64_call_stack::isProvider(*Call->getCalledFunction()))
        continue;
      const auto *Slot =
          llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(1));
      ASSERT_NE(Slot, nullptr);
      EXPECT_EQ(Slot->getZExtValue(), 32u);
      auto *PC = Call->getArgOperand(0);
      if (auto *Select = llvm::dyn_cast<llvm::SelectInst>(PC)) {
        Note(Select->getTrueValue());
        Note(Select->getFalseValue());
      } else if (auto *Phi = llvm::dyn_cast<llvm::PHINode>(PC)) {
        for (const auto &Incoming : Phi->incoming_values())
          Note(Incoming.get());
      } else {
        Note(PC);
      }
    }
  EXPECT_EQ(Sites, (std::set<va_t>{Text, Text + 17}));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, {}));
  EXPECT_NE(Source.find("NEVERD_WIN64_CALL_STACK_U64("), std::string::npos);
  EXPECT_EQ(Source.find("__builtin_trap()"), std::string::npos);
}

TEST(Win64CallContract, SourceCanBindOneOriginalOutgoingWordAtItsCall) {
  constexpr va_t Target = Text + 0x80;
  for (bool Stored : {false, true}) {
    std::vector<uint8_t> Code(0xa0, 0xcc);
    std::vector<uint8_t> Caller = {0x48, 0x83, 0xec, 0x38}; // sub rsp,38h
    if (Stored)
      Caller.insert(Caller.end(),
                    {0x48, 0x89, 0x4c, 0x24, 0x20});          // slot 5 = rcx
    Caller.insert(Caller.end(), {0xc6, 0x44, 0x24, 0x28, 1}); // slot 6 = byte 1
    const va_t Site = Text + Caller.size();
    Caller.push_back(0xe8);
    const auto Displacement = rel32(Site + 5, Target);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xc4, 0x38, 0xc3});
    put(Code, Text, Caller);
    put(Code, Target,
        {0x0f, 0xb6, 0x44, 0x24, 0x30, // movzx eax,byte [rsp+30h]
         0x48, 0x33, 0x44, 0x24, 0x28, // xor rax,[rsp+28h]
         0xc3});
    auto Image =
        makeImage(Code, {{Text, "pass_stack"}, {Target, "take_stack"}}, {});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << "stored=" << Stored << " LLVM=" << LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
      }
      const std::string Operand = "NEVERD_WIN64_CALL_STACK_U64(0x" +
                                  llvm::utohexstr(Site) + "ULL, 32U)";
      EXPECT_EQ(Source.find(Operand) != std::string::npos, !Stored) << Source;
      EXPECT_EQ(Source.find("#ifndef NEVERD_WIN64_CALL_STACK_U64") !=
                    std::string::npos,
                !Stored);
      EXPECT_EQ(Source.find("extern uint64_t neverd_win64_call_stack_u64(") !=
                    std::string::npos,
                !Stored);
      EXPECT_NE(Source.find("take_stack("), std::string::npos);
      // The callee body proves the fixed signature even where its fifth
      // word needs an external provider. Do not give it an open alias.
      const llvm::StringRef Declaration =
          LLVM ? "uint64_t take_stack(uint64_t, uint64_t, uint64_t, uint64_t, "
                 "uint64_t, uint64_t);"
               : "extern int64_t take_stack(int64_t, int64_t, int64_t, "
                 "int64_t, int64_t, int64_t);";
      EXPECT_TRUE(llvm::StringRef(Source).contains(Declaration)) << Source;
      EXPECT_FALSE(llvm::StringRef(Source).contains(", take_stack) __asm__("));
      for (llvm::StringRef Dialect : {"-std=gnu11", "-std=gnu2x"})
        source_call_execution_test::checkSyntax(
            Source, {"--target=x86_64-w64-windows-gnu", "-ffreestanding",
                     "-Werror=deprecated-non-prototype", Dialect});
      for (const auto Memory :
           {Win64PrecallMemory::FlatV6, Win64PrecallMemory::WindowV6}) {
        COptions.PrecallMemory = Memory;
        COptions.PrecallEntry = Text;
        std::string Bound;
        llvm::raw_string_ostream BoundOut(Bound);
        if (LLVM) {
          const auto *Entry = Result.LlvmModule->getFunction("pass_stack");
          ASSERT_NE(Entry, nullptr);
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, BoundOut,
                                          COptions, nullptr, &Image, Entry));
        } else {
          auto Functions = Result.HighFuncs;
          HighFunc Companion;
          Companion.Entry = Target + 16;
          Companion.Name = "stack_companion";
          Companion.ReturnType = NdType::makeInt(8, false);
          HighStmt Return;
          Return.Kind = StmtKind::Return;
          Return.RetVal = HighExpr::makeConst(17, 8);
          Companion.Body.push_back(std::move(Return));
          Functions.insert(Functions.begin(), std::move(Companion));
          ASSERT_TRUE(HighCEmitter().emit(Functions, BoundOut, COptions));
          EXPECT_TRUE(llvm::StringRef(Bound).contains("stack_companion("));
          EXPECT_FALSE(llvm::StringRef(Bound).contains(
              "stack_companion_from_precall_v6("));
          if (!Stored && Memory == Win64PrecallMemory::FlatV6)
            for (llvm::StringRef Dialect : {"-std=gnu11", "-std=gnu2x"})
              source_call_execution_test::checkSyntax(
                  Bound, {"--target=x86_64-w64-windows-gnu", "-ffreestanding",
                          "-Werror=deprecated-non-prototype", Dialect});
        }
        EXPECT_EQ(
            llvm::StringRef(Bound).contains("pass_stack_from_precall_v6("),
            !Stored);
        EXPECT_FALSE(
            llvm::StringRef(Bound).contains("NEVERD_WIN64_CALL_STACK_U64"));
        const std::string Read =
            "__neverd_read_precall_word(&__neverd_precall, 0x" +
            llvm::utohexstr(Site) + "ULL, 32U";
        EXPECT_EQ(llvm::StringRef(Bound).contains(Read), !Stored);
        EXPECT_TRUE(llvm::StringRef(Bound).contains(Declaration)) << Bound;
        EXPECT_FALSE(llvm::StringRef(Bound).contains(", take_stack) __asm__("));
        EXPECT_EQ(llvm::StringRef(Bound).contains(
                      "const uint64_t link_base = 0x" +
                      llvm::utohexstr(Image.Base) + "ULL;"),
                  !Stored);
        EXPECT_EQ(llvm::StringRef(Bound).contains(
                      "extern uint64_t neverd_win64_call_stack_u64("),
                  false);
        EXPECT_EQ(llvm::StringRef(Bound).contains(
                      "address - base > size - sizeof(word)"),
                  !Stored && Memory == Win64PrecallMemory::WindowV6);
        EXPECT_EQ(llvm::StringRef(Bound).contains("*cursor = 0;"), !Stored);
      }
    }
  }
}

TEST(Win64CallContract, OpenDeclarationsRequireIntegerUsesAtEveryCall) {
  constexpr va_t Words = Text + 5, Mixed = Text + 6, Typed = Text + 7;
  auto Image = makeImage({0xe8, 0, 0, 0, 0, 0xc3, 0xc3, 0xc3},
                         {{Text, "caller"},
                          {Words, "open_words"},
                          {Mixed, "mixed_slots"},
                          {Typed, "typed_word"}},
                         {});
  class Symbols : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Words && Address != Typed)
        return std::nullopt;
      FunctionSym Sym;
      Sym.Addr = Address;
      Sym.Name = Address == Words ? "open_words" : "typed_word";
      if (Address == Typed) {
        Sym.ReturnType = NdType::makeInt(4, false);
        Sym.Params.emplace_back("value", NdType::makeInt(4, false));
      }
      return Sym;
    }
  } Debug;
  int LastVersion = 0;
  auto Slot = HighExpr::makeUndef(8);
  Slot->Var = MedVar::makeUnspecified(8, Arch::X64);
  Win64CallStackInput::bind(Slot->Var, &Image, Text, Words, 32, LastVersion);
  ASSERT_TRUE(Win64CallStackInput::from(Slot->Var));

  HighFunc Caller;
  Caller.Entry = Text;
  Caller.Name = "caller";
  Caller.ReturnType = NdType::makeVoid();
  auto AddCall = [&](const char *Name, va_t Address,
                     std::vector<ExprPtr> Args) {
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(Name, Address, std::move(Args));
    Caller.Body.push_back(std::move(Call));
  };
  const auto Word = HighExpr::makeConst(1, 4);
  AddCall("open_words", Words, {Word, Word, Word, Word, Slot});
  AddCall("open_words", Words, {Word});
  AddCall("mixed_slots", Mixed, {Word});
  AddCall("mixed_slots", Mixed,
          {HighExpr::makeBitCast(Word, NdType::makeFloat(4))});
  AddCall("typed_word", Typed, {Word});

  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.PrecallEntry = Text;
  for (const auto Memory :
       {Win64PrecallMemory::None, Win64PrecallMemory::FlatV6}) {
    Options.PrecallMemory = Memory;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({Caller}, OS, Options, &Debug));
    const llvm::StringRef C(Source);
    EXPECT_TRUE(C.contains("__NEVERD_WIN64_OPEN(uint64_t, open_words)"));
    EXPECT_TRUE(C.contains("open_words(1)"));
    EXPECT_FALSE(C.contains(", mixed_slots)"));
    EXPECT_FALSE(C.contains(", typed_word)"));
    EXPECT_TRUE(C.contains("typed_word(uint32_t value)"));
  }
}

TEST(Win64CallContract, OpenCallsUseAttributesWithoutClangIdentity) {
  auto Image =
      makeImage({0xc3, 0xc3}, {{Text, "caller"}, {Text + 1, "open_words"}}, {});
  HighFunc Caller;
  Caller.Entry = Text;
  Caller.Name = "caller";
  Caller.ReturnType = NdType::makeVoid();
  for (unsigned Count : {0u, 1u, 5u}) {
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(
        "open_words", Text + 1,
        std::vector<ExprPtr>(Count, HighExpr::makeConst(1, 4)));
    Caller.Body.push_back(std::move(Call));
  }

  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Caller}, OS, Options));
  ASSERT_TRUE(llvm::StringRef(Source).contains(", open_words) __asm__("))
      << Source;
  // A compatible front end can advertise both attributes without defining
  // Clang's identity macro. Open integer calls must still compile as C17.
  source_call_execution_test::checkAssembly(
      Source, {"--target=x86_64-pc-windows-msvc", "-ffreestanding", "-std=c17",
               "-U__clang__", "-Werror=deprecated-non-prototype"});
}

TEST(Win64CallContract, MissingInteriorStackSlotCannotDiscardLaterArguments) {
  constexpr va_t Consumer = Text + 0x80;
  for (bool Initialized : {false, true}) {
    SCOPED_TRACE(Initialized);
    std::vector<uint8_t> Code(0xC0, 0xCC);
    std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x58, // sub rsp,58h
                                   0xB9, 1, 0, 0, 0,       // mov ecx,1
                                   0xBA, 2, 0, 0, 0,       // mov edx,2
                                   0x41, 0xB8, 3, 0, 0, 0, // mov r8d,3
                                   0x41, 0xB9, 4, 0, 0, 0, // mov r9d,4
                                   0x48, 0xC7, 0x44, 0x24, 0x20, 13, 0, 0, 0,
                                   0x48, 0xC7, 0x44, 0x24, 0x30, 29, 0, 0, 0,
                                   // Adjacent locals are not eighth/ninth args.
                                   0x48, 0xC7, 0x44, 0x24, 0x38, 47, 0, 0, 0,
                                   0x48, 0xC7, 0x44, 0x24, 0x40, 53, 0, 0, 0};
    if (Initialized) {
      const std::array<uint8_t, 9> Middle = {0x48, 0xC7, 0x44, 0x24, 0x28,
                                             99,   0,    0,    0};
      Caller.insert(Caller.end(), Middle.begin(), Middle.end());
    }
    Caller.push_back(0xE8);
    const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    for (uint8_t Byte : {0x48, 0x83, 0xC4, 0x58, 0xC3})
      Caller.push_back(Byte);
    put(Code, Text, Caller);
    put(Code, Consumer,
        {0x48, 0x83, 0xEC, 0x28,       // sub rsp,28h
         0x48, 0x8D, 0x44, 0x24, 0x58, // lea rax,[rsp+58h]
         0x48, 0x89, 0x44, 0x24, 0x20, // spill address of sixth slot
         0x48, 0x8B, 0x44, 0x24, 0x50, // mov rax,[rsp+50h] (fifth)
         0x48, 0x03, 0x44, 0x24, 0x60, // add rax,[rsp+60h] (seventh)
         0x48, 0x01, 0xC8,             // add rax,rcx
         0x48, 0x01, 0xD0,             // add rax,rdx
         0x4C, 0x01, 0xC0,             // add rax,r8
         0x4C, 0x01, 0xC8,             // add rax,r9
         0x48, 0x83, 0xC4, 0x28, 0xC3});
    auto Image = makeImage(
        Code, {{Text, "call_sparse_stack"}, {Consumer, "read_sparse_stack"}},
        {});
    for (bool Selected : {false, true})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(Selected);
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries =
            Selected ? std::set<va_t>{Text} : std::set<va_t>{Text, Consumer};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        bool Observed = false;
        for (const auto &Function : Result.MedFuncs)
          if (Function.Entry == Text)
            for (const auto &Call : Function.CallInfos)
              if (Call.TargetAddr == Consumer) {
                Observed = true;
                EXPECT_EQ(Call.Args.size(), 7u);
                if (Call.Args.size() == 7u) {
                  EXPECT_EQ(Call.Args[6].ConstVal, 29u);
                  if (!Initialized)
                    EXPECT_EQ(Call.Args[5].Kind, MedVar::Unspecified);
                }
              }
        if (!LLVM) {
          std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
            if (!E)
              return;
            if (E->Kind == ExprKind::Call && E->CallAddr == Consumer) {
              Observed = true;
              EXPECT_EQ(E->Operands.size(), 7u);
            }
            for (const auto &Operand : E->Operands)
              Visit(Operand);
          };
          for (const auto &Function : Result.HighFuncs)
            if (Function.Entry == Text)
              walkStmts(Function.Body,
                        [&](const HighStmt &S) { forEachExpr(S, Visit); });
        }
        EXPECT_TRUE(Observed);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        }
        // An unwritten slot is unavailable, not invented padding. Execute the
        // same caller with defined bytes to check that the seventh value
        // reaches the independent arithmetic oracle on both source routes.
        if (Initialized && !Selected) {
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          if (LLVM)
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source +
                    "\nint main(void) { return call_sparse_stack() != 52; }\n",
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
      }
  }
}

TEST(Win64CallContract, UnreadRegisterHolesBeforeStackArgumentsStayUnread) {
  constexpr va_t Consumer = Text + 0x80;
  std::vector<uint8_t> Code(0xA0, 0xCC);
  std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x38};
  const auto Opaque = throughSlot(Text + Caller.size(), slot(0));
  Caller.insert(Caller.end(), Opaque.begin(), Opaque.end());
  const std::vector<uint8_t> Setup = {
      0xB9, 11,   0,    0,    0,                 // mov ecx,11
      0x41, 0xB8, 22,   0,    0,    0,           // mov r8d,22
      0x48, 0xC7, 0x44, 0x24, 0x20, 13, 0, 0, 0, // mov [rsp+20h],13
      0xE8};
  Caller.insert(Caller.end(), Setup.begin(), Setup.end());
  const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  for (uint8_t Byte : {0x48, 0x83, 0xC4, 0x38, 0xC3})
    Caller.push_back(Byte);
  put(Code, Text, Caller);
  put(Code, Consumer,
      {0x48, 0x8B, 0x44, 0x24, 0x28, // mov rax,[rsp+28h]
       0x48, 0x01, 0xC8,             // add rax,rcx
       0x4C, 0x01, 0xC0,             // add rax,r8
       0xC3});
  auto Image = makeImage(
      Code, {{Text, "call_stack_holes"}, {Consumer, "read_stack_holes"}},
      {"rand"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "rand", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text, Consumer};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
      } else
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
      const std::string Oracle =
          "\nint main(void) { return call_stack_holes() != 46; }\n";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(Win64CallContract, OverwrittenStackArgumentDoesNotDemandItsEntryBytes) {
  constexpr va_t Consumer = Text + 0x100;
  for (bool Partial : {false, true}) {
    SCOPED_TRACE(Partial);
    std::vector<uint8_t> Code(0x140, 0xCC);
    std::vector<uint8_t> Caller = {
        0x48, 0x83, 0xEC, 0x48, 0x48, 0xC7, 0x44, 0x24, 0x20, 5, 0, 0, 0,
        // The sixth argument is deliberately unwritten.
        0x48, 0xC7, 0x44, 0x24, 0x30, 29, 0, 0, 0, 0x48, 0xC7, 0x44, 0x24, 0x38,
        43, 0, 0, 0, 0x48, 0x8D, 0x4C, 0x24, 0x38, 0xE8};
    const va_t CallSite = Text + Caller.size() - 1;
    const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x48, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> Body;
    if (!Partial)
      Body.push_back(0x48);
    Body.insert(Body.end(),
                {0xC7, 0x44, 0x24, 0x30, 7,    0, 0, 0, // replace sixth
                 0x48, 0x8B, 0x01,             // read unrelated pointer
                 0x48, 0x03, 0x44, 0x24, 0x30, // read replaced sixth
                 0x48, 0x03, 0x44, 0x24, 0x38, // read seventh
                 0xC3});
    put(Code, Consumer, Body);
    const auto Image = makeImage(
        Code,
        {{Text, "call_overwritten_stack"}, {Consumer, "overwriting_consumer"}},
        {});
    std::string NativeOracle;
    llvm::raw_string_ostream Native(NativeOracle);
    Native << R"(
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#include <string.h>
static int check_native(uint64_t seed, uint64_t expected) {
  static const uint8_t original[] = {
)";
    for (uint8_t Byte : Body)
      Native << unsigned(Byte) << ',';
    Native << R"(};
  void *mapping = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  // UBSan inspects the prefix before indirect code targets.
  uint8_t *code = (uint8_t *)mapping + 16;
  memcpy(code, original, sizeof(original));
  __builtin___clear_cache((char *)code, (char *)code + sizeof(original));
  typedef uint64_t (__attribute__((ms_abi)) *callee_t)(
      uint64_t *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
  uint64_t pointee = 43;
  uint64_t actual = ((callee_t)code)(&pointee, 11, 13, 17, 5, seed, 29);
  int bad = actual != expected || pointee != 43;
  if (munmap(mapping, 4096)) return 1;
  return bad;
}
#else
static int check_native(uint64_t seed, uint64_t expected) { return 0; }
#endif
)";
    for (bool OmitCallee : {false, true})
      for (bool NoOpt : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(OmitCallee);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee)
            Options.OnlyFunctionEntries.insert(Consumer);
          Options.SourceProjection = true;
          Options.LiftMode = LLVM;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          const std::string Site = "0x" + llvm::utohexstr(CallSite) + "ULL";
          const std::string Operand =
              "NEVERD_WIN64_CALL_STACK_U64(" + Site + ", 40U)";
          ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          EXPECT_EQ(Source.find(Operand) != std::string::npos, Partial)
              << Source;
          std::string Oracle =
              "\n#define LIVE_MASK " +
              std::string(Partial ? "UINT64_C(0xffffffff00000000)" : "0") +
              "\n#define CALL_SITE " + Site + R"(
static uint64_t input_word;
static unsigned reads;
uint64_t neverd_win64_call_stack_u64(uint64_t pc, uint32_t offset) {
  if (pc != CALL_SITE || offset != 40) __builtin_trap();
  ++reads;
  return input_word;
}
)";
          if (OmitCallee)
            Oracle += R"(
#define SYMBOL_PREFIX_(prefix) #prefix
#define SYMBOL_PREFIX(prefix) SYMBOL_PREFIX_(prefix)
uint64_t stack_provider(uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t)
    __asm__(SYMBOL_PREFIX(__USER_LABEL_PREFIX__) "overwriting_consumer");
uint64_t stack_provider(uint64_t pointer, uint64_t a1, uint64_t a2,
                        uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6) {
  return *(uint64_t *)(uintptr_t)pointer + (a5 & LIVE_MASK) + 7 + a6;
}
)";
          Oracle += R"(
static int check_native(uint64_t seed, uint64_t expected);
int main(void) {
  for (unsigned i = 0; i < 32; ++i) {
    input_word = UINT64_C(0xFEDCBA9876543210) ^
                 (uint64_t)i * UINT64_C(0x100010001);
    uint64_t expected = (input_word & LIVE_MASK) + 79;
    reads = 0;
    if ((uint64_t)call_overwritten_stack() != expected ||
        reads != (LIVE_MASK != 0)) return 1;
    if (check_native(input_word, expected)) return 2;
  }
  return 0;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Oracle + NativeOracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
  }
}

TEST(Win64CallContract, BranchStackArgumentsKeepTheirEdgeValues) {
  for (bool ByteArgument : {false, true})
    for (bool Nested : {false, true}) {
      SCOPED_TRACE(ByteArgument);
      SCOPED_TRACE(Nested);
      constexpr va_t Consumer = Text + 0x100;
      std::vector<uint8_t> Code(0x140, 0xCC);
      std::vector<uint8_t> Caller = {
          0x48, 0x83, 0xEC, 0x48,        // sub rsp,48h
          0x48, 0x89, 0x54, 0x24, 0x30,  // mov [rsp+30h],rdx
          0x48, 0x8D, 0x42, 17,          // lea rax,[rdx+17]
          0x48, 0x89, 0x44, 0x24, 0x38}; // mov [rsp+38h],rax
      size_t OuterJump = 0;
      if (Nested) {
        Caller.insert(Caller.end(), {0xF6, 0xC1, 2, 0x75, 0});
        OuterJump = Caller.size() - 1;
      }
      Caller.insert(Caller.end(), {0xF6, 0xC1, 1, 0x75, 0});
      const size_t OtherJump = Caller.size() - 1;
      Caller.insert(Caller.end(),
                    {0x48, 0x8D, 0x44, 0x24, 0x30, // lea rax,[rsp+30h]
                     0x48, 0x89, 0x44, 0x24, 0x20});
      if (!ByteArgument)
        Caller.push_back(0x48);
      Caller.insert(Caller.end(), {uint8_t(ByteArgument ? 0x88 : 0x89), 0x54,
                                   0x24, 0x28, 0xEB, 0});
      const size_t JoinJump = Caller.size() - 1;
      Caller[OtherJump] = Caller.size() - OtherJump - 1;
      Caller.insert(Caller.end(),
                    {0x48, 0x8D, 0x44, 0x24, 0x38, // lea rax,[rsp+38h]
                     0x48, 0x89, 0x44, 0x24, 0x20, 0x48, 0x8D, 0x42,
                     29}); // lea rax,[rdx+29]
      if (!ByteArgument)
        Caller.push_back(0x48);
      Caller.insert(Caller.end(),
                    {uint8_t(ByteArgument ? 0x88 : 0x89), 0x44, 0x24, 0x28});
      Caller[JoinJump] = Caller.size() - JoinJump - 1;
      if (Nested) {
        // The two inner stores first meet here, then meet a third definition
        // at the call. Each join needs its own edge-selected memory value.
        Caller.insert(Caller.end(), {0x4C, 0x8D, 0x42, 7, 0xEB, 0});
        // r8 = value + 7 keeps the inner join observable through the call.
        const size_t FinalJump = Caller.size() - 1;
        Caller[OuterJump] = Caller.size() - OuterJump - 1;
        Caller.insert(Caller.end(), {0x48, 0x8D, 0x44, 0x24, 0x30, 0x48, 0x89,
                                     0x44, 0x24, 0x20, 0x48, 0x8D, 0x42, 53});
        if (!ByteArgument)
          Caller.push_back(0x48);
        Caller.insert(Caller.end(),
                      {uint8_t(ByteArgument ? 0x88 : 0x89), 0x44, 0x24, 0x28});
        Caller.insert(Caller.end(), {0x41, 0xB8, 11, 0, 0, 0});
        Caller[FinalJump] = Caller.size() - FinalJump - 1;
      }
      Caller.insert(Caller.end(), {0x31, 0xC9, 0x31, 0xD2});
      if (!Nested)
        Caller.insert(Caller.end(), {0x45, 0x31, 0xC0});
      Caller.insert(Caller.end(), {0x45, 0x31, 0xC9, 0xE8});
      const auto Call = rel32(Text + Caller.size() + 4, Consumer);
      Caller.insert(Caller.end(), Call.begin(), Call.end());
      Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x48, 0xC3});
      put(Code, Text, Caller);
      std::vector<uint8_t> Body = {0x48, 0x8B, 0x44, 0x24,
                                   0x28, 0x48, 0x8B, 0x00};
      if (ByteArgument)
        Body.insert(Body.end(), {0x0F, 0xB6, 0x54, 0x24, 0x30});
      else
        Body.insert(Body.end(), {0x48, 0x8B, 0x54, 0x24, 0x30});
      Body.insert(Body.end(), {0x48, 0x01, 0xD0});
      if (Nested)
        Body.insert(Body.end(), {0x4C, 0x01, 0xC0});
      Body.push_back(0xC3);
      put(Code, Consumer, Body);
      const auto Image = makeImage(
          Code,
          {{Text, "branch_stack_values"}, {Consumer, "read_branch_stack"}}, {});
      std::string Oracle;
      llvm::raw_string_ostream Native(Oracle);
      Native << "\n#define NESTED_JOIN " << unsigned(Nested) << "\n";
      Native << R"(
#include <string.h>
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
static int check_native(uint64_t flag, uint64_t value, uint64_t expected) {
  static const uint8_t original[] = {
)";
      for (uint8_t B : Code)
        Native << unsigned(B) << ',';
      Native << R"(};
  uint8_t *mapping = mmap(0, sizeof(original) + 16,
                          PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  // UBSan's indirect-function check may inspect the preceding type tag.
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  __builtin___clear_cache((char *)code, (char *)code + sizeof(original));
  uint64_t actual = ((uint64_t (__attribute__((ms_abi)) *)(uint64_t, uint64_t))code)(flag, value);
  int bad = actual != expected;
  if (munmap(mapping, sizeof(original) + 16)) return 1;
  return bad;
}
#else
static int check_native(uint64_t flag, uint64_t value, uint64_t expected) { return 0; }
#endif
int main(void) {
  uint64_t value = UINT64_C(0xfedcba9876543210);
  for (unsigned i = 0; i < 64; ++i) {
    for (uint64_t flag = 0; flag != (NESTED_JOIN ? 4 : 2); ++flag) {
      uint64_t extra = value + (flag & 2 ? 53 : flag & 1 ? 29 : 0);
)";
      if (ByteArgument)
        Native << "      extra = (uint8_t)extra;\n";
      Native << R"(
      uint64_t expected = value + ((flag & 1) && !(flag & 2) ? 17 : 0) + extra;
      if (NESTED_JOIN) expected += flag & 2 ? 11 : value + 7;
      if (check_native(flag, value, expected)) return 1;
      if ((uint64_t)branch_stack_values(flag, value) != expected) return 2;
    }
    value ^= value << 13; value ^= value >> 7; value ^= value << 17;
  }
  return 0;
}
)";
      for (bool OmitCallee : {false, true})
        for (bool LLVM : {false, true})
          for (bool NoOpt : {false, true}) {
            SCOPED_TRACE(testing::Message()
                         << OmitCallee << ':' << LLVM << ':' << NoOpt);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.OnlyFunctionEntries = {Text};
            if (!OmitCallee)
              Options.OnlyFunctionEntries.insert(Consumer);
            Options.LiftMode = LLVM;
            Options.SourceProjection = true;
            Options.NoOpt = NoOpt;
            auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source;
            llvm::raw_string_ostream Output(Source);
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            if (LLVM) {
              ASSERT_TRUE(Result.LlvmModule);
              ASSERT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
              ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                              COptions, nullptr, &Image));
            } else
              ASSERT_TRUE(
                  HighCEmitter().emit(Result.HighFuncs, Output, COptions));
            EXPECT_EQ(Source.find("unknown value"), std::string::npos)
                << Source;
            if (OmitCallee || Source.find("unknown value") != std::string::npos)
              continue;
            for (llvm::StringRef Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  Source + Oracle,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
          }
    }
}

TEST(Win64CallContract, DebugNamedOmittedRuntimeKeepsItsFixedArity) {
  constexpr va_t Runtime = Text + 0x80;
  class PublicNames : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<std::string> functionName(va_t Address) const override {
      return Address == Runtime
                 ? std::optional<std::string>("__security_check_cookie")
                 : std::nullopt;
    }
  } Debug;
  std::vector<uint8_t> Code(0xA0, 0xCC);
  std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x28};
  const auto Random = throughSlot(Text + Caller.size(), Iat);
  Caller.insert(Caller.end(), Random.begin(), Random.end());
  Caller.insert(Caller.end(), {0xB9, 47, 0, 0, 0, 0xE8});
  const auto Displacement = rel32(Text + Caller.size() + 4, Runtime);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  Caller.insert(Caller.end(),
                {0xB8, 19, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Text, Caller);
  put(Code, Runtime, {0x48, 0x89, 0xC8, 0xC3}); // mov rax,rcx; ret
  const auto Image = makeImage(Code, {{Text, "checked_caller"}}, {"rand"});
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      if (LLVM) {
        const auto *Call = Result.MedFuncs.front().CallInfos.empty()
                               ? nullptr
                               : &Result.MedFuncs.front().CallInfos.back();
        ASSERT_TRUE(Call);
        EXPECT_EQ(Call->TargetName, "__security_check_cookie");
        EXPECT_EQ(Call->Args.size(), 1u);
      }
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                        &Debug, &Image));
      } else
        ASSERT_TRUE(
            HighCEmitter().emit(Result.HighFuncs, Output, COptions, &Debug));
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      const std::string Oracle =
          std::string("\nstatic unsigned cookie_calls;\n") +
          (LLVM ? "uint64_t __security_check_cookie(uint64_t cookie)"
                : "int64_t __security_check_cookie(int64_t cookie)") +
          R"( {
  cookie_calls += cookie == 47;
  return 0;
}
int main(void) { return checked_caller() != 19 || cookie_calls != 1; }
)";
      // The synthetic callee returns a value. Give its test implementation a
      // private symbol so it can coexist with the host CRT's void cookie check.
      const std::string HostSource =
          "#include <stdint.h>\n#include <stdlib.h>\n"
          "#define __security_check_cookie neverd_fixture_check_cookie\n" +
          Source + Oracle;
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            HostSource, {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(CallExitRegisters, ConditionalHomeSavesAreNotValueReads) {
  constexpr va_t Consumer = Text + 0x80;
  std::vector<uint8_t> Code(0xA0, 0xCC);
  std::vector<uint8_t> Caller = {
      0x85, 0xC9, 0x74, 0,          // test ecx,ecx; jz zero
      0x48, 0x89, 0x5C, 0x24, 0x08, // mov [rsp+8],rbx
      0x48, 0x83, 0xEC, 0x38,       // sub rsp,38h
      0x8B, 0xD9,                   // mov ebx,ecx
      0x48, 0x8D, 0x4C, 0x24, 0x20, // lea rcx,[rsp+20h]
      0xE8};
  const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  const std::vector<uint8_t> Restore = {
      0x8B, 0xC3,                          // mov eax,ebx
      0x48, 0x8B, 0x5C, 0x24, 0x40,        // mov rbx,[rsp+40h]
      0x48, 0x83, 0xC4, 0x38, 0xEB, 0x02}; // add rsp,38h; jmp shared ret
  Caller.insert(Caller.end(), Restore.begin(), Restore.end());
  Caller[3] = static_cast<uint8_t>(Caller.size() - 4);
  Caller.insert(Caller.end(), {0x31, 0xC0, 0xC3}); // xor eax,eax; ret
  put(Code, Text, Caller);
  put(Code, Consumer,
      {0x48, 0xC7, 0x01, 0, 0, 0, 0, // mov [rcx],0
       0x31, 0xC0, 0xC3});
  const auto Image = makeImage(
      Code, {{Text, "conditional_save"}, {Consumer, "clear_local"}}, {});
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text, Consumer};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
      } else
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      const std::string Oracle = R"(
int main(void) {
  return conditional_save(0) != 0 || conditional_save(19) != 19;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(CallExitRegisters, OverwrittenEntrySpillsAreNotValueReads) {
  constexpr va_t Consumer = Text + 0x80;
  for (bool Split : {false, true}) {
    std::vector<uint8_t> Code(0xA0, 0xCC);
    std::vector<uint8_t> Caller = {0x4C, 0x89, 0x4C, 0x24,
                                   0x20,                   // mov [rsp+20h],r9
                                   0x48, 0x83, 0xEC, 0x28, // sub rsp,28h
                                   0x48, 0x01, 0xD1,       // add rcx,rdx
                                   0x4C, 0x01, 0xC1,       // add rcx,r8
                                   0x48, 0x83, 0xC1, 19};  // add rcx,19
    if (Split) {
      Caller.insert(Caller.end(), {0x89, 0x4C, 0x24, 0x48, 0xC7, 0x44, 0x24,
                                   0x4C, 0, 0, 0, 0});
    } else {
      Caller.insert(Caller.end(), {0x48, 0x89, 0x4C, 0x24, 0x48});
    }
    Caller.insert(Caller.end(), {0x48, 0x8D, 0x4C, 0x24, 0x48, 0xE8});
    const auto Displacement = rel32(Text + Caller.size() + 4, Consumer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, Text, Caller);
    put(Code, Consumer, {0x48, 0x8B, 0x01, 0xC3});
    const auto Image =
        makeImage(Code, {{Text, "reused_home"}, {Consumer, "read_home"}}, {});
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(Split);
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text, Consumer};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          ASSERT_TRUE(
              LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
        } else
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
        ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source +
                  "\nint main(void) { return reused_home(1, 2, 3) != 25 || "
                  "reused_home(7, 11, 13) != 50; }\n",
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
  }
}

TEST(CallExitRegisters, ImageReadBeforeHomeResetDoesNotDemandSpilledInput) {
  for (unsigned Variant : {0, 1, 2, 3, 4, 5, 6, 7, 8}) {
    SCOPED_TRACE(Variant);
    const bool WholeRegisterForward = Variant >= 6;
    const bool ChainedForward = Variant == 7;
    const bool GSForward = Variant == 8;
    const bool CallAfterConsumer = Variant >= 3;
    const unsigned PrefixBytes =
        WholeRegisterForward ? 0 : (CallAfterConsumer ? 1 : Variant);
    const unsigned ExpectedCalls =
        ChainedForward ? 3 : (CallAfterConsumer ? 2 : 1);
    const bool ThroughWrapper = PrefixBytes != 0 || WholeRegisterForward;
    const unsigned Flag = GSForward          ? 1
                          : PrefixBytes == 1 ? 0x5A
                          : PrefixBytes == 2 ? 0xA55A
                                             : 0;
    constexpr va_t Wrapper = Text + 0x40;
    constexpr va_t Consumer = Text + 0x80;
    constexpr va_t Outer = Text + 0x100;
    constexpr va_t CookieCheck = Text + 0x180;
    constexpr va_t Global = Iat + 0x100;
    std::vector<uint8_t> Code(GSForward        ? 0x1A0
                              : ChainedForward ? 0x140
                                               : 0xC0,
                              0xCC);
    std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x28};
    const auto Random = throughSlot(Text + Caller.size(), Iat);
    Caller.insert(Caller.end(), Random.begin(), Random.end());
    if (PrefixBytes == 1)
      Caller.insert(Caller.end(), {0xB1, 0x5A}); // mov cl,5Ah
    else if (PrefixBytes == 2)
      Caller.insert(Caller.end(), {0x66, 0xB9, 0x5A, 0xA5}); // mov cx,A55Ah
    Caller.push_back(0xE8);
    const auto Call =
        rel32(Text + Caller.size() + 4, ChainedForward   ? Outer
                                        : ThroughWrapper ? Wrapper
                                                         : Consumer);
    Caller.insert(Caller.end(), Call.begin(), Call.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> Body = {0x48, 0x89, 0x4C, 0x24, 8, // mov [rsp+8],rcx
                                 0x53,                      // push rbx
                                 0x48, 0x83, 0xEC, 0x20};   // sub rsp,20h
    if (Variant == 5) {
      Body.insert(Body.end(),
                  {0x31, 0xC0,                   // xor eax,eax
                   0x48, 0x21, 0x44, 0x24, 0x30, // and [rsp+30h],rax
                   0x48, 0x8B, 0x5C, 0x24, 0x50, // mov rbx,[rsp+50h]
                   0x48, 0x8B, 0x1B});           // mov rbx,[rbx]
    } else {
      Body.insert(Body.end(), {0x48, 0x8B, 0x1D}); // mov rbx,[rip+global]
      const auto Data = rel32(Consumer + Body.size() + 4, Global);
      Body.insert(Body.end(), Data.begin(), Data.end());
      Body.insert(Body.end(),
                  {0x48, 0x83, 0x64, 0x24, 0x30, 0}); // and [rsp+30h],0
    }
    if (Variant >= 4)
      Body.insert(Body.end(),
                  {0xF6, 0xC3, 1,                // test bl,1
                   0x74, 7,                      // jz other overwrite
                   0x48, 0x8D, 0x4C, 0x24, 0x30, // lea rcx,[rsp+30h]
                   0xEB, 5});                    // jmp reader
    Body.insert(Body.end(), {0x48, 0x8D, 0x4C, 0x24, 0x30});
    const auto Read = throughSlot(Consumer + Body.size(), Iat + 8);
    Body.insert(Body.end(), Read.begin(), Read.end());
    Body.insert(Body.end(), {0x48, 0x01, 0xD8, // add rax,rbx
                             0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
    put(Code, Consumer, Body);
    std::vector<uint8_t> Forwarder = {0x53,                   // push rbx
                                      0x0F, 0xB6, 0xD9,       // movzx ebx,cl
                                      0x48, 0x83, 0xEC, 0x20, // sub rsp,20h
                                      0xE8};
    if (PrefixBytes == 2)
      Forwarder[2] = 0xB7; // movzx ebx,cx
    if (WholeRegisterForward) {
      // No narrow entry view or spill in this wrapper: its complete incoming
      // register only flows into the consumer that destroys it on both arms.
      Forwarder.erase(Forwarder.begin() + 1, Forwarder.begin() + 4);
    }
    if (GSForward) {
      Forwarder[4] = 0x30;
      Forwarder.pop_back();
      Forwarder.insert(Forwarder.end(),
                       {0xB8, 0x34, 0x12, 0, 0,       // mov eax,1234h
                        0x48, 0x31, 0xE0,             // xor rax,rsp
                        0x48, 0x89, 0x44, 0x24, 0x28, // cookie above call home
                        0xE8});
    }
    if (Variant == 5) {
      Forwarder[7] = 0x30; // room for the consumer's fifth argument
      Forwarder.pop_back();
      Forwarder.insert(Forwarder.end(), {0x48, 0x8D, 0x05});
      const auto Pointer = rel32(Wrapper + Forwarder.size() + 4, Global);
      Forwarder.insert(Forwarder.end(), Pointer.begin(), Pointer.end());
      Forwarder.insert(Forwarder.end(), {0x48, 0x89, 0x44, 0x24, 0x20, 0xE8});
    }
    const auto Forward = rel32(Wrapper + Forwarder.size() + 4, Consumer);
    Forwarder.insert(Forwarder.end(), Forward.begin(), Forward.end());
    if (CallAfterConsumer) {
      // The later opaque call can observe stale RCX unless the consumer's
      // original control flow destroys it without leaving a live copy.
      Forwarder.insert(
          Forwarder.end(),
          {0x48, uint8_t(WholeRegisterForward ? 0x89 : 0x01), 0xC3});
      // mov rbx,rax for a whole-register forward; otherwise add rbx,rax.
      const auto Observe = throughSlot(Wrapper + Forwarder.size(), Iat);
      Forwarder.insert(Forwarder.end(), Observe.begin(), Observe.end());
      Forwarder.insert(Forwarder.end(), {0x48, 0x89, 0xD8}); // mov rax,rbx
    } else {
      Forwarder.insert(Forwarder.end(), {0x48, 0x01, 0xD8}); // add rax,rbx
    }
    if (GSForward) {
      Forwarder.insert(Forwarder.end(),
                       {0x48, 0x8B, 0x4C, 0x24, 0x28, // mov rcx,[rsp+28h]
                        0x48, 0x31, 0xE1,             // xor rcx,rsp
                        0xE8});
      const auto Check = rel32(Wrapper + Forwarder.size() + 4, CookieCheck);
      Forwarder.insert(Forwarder.end(), Check.begin(), Check.end());
      Forwarder.insert(Forwarder.end(), {0x48, 0x01, 0xD8});
      put(Code, CookieCheck,
          {0x48, 0x81, 0xF9, 0x34, 0x12, 0, 0, // cmp rcx,1234h
           0x0F, 0x94, 0xC0,                   // sete al
           0x0F, 0xB6, 0xC0, 0xC3});           // movzx eax,al; ret
    }
    Forwarder.insert(Forwarder.end(),
                     {0x48, 0x83, 0xC4,
                      uint8_t(Variant == 5 || GSForward ? 0x30 : 0x20), 0x5B,
                      0xC3}); // restore rsp; pop rbx; ret
    put(Code, Wrapper, Forwarder);
    if (ChainedForward) {
      std::vector<uint8_t> OuterBody = {0x53, 0x48, 0x83, 0xEC, 0x20, 0xE8};
      const auto Inner = rel32(Outer + OuterBody.size() + 4, Wrapper);
      OuterBody.insert(OuterBody.end(), Inner.begin(), Inner.end());
      OuterBody.insert(OuterBody.end(), {0x48, 0x89, 0xC3});
      const auto Observe = throughSlot(Outer + OuterBody.size(), Iat);
      OuterBody.insert(OuterBody.end(), Observe.begin(), Observe.end());
      OuterBody.insert(OuterBody.end(),
                       {0x48, 0x89, 0xD8, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
      put(Code, Outer, OuterBody);
    }
    auto Image = makeImage(Code,
                           {{Text, "reset_spill"},
                            {Wrapper, "forward_low_byte"},
                            {Consumer, "read_reset_home"}},
                           {"rand", "strlen"});
    if (ChainedForward)
      Image.addSymbol("forward_whole_register", Outer, 0, true);
    if (GSForward) {
      Image.addSymbol("check_frame_cookie", CookieCheck, 0, true);
      ExceptionFunction EH;
      EH.CodeRange = {Wrapper, Wrapper + Forwarder.size()};
      EH.Encoding = ExceptionEncoding::X64UnwindV1;
      EH.UnwindVersion = 1;
      EH.UnwindFlags = 3;
      EH.PrologueSize = 18;
      EH.Personality = ExceptionPersonality::GSHandlerCheck;
      EH.PersonalityVA = Iat + 0x20;
      EH.PersonalityName = "__GSHandlerCheck";
      EH.HandlerDataVA = Iat + 0x28;
      EH.LanguageTablesResolved = true;
      UnwindOperation Allocation, Save;
      Allocation.Kind = UnwindOperationKind::AllocateSmall;
      Allocation.CodeOffset = 5;
      Allocation.StackOffset = 48;
      Save.Kind = UnwindOperationKind::PushNonVolatile;
      Save.CodeOffset = 1;
      Save.Register = 3;
      EH.UnwindOperations = {Allocation, Save};
      EH.GSCookie.emplace();
      EH.GSCookie->ParseStatus = ExceptionParseStatus::Complete;
      EH.GSCookie->CookieOffset = 40;
      EH.GSCookie->Payload = {40, 0, 0, 0};
      Image.ExceptionMetadata.Functions.push_back(std::move(EH));
      Image.ExceptionMetadata.rebuildIndex();
    }
    Segment Storage;
    Storage.Name = ".data";
    Storage.VA = Global;
    Storage.Size = Storage.FileSz = 8;
    Storage.Data.resize(8);
    Storage.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Image.Segments.push_back(std::move(Storage));
    Symbol Object;
    Object.Addr = Global;
    Object.Name = "spill_global";
    Object.Size = 8;
    Image.Symbols.push_back(std::move(Object));
    std::string NativeOracle;
    llvm::raw_string_ostream Native(NativeOracle);
    Native << R"(
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
static uint64_t incoming_seed;
static __attribute__((ms_abi)) int machine_rand(void) {
  int value = rand();
  __asm__ volatile("movq %0, %%rcx" : : "r"(incoming_seed) : "rcx");
  return value;
}
static __attribute__((ms_abi)) size_t machine_strlen(const char *p) {
  return strlen(p);
}
static int check_native(uint64_t value, uint64_t seed) {
  static const uint8_t original[] = {
)";
    for (uint8_t Byte : Code)
      Native << unsigned(Byte) << ',';
    const size_t Bytes = Global - Text + sizeof(uint64_t);
    Native << "};\n  const size_t size = " << Bytes << R"(;
  uint8_t *mapping = mmap(0, size + 16, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  uintptr_t random = (uintptr_t)machine_rand;
  uintptr_t reader = (uintptr_t)machine_strlen;
)";
    Native << "  memcpy(code + " << Iat - Text << ", &random, 8);\n"
           << "  memcpy(code + " << Iat - Text + 8 << ", &reader, 8);\n"
           << "  memcpy(code + " << Global - Text << ", &value, 8);\n"
           << R"(
  incoming_seed = seed;
  calls = 0;
  __builtin___clear_cache((char *)code, (char *)code + size);
  uint64_t actual = ((uint64_t (__attribute__((ms_abi)) *)(void))code)();
  int bad = actual != value + )"
           << Flag << " || calls != " << ExpectedCalls << R"(;
  if (munmap(mapping, size + 16)) return 1;
  return bad;
}
#else
static int check_native(uint64_t value, uint64_t seed) { return 0; }
#endif
)";
    for (bool OmitCallee : {false, true})
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << OmitCallee << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee) {
            Options.OnlyFunctionEntries.insert(Consumer);
            if (ThroughWrapper)
              Options.OnlyFunctionEntries.insert(Wrapper);
            if (ChainedForward)
              Options.OnlyFunctionEntries.insert(Outer);
            if (GSForward)
              Options.OnlyFunctionEntries.insert(CookieCheck);
          }
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          if (OmitCallee || Source.find("__builtin_trap") != std::string::npos)
            continue;
          const std::string Providers = R"(
#include <string.h>
static unsigned calls;
int rand(void) { ++calls; return 17; }
)";
          const std::string Oracle = R"(
int main(void) {
  uint64_t seed = UINT64_C(0xfedcba9876543210);
  for (unsigned i = 0; i < 64; ++i) {
    uint64_t value = i ? seed : 37;
    if (check_native(value, seed)) return 1;
    memcpy(&spill_global, &value, sizeof(value));
    calls = 0;
    if ((uint64_t)reset_spill() != value + EXPECTED_LOW || calls != EXPECTED_CALLS) return 2;
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
  }
  return 0;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Providers + NativeOracle + "\n#define EXPECTED_LOW " +
                    std::to_string(Flag) + "\n#define EXPECTED_CALLS " +
                    std::to_string(ExpectedCalls) + "\n" + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
  }
}

TEST(CallExitRegisters, UnusedIncomingStackSlotsDoNotRequireValues) {
  for (unsigned Flow = 0; Flow != 9; ++Flow) {
    const unsigned Shape = Flow % 3;
    const bool Alias = Flow >= 3;
    const bool ImageRead = Flow >= 6;
    constexpr va_t Global = Iat + 0x100;
    SCOPED_TRACE(Flow);
    constexpr va_t Wrapper = Text + 0x80;
    std::vector<uint8_t> Code(0xC0, 0xCC);
    std::vector<uint8_t> Caller = {
        0x48, 0x83, 0xEC, 0x38,       // sub rsp,38h
        0x48, 0x89, 0x4C, 0x24, 0x28, // mov [rsp+28h],rcx
        0x48, 0x89, 0x54, 0x24, 0x30, // mov [rsp+30h],rdx
        0xE8};
    const auto ToWrapper = rel32(Text + Caller.size() + 4, Wrapper);
    Caller.insert(Caller.end(), ToWrapper.begin(), ToWrapper.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> Body = {0x53,                   // push rbx
                                 0x48, 0x83, 0xEC, 0x20, // sub rsp,20h
                                 0x48, 0x8B, 0x5C, 0x24,
                                 0x58}; // mov rbx,[rsp+58h] (argument 5)
    if (Alias) {
      Body = {0x53, 0x48, 0x83, 0xEC, 0x20, // push rbx; sub rsp,20h
              0x49, 0x89, 0xE3,             // mov r11,rsp
              0x49, 0x8B, 0x5B, 0x58};      // mov rbx,[r11+58h]
    }
    if (Alias && Shape == 1) {
      Body.insert(Body.end(), {0xF6, 0xC1, 0x01,         // test cl,1
                               0x74, 0x06,               // jz subtract
                               0x49, 0x03, 0x5B, 0x60,   // add rbx,[r11+60h]
                               0xEB, 0x04,               // jmp join
                               0x49, 0x2B, 0x5B, 0x60}); // sub rbx,[r11+60h]
    } else if (Alias && Shape == 2) {
      Body.insert(Body.end(), {0x41, 0xBA, 0x03, 0x00, 0x00, 0x00, // mov r10d,3
                               0x49, 0x03, 0x5B, 0x60, // add rbx,[r11+60h]
                               0x41, 0xFF, 0xCA,       // dec r10d
                               0x75, 0xF7});           // jnz add
    } else if (Alias) {
      Body.insert(Body.end(), {0x49, 0x03, 0x5B, 0x60});
    } else if (Shape == 1) {
      Body.insert(Body.end(),
                  {0xF6, 0xC1, 0x01,               // test cl,1
                   0x74, 0x07,                     // jz subtract
                   0x48, 0x03, 0x5C, 0x24, 0x60,   // add rbx,[rsp+60h]
                   0xEB, 0x05,                     // jmp join
                   0x48, 0x2B, 0x5C, 0x24, 0x60}); // sub rbx,[rsp+60h]
    } else if (Shape == 2) {
      Body.insert(Body.end(),
                  {0x41, 0xBA, 0x03, 0x00, 0x00, 0x00, // mov r10d,3
                   0x48, 0x03, 0x5C, 0x24, 0x60,       // add rbx,[rsp+60h]
                   0x41, 0xFF, 0xCA,                   // dec r10d
                   0x75, 0xF6});                       // jnz add
    } else {
      Body.insert(Body.end(), {0x48, 0x03, 0x5C, 0x24, 0x60});
    }
    if (ImageRead) {
      // A mutable image read must remain live even though it cannot observe
      // the missing incoming stack slot.
      const auto Displacement = rel32(Wrapper + Body.size() + 7, Global);
      Body.insert(Body.end(), {0x48, 0x33, 0x1D}); // xor rbx,[rip+disp32]
      Body.insert(Body.end(), Displacement.begin(), Displacement.end());
    }
    // Kill the complete physical alias before the opaque import. The lifted
    // 32-bit definition includes its explicit zero-extension to all 64 bits.
    if (Alias)
      Body.insert(Body.end(), {0x45, 0x31, 0xDB}); // xor r11d,r11d
    const auto Random = throughSlot(Wrapper + Body.size(), Iat);
    Body.insert(Body.end(), Random.begin(), Random.end());
    Body.insert(Body.end(), {0x48, 0x01, 0xD8, // add rax,rbx
                             0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
    put(Code, Wrapper, Body);
    auto Image = makeImage(
        Code, {{Text, "stack_hole"}, {Wrapper, "stack_wrapper"}}, {"rand"});
    if (ImageRead) {
      Segment Storage;
      Storage.Name = ".data";
      Storage.VA = Global;
      Storage.Size = Storage.FileSz = 8;
      Storage.Data.resize(8);
      Storage.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Image.Segments.push_back(std::move(Storage));
      Symbol Object;
      Object.Addr = Global;
      Object.Name = "stack_salt";
      Object.Size = 8;
      Image.Symbols.push_back(std::move(Object));
    }
    std::string NativeOracle;
    llvm::raw_string_ostream Native(NativeOracle);
    Native << R"(
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
static __attribute__((ms_abi)) int machine_rand(void) { return rand(); }
static int check_native(uint64_t a, uint64_t b) {
  static const uint8_t original[] = {
)";
    for (uint8_t Byte : Code)
      Native << unsigned(Byte) << ',';
    Native << "};\n  const size_t size = " << Global - Text + 8 << R"(;
  uint8_t *mapping = mmap(0, size + 16, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapping == MAP_FAILED) return 1;
  uint8_t *code = mapping + 16;
  memcpy(code, original, sizeof(original));
  uintptr_t random = (uintptr_t)machine_rand;
)";
    Native << "  memcpy(code + " << Iat - Text << ", &random, 8);\n";
    if (ImageRead)
      Native << "  uint64_t salt = a ^ (b << 7);\n  memcpy(code + "
             << Global - Text << ", &salt, 8);\n";
    Native << R"(
  calls = 0;
  __builtin___clear_cache((char *)code, (char *)code + size);
  uint64_t actual = ((uint64_t (__attribute__((ms_abi)) *)(uint64_t,uint64_t))code)(a,b);
  uint64_t combined = FLOW_KIND == 2 ? a + 3 * b : (FLOW_KIND == 0 || (a & 1) ? a + b : a - b);
#if HAS_IMAGE_READ
  combined ^= salt;
#endif
  int bad = actual != combined + 17 || calls != 1;
  if (munmap(mapping, size + 16)) return 1;
  return bad;
}
#else
static int check_native(uint64_t a, uint64_t b) { return 0; }
#endif
)";
    for (bool OmitCallee : {false, true})
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << OmitCallee << ':' << LLVM << ':' << NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          if (!OmitCallee)
            Options.OnlyFunctionEntries.insert(Wrapper);
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                         nullptr, &Image)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          if (OmitCallee || Source.find("__builtin_trap") != std::string::npos)
            continue;
          if (ImageRead && !LLVM)
            Source += "\n__typeof__(stack_salt) stack_salt;\n";
          const std::string Providers = R"(
#include <string.h>
static unsigned calls;
int rand(void) { ++calls; return 17; }
)";
          const std::string Oracle = R"(
int main(void) {
  uint64_t a = UINT64_C(0xfedcba9876543210);
  for (unsigned i = 0; i < 64; ++i) {
    uint64_t b = a ^ UINT64_C(0x123456789abcdef0);
    if (check_native(a, b)) return 1;
    calls = 0;
    uint64_t combined = FLOW_KIND == 2 ? a + 3 * b : (FLOW_KIND == 0 || (a & 1) ? a + b : a - b);
#if HAS_IMAGE_READ
    uint64_t salt = a ^ (b << 7);
    memcpy(&stack_salt, &salt, sizeof(salt));
    combined ^= salt;
#endif
    if ((uint64_t)stack_hole(a, b) != combined + 17 || calls != 1) return 2;
    a ^= a << 13; a ^= a >> 7; a ^= a << 17;
  }
  return 0;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Providers + "\n#define FLOW_KIND " +
                    std::to_string(Shape) + "\n#define HAS_IMAGE_READ " +
                    std::to_string(ImageRead) + "\n" + NativeOracle + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
  }
}

TEST(CallExitRegisters, EntrySpillProofKeepsObservedBytesAndEscapes) {
  for (unsigned Version : {0u, 3u})
    for (unsigned Mode = 0; Mode < 7; ++Mode) {
      SCOPED_TRACE(Mode);
      SCOPED_TRACE(Version);
      MedFunc Function;
      Function.Entry = Text;
      Function.FrameSize = 40;
      Function.CC = CallingConv::Win64;
      auto Register = [](int Id, uint64_t Offset) {
        MedVar V;
        V.Kind = MedVar::Reg;
        V.Id = Id;
        V.RegOff = Offset;
        V.Size = 8;
        V.TheArch = Arch::X64;
        return V;
      };
      const MedVar SP = Register(0, x86reg::RSP);
      MedVar Incoming = Register(1, x86reg::R9);
      Incoming.SSAVer = Version;
      MedVar Address = Register(2, x86reg::R10);
      Address.SSAVer = 1;
      MedVar Loaded = Register(3, x86reg::RAX);
      Loaded.SSAVer = 1;
      auto Operation = [](NdOp Opcode, MedVar Output,
                          std::initializer_list<MedVar> Inputs) {
        MedOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        return Op;
      };
      MedBlock Entry;
      Entry.Id = 0;
      Entry.StartAddr = Text;
      Entry.Ops = {
          Operation(NdOp::COPY, SP, {SP}),
          Operation(NdOp::COPY, Incoming, {Incoming}),
          Operation(NdOp::INT_ADD, Address, {SP, MedVar::makeConst(32, 8)}),
          Operation(NdOp::STORE, {}, {Address, Incoming})};
      const auto Write = Operation(
          NdOp::STORE, {}, {Address, MedVar::makeConst(19, Mode == 1 ? 4 : 8)});
      const auto Read = Operation(NdOp::LOAD, Loaded, {Address});
      const auto Return = Operation(NdOp::RETURN, {}, {Loaded});
      if (Mode == 2)
        Entry.Ops.push_back(Operation(
            NdOp::CALL, {}, {MedVar::makeConst(Text + 0x80, 8), Address}));
      if (Mode == 3)
        Entry.Ops.push_back(Read);
      if (Mode >= 5) {
        Entry.Succs = {1, 2};
        Entry.Ops.push_back(Operation(
            NdOp::COND_BR, {}, {MedVar::makeConst(Text + 0x20, 8), Incoming}));
        Function.Blocks.push_back(std::move(Entry));
        for (int Id : {1, 2}) {
          MedBlock Arm;
          Arm.Id = Id;
          Arm.StartAddr = Text + 0x20 * Id;
          Arm.Preds = {0};
          if (Mode == 5 || Id == 1)
            Arm.Ops.push_back(Write);
          Arm.Ops.push_back(Read);
          Arm.Ops.push_back(Return);
          Function.Blocks.push_back(std::move(Arm));
        }
      } else if (Mode == 4) {
        Entry.Ops.push_back(Operation(NdOp::RETURN, {}, {Address}));
        Function.Blocks.push_back(std::move(Entry));
      } else {
        Entry.Ops.push_back(Write);
        Entry.Ops.push_back(Read);
        Entry.Ops.push_back(Return);
        Function.Blocks.push_back(std::move(Entry));
      }
      markSourceStackAccesses(Function, Arch::X64, BinaryFormat::COFF);
      EXPECT_EQ(Function.Blocks.front().Ops[3].PrologueSave,
                Mode == 0 || Mode == 5);
    }
}

TEST(SourceStackSpills, TemporaryRestoreChainsExecuteBothSourceRoutes) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool RestoreRegister : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(RestoreRegister);
      const auto Register = [](uint64_t Offset, int Version) {
        MedVar Value;
        Value.Kind = MedVar::Reg;
        Value.TheArch = Arch::X64;
        Value.Id = Offset / 8 + 1;
        Value.RegOff = Offset;
        Value.SSAVer = Version;
        Value.Size = 8;
        return Value;
      };
      const auto Temp = [](int Id) {
        MedVar Value;
        Value.Kind = MedVar::Temp;
        Value.TheArch = Arch::X64;
        Value.Id = Id;
        Value.SSAVer = 1;
        Value.Size = 8;
        return Value;
      };
      const auto Op = [](NdOp Opcode, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
        MedOp Result;
        Result.Opcode = Opcode;
        Result.Output = Output;
        for (const auto &Input : Inputs)
          Result.addInput(Input);
        return Result;
      };
      const auto SP = [&](int Version) {
        return Register(x86reg::RSP, Version);
      };
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.Name = "restored_scratch";
      Function.CC = CallingConv::Win64;
      Function.FrameSize = 16;
      Function.ReturnType = NdType::makeInt(8, false);
      MedBlock Block;
      Block.Id = 0;
      Block.StartAddr = Function.Entry;
      Block.Ops = {
          Op(NdOp::COPY, SP(0), {SP(0)}),
          Op(NdOp::INT_SUB, SP(1), {SP(0), MedVar::makeConst(16, 8)}),
          Op(NdOp::STORE, {}, {SP(1), MedVar::makeUnspecified(8, Arch::X64)}),
          Op(NdOp::LOAD, Temp(100), {SP(1)}),
          Op(NdOp::COPY, Temp(101), {Temp(100)}),
          Op(NdOp::COPY, RestoreRegister ? Register(x86reg::R10, 1) : Temp(102),
             {Temp(101)}),
          Op(NdOp::STORE, {}, {SP(1), MedVar::makeConst(19, 8)}),
          Op(NdOp::LOAD, Temp(103), {SP(1)}),
          Op(NdOp::INT_ADD, SP(2), {SP(1), MedVar::makeConst(16, 8)}),
          Op(NdOp::RETURN, {}, {Temp(103)})};
      Function.Blocks.push_back(std::move(Block));
      markSourceStackAccesses(Function, Arch::X64, Format);
      ASSERT_TRUE(Function.Blocks.front().Ops[2].PrologueSave);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        BinaryImage Image;
        Image.Arch = Arch::X64;
        Image.Format = Format;
        Image.Bits = Bitness::Bits64;
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Format;
        Options.Image = &Image;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        if (LLVM) {
          llvm::LLVMContext Context;
          MedLLVMEmitter Emitter;
          Emitter.setPreserveUnknownSourceValues(true);
          auto Module = Emitter.emit({Function}, Context, "scratch_copies",
                                     Arch::X64, {}, &Image, Format);
          ASSERT_TRUE(Module);
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          Pipeline::optimizeOrPromoteModule(*Module);
          ASSERT_TRUE(LLVMCEmitter().emit(*Module, Output, Options));
        } else {
          MedToHighConverter Converter;
          Converter.setBinaryImage(&Image);
          const auto High = Converter.convert(Function, Arch::X64);
          ASSERT_TRUE(HighCEmitter().emit({High}, Output, Options));
        }
        EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
        const std::string Oracle =
            "int main(void) { return restored_scratch() != 19; }";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source + Oracle,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
    }
}

class OverwrittenCallClobberSpills : public testing::TestWithParam<unsigned> {};

INSTANTIATE_TEST_SUITE_P(SourceStackSpills, OverwrittenCallClobberSpills,
                         testing::Values(0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u,
                                         9u));

TEST_P(OverwrittenCallClobberSpills, AreNotValueReads) {
  const unsigned Variant = GetParam();
  const bool LocalCallee = Variant == 5 || Variant == 6;
#if !defined(__x86_64__) && !defined(_M_X64)
  if (Variant == 1 || Variant == 2 || Variant == 3)
    GTEST_SKIP() << "Native x64 flags-transfer execution requires an x64 host";
#endif
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    // An opaque call leaves R11 unavailable to an ordinary source function.
    // Its scratch spill is fully overwritten before the body reads the slot.
    const auto Call = throughSlot(Text + 4, slot(0));
    std::vector<uint8_t> Code = {0x48, 0x83, 0xEC, 0x28};
    Code.insert(Code.end(), Call.begin(), Call.end());
    constexpr va_t Callee = Text + 0x80;
    va_t ObservedReturnPC = 0;
    if ((Variant >= 3 && Variant <= 4) || Variant >= 7) {
      // PUSHF explicitly overwrites the released push slot after ADD.
      // Passing another frame member to strlen keeps the frame observable.
      Code.insert(Code.end(), {0x66, 0xc7, 0x44, 0x24, 0x10, 97, 0});
      if (Variant == 7 || Variant == 8)
        Code.insert(Code.end(), {0x6a, 19}); // push 19
      else
        Code.insert(Code.end(), {0x41, 0x53}); // push r11
      if (Variant == 3)
        // ADD's parity calculation is a nontrapping POPCOUNT. PUSHF's
        // explicit write then replaces the saved bytes before the CALL.
        Code.insert(Code.end(), {0x48, 0x83, 0xc4, 8, 0x9c, 0x9d});
      else
        Code.insert(Code.end(), {0x48, 0x8d, 0x64, 0x24, 8});
      Code.insert(Code.end(), {0x48, 0x8d,
                               static_cast<uint8_t>(
                                   Format == BinaryFormat::COFF ? 0x4c : 0x7c),
                               0x24, 0x10});
      const auto Read = throughSlot(Text + Code.size(), slot(1));
      Code.insert(Code.end(), Read.begin(), Read.end());
      ObservedReturnPC = Text + Code.size();
      if (Variant == 8)
        // A complete explicit write after CALL supplies real source bytes.
        Code.insert(Code.end(), {0x48, 0xc7, 0x44, 0x24, 0xf8, 19, 0, 0, 0});
      if (Variant == 4 || Variant == 7 || Variant == 8)
        // The old slot can hold an unavailable register OR a known constant.
        // Neither represents the CALL's new return address. Source preparation
        // must materialize that exact word; variant 8 overwrites it again.
        Code.insert(Code.end(), {0x48, 0x8b, 0x44, 0x24, 0xf8});
      Code.insert(Code.end(), {0x48, 0x83, 0xc4, 0x28, 0xc3});
    } else {
      const uint8_t Operand = LocalCallee ? 0x44 : 0x5c;
      const std::vector<uint8_t> Save = {0x4C, 0x89, Operand, 0x24, 0x20};
      Code.insert(Code.end(), Save.begin(), Save.end());
      if (Variant == 1 || Variant == 2)
        // The spill test needs source-visible flags. An opaque call's status
        // flags are unavailable; CMP supplies them without touching R11 or
        // the scratch slot whose overwrite this fixture exercises.
        Code.insert(Code.end(), {0x39, 0xC0, 0x9C, 0x9D});
      if (Variant == 2 || LocalCallee)
        Code.insert(Code.end(), {0x4C, 0x8B, Operand, 0x24, 0x20}); // restore
      const std::vector<uint8_t> Body = {
          0x48, 0xC7, 0x44, 0x24, 0x20, 19, 0, 0, 0, // mov qword [...],19
      };
      Code.insert(Code.end(), Body.begin(), Body.end());
      if (LocalCallee) {
        Code.push_back(0xe8);
        const auto Displacement = rel32(Text + Code.size() + 4, Callee);
        Code.insert(Code.end(), Displacement.begin(), Displacement.end());
      }
      Code.insert(Code.end(),
                  {0x48, 0x8B, 0x44, 0x24, 0x20, // mov rax,[rsp+20h]
                   0x48, 0x83, 0xC4, 0x28, 0xC3});
    }
    auto Image =
        makeImage(Code, {{Text, "reused_scratch"}}, {"rand", "strlen"});
    if (LocalCallee) {
      Code.resize(0x90, 0xcc);
      // A complete body preserves R8 without reading it. The negative body
      // instead observes its old value through a memory store.
      put(Code, Callee,
          Variant == 5 ? std::vector<uint8_t>{0xb8, 41, 0, 0, 0, 0xc3}
                       : std::vector<uint8_t>{0x4d, 0x89, 0x00, 0xc3});
      Image =
          makeImage(Code, {{Text, "reused_scratch"}, {Callee, "scratch_user"}},
                    {"rand", "strlen"});
    }
    Image.Format = Format;
    ASSERT_TRUE(Image.recordImportStorageSlot(
        Iat, "rand", 0, ImportStorageEvidence::LoaderBind));
    ASSERT_TRUE(Image.recordImportStorageSlot(
        slot(1), "strlen", 0, ImportStorageEvidence::LoaderBind));
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(testing::Message() << unsigned(Format) << ':' << Variant
                                        << ':' << LLVM << ':' << NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        if (LocalCallee)
          Options.OnlyFunctionEntries.insert(Callee);
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          ASSERT_TRUE(
              LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
        } else
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
        if (Variant == 6) {
          EXPECT_NE(Source.find("__builtin_trap"), std::string::npos) << Source;
          continue;
        }
        EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
        if (Variant == 1 || Variant == 2 || Variant == 3) {
          EXPECT_NE(Source.find("__readeflags"), std::string::npos) << Source;
          EXPECT_NE(Source.find("__writeeflags"), std::string::npos) << Source;
        }
        if (Source.find("__builtin_trap") != std::string::npos)
          continue;
        // Execute the same recovered IR with the host intrinsic header.
        // COFF emission above keeps the Windows spelling; selecting ELF
        // here supplies x86intrin.h for the native Linux compiler.
        std::string Native;
        llvm::raw_string_ostream NativeOutput(Native);
        COptions.Format = BinaryFormat::ELF;
        if (LLVM)
          ASSERT_TRUE(
              LLVMCEmitter().emit(*Result.LlvmModule, NativeOutput, COptions));
        else
          ASSERT_TRUE(
              HighCEmitter().emit(Result.HighFuncs, NativeOutput, COptions));
        const std::string Provider = R"(
#include <stdlib.h>
#include <string.h>
static unsigned calls;
static int spill_provider(void) { ++calls; return 13; }
static size_t spill_strlen_provider(const char *p) {
  ++calls;
  return p[0] == 97 && p[1] == 0 ? 1 : 99;
}
#define rand spill_provider
#define strlen spill_strlen_provider
)";
        std::string Oracle =
            Variant == 3 || Variant == 9
                ? "int main(void) { return reused_scratch() != 1 || "
                  "calls != 2; }"
            : Variant == 8 ? "int main(void) { return reused_scratch() != 19 "
                             "|| calls != 2; }"
                           : "int main(void) { return reused_scratch() != 19 "
                             "|| calls != 1; }";
        if (Variant == 4 || Variant == 7)
          Oracle = nativeReturnPCOracle(Code, ObservedReturnPC,
                                        Format == BinaryFormat::COFF, true) +
                   "int main(void) { if (check_native_return_pc()) return 2; "
                   "return (uint64_t)reused_scratch() != UINT64_C(" +
                   std::to_string(ObservedReturnPC) + ") || calls != 2; }";
        if (Variant == 9)
          // The original CALL replaces the unavailable scratch word even
          // though the body never loads its new return-PC value.
          Oracle = nativeReturnPCOracle(Code, ObservedReturnPC,
                                        Format == BinaryFormat::COFF, true, 1) +
                   "int main(void) { return check_native_return_pc() || "
                   "reused_scratch() != 1 || calls != 2; }";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Provider + Native + Oracle,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
  }
}

TEST(CallExitRegisters, ConstantScratchValueReachesTheCallersStore) {
  constexpr va_t Producer = Text + 0x80;
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    const bool Windows = Format == BinaryFormat::COFF;
    const uint8_t Frame = Windows ? 32 : 0;
    for (unsigned Shape = 0; Shape != 5; ++Shape) {
      SCOPED_TRACE(Shape);
      std::vector<uint8_t> Code(0xA0, 0xCC);
      // Keep the output pointer in RBX while the leaf writes a non-return
      // volatile register. The caller observes its actual machine value.
      std::vector<uint8_t> Caller = {
          0x53, 0x48, 0x89, static_cast<uint8_t>(Windows ? 0xCB : 0xFB),
          0x48, 0x83, 0xEC, Frame,
          0xE8};
      const auto Displacement = rel32(Text + Caller.size() + 4, Producer);
      Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
      const std::vector<uint8_t> Suffix = {
          0x48,  0x89, static_cast<uint8_t>(Windows ? 0x0B : 0x3B),
          0x48,  0x83, 0xC4,
          Frame, 0x5B, 0xC3};
      Caller.insert(Caller.end(), Suffix.begin(), Suffix.end());
      put(Code, Text, Caller);
      std::vector<uint8_t> Body = {static_cast<uint8_t>(Windows ? 0xB9 : 0xBF),
                                   27, 0, 0, 0};
      if (Shape == 1)
        // The constant precedes a direct jump, outside the return block.
        Body.insert(Body.end(), {0xEB, 1, 0xCC});
      if (Shape >= 2) {
        // The second argument selects different ordinary results. Shape 2
        // has separate returns; the other shapes rejoin before RET.
        Body.insert(Body.end(),
                    {0x85, static_cast<uint8_t>(Windows ? 0xD2 : 0xF6), 0x74,
                     static_cast<uint8_t>(Shape == 2 ? 6 : 7), 0xB8, 2, 0, 0,
                     0});
        if (Shape == 2)
          Body.push_back(0xC3);
        else {
          Body.insert(Body.end(),
                      {0xEB, static_cast<uint8_t>(Shape == 4 ? 10 : 5)});
          if (Shape == 4)
            // This predecessor supplies a separate, equal definition.
            Body.insert(
                Body.end(),
                {static_cast<uint8_t>(Windows ? 0xB9 : 0xBF), 27, 0, 0, 0});
        }
      }
      Body.insert(Body.end(), {0xB8, 1, 0, 0, 0, 0xC3});
      put(Code, Producer, Body);
      auto Image = makeImage(
          Code, {{Text, "observe_exit"}, {Producer, "produce_exit"}}, {});
      Image.Format = Format;
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text, Producer};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          std::string Oracle;
          llvm::raw_string_ostream Check(Oracle);
          Check << "\n#include <string.h>\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "#include <sys/mman.h>\n#endif\nint main(void) {\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "  const uint8_t original[] = {";
          for (uint8_t Byte : Code)
            Check << unsigned(Byte) << ',';
          Check << "};\n  void *native = mmap(0, sizeof(original), "
                   "PROT_READ | PROT_WRITE | PROT_EXEC, "
                   "MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);\n"
                   "  if (native == MAP_FAILED) return 10;\n"
                   "  memcpy(native, original, sizeof(original));\n"
                   "  typedef uint64_t ("
                << (Windows ? "__attribute__((ms_abi)) " : "")
                << "*fn)(uint64_t *, uint32_t);\n#endif\n"
                   "  for (uint32_t choice = 0; choice != 2; ++choice) {\n"
                   "    uint64_t machine = 27, source = 999;\n"
                   "    uint64_t expected = "
                << (Shape >= 2 ? "choice ? 2 : 1" : "1")
                << ";\n#if defined(__linux__) && defined(__x86_64__)\n"
                   "    machine = 999;\n"
                   "    uint64_t original = ((fn)native)(&machine, choice);\n"
                   "    if (original != expected) return 12;\n#endif\n"
                   "    uint64_t actual = observe_exit(&source"
                << (Shape >= 2 ? ", choice" : "")
                << ");\n"
                   "    if (machine != 27 || source != machine || "
                   "actual != expected) return 11;\n"
                   "  }\n#if defined(__linux__) && defined(__x86_64__)\n"
                   "  return munmap(native, sizeof(original)) != 0;\n"
                   "#else\n  return 0;\n#endif\n}\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define _GNU_SOURCE\n" + Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
  }
}

TEST(CallExitRegisters, UnknownSourceObservationsDoNotBecomeEqual) {
  for (bool Optimize : {false, true}) {
    SCOPED_TRACE(Optimize);
    llvm::LLVMContext Context;
    llvm::Module Module("unknown-observations", Context);
    Module.setDataLayout("e-p:64:64");
    auto *Word = llvm::Type::getInt64Ty(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, false),
        llvm::GlobalValue::ExternalLinkage, "unknown_pair", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Left = llvm_source_unknown::create(Builder, Word);
    auto *Right = llvm_source_unknown::create(Builder, Word);
    Builder.CreateRet(Builder.CreateSub(Left, Right));
    // An unobserved clobber imposes no source execution failure.
    auto *Unused = llvm::Function::Create(Function->getFunctionType(),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "unobserved", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Unused));
    llvm_source_unknown::create(Builder, Word);
    Builder.CreateRet(llvm::ConstantInt::get(Word, 7));
    auto *Guarded = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word}, false),
        llvm::GlobalValue::ExternalLinkage, "guarded_unknown", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Guarded));
    auto *ConditionalValue = llvm_source_unknown::create(Builder, Word);
    auto *Condition = Builder.CreateICmpNE(Guarded->getArg(0),
                                           llvm::ConstantInt::get(Word, 0));
    Builder.CreateRet(Builder.CreateSelect(Condition, ConditionalValue,
                                           llvm::ConstantInt::get(Word, 17)));
    if (Optimize)
      Pipeline::optimizeModule(Module);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    unsigned Observed = 0;
    for (const auto &Block : *Module.getFunction("unknown_pair"))
      for (const auto &Instruction : Block)
        Observed += llvm_source_unknown::isValue(&Instruction) &&
                    !Instruction.use_empty();
    ASSERT_EQ(Observed, 2u);
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
    EXPECT_EQ(Source.find("__neverd_source_unknown_i"), std::string::npos)
        << Source;
    const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
    const std::string Oracle = R"(
int main(void) {
  if (unobserved() != 7 || unavailable_count != 0) return 1;
  if (guarded_unknown(0) != 17 || unavailable_count != 0) return 2;
  if (guarded_unknown(1) != 0 || unavailable_count != 1) return 3;
  unknown_pair();
  return unavailable_count != 3;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Guard + Source + Oracle,
                                                {Level});
  }
}

TEST(CallExitRegisters, SourceUnknownMarkersDoNotClaimNamedFunctions) {
  llvm::LLVMContext Context;
  llvm::Module Module("unknown-name-collision", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Type = llvm::FunctionType::get(Word, false);
  auto *Named = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                       "__neverd_source_unknown_i64", Module);
  llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Context, "entry", Named));
  Builder.CreateRet(llvm::ConstantInt::get(Word, 17));
  auto *Caller = llvm::Function::Create(
      Type, llvm::GlobalValue::ExternalLinkage, "legitimate_name", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
  auto *Marker = llvm_source_unknown::create(Builder, Word);
  auto *Ordinary = Builder.CreateCall(Named);
  Builder.CreateRet(Ordinary);
  ASSERT_TRUE(llvm_source_unknown::isValue(Marker));
  ASSERT_FALSE(llvm_source_unknown::isValue(Ordinary));
  ASSERT_FALSE(llvm_source_unknown::isFunction(*Named));
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(
      Source + "\nint main(void) { return legitimate_name() != 17; }\n");
}

TEST(CallExitRegisters, UnknownPhiInputsFailOnlyWhenSelected) {
  for (bool Optimize : {false, true})
    for (bool LLVM : {false, true}) {
      if (!LLVM && Optimize)
        continue;
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(Optimize);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      if (LLVM) {
        llvm::LLVMContext Context;
        llvm::Module Module("deferred-phi", Context);
        Module.setDataLayout("e-p:64:64");
        auto *Word = llvm::Type::getInt32Ty(Context);
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Word, {Word}, false),
            llvm::GlobalValue::ExternalLinkage, "deferred_scan", Module);
        auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
        auto *Loop = llvm::BasicBlock::Create(Context, "loop", Function);
        auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
        llvm::IRBuilder<> Builder(Entry);
        auto *Unknown = llvm_source_unknown::create(Builder, Word);
        Builder.CreateBr(Loop);
        Builder.SetInsertPoint(Loop);
        auto *Counter = Builder.CreatePHI(Word, 2, "counter");
        auto *Old = Builder.CreatePHI(Word, 2, "old");
        Counter->addIncoming(Function->getArg(0), Entry);
        Old->addIncoming(Unknown, Entry);
        auto *Zero = Builder.CreateICmpEQ(Counter, Builder.getInt32(0));
        auto *Value = Builder.CreateSelect(Zero, Old, Counter, "index");
        auto *Next = Builder.CreateSub(Counter, Builder.getInt32(1));
        Counter->addIncoming(Next, Loop);
        Old->addIncoming(Value, Loop);
        Builder.CreateCondBr(Zero, Exit, Loop);
        Builder.SetInsertPoint(Exit);
        Builder.CreateRet(Value);
        if (Optimize)
          Pipeline::optimizeModule(Module);
        ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
      } else {
        HighFunc Function;
        Function.Name = "deferred_scan";
        Function.ReturnType = NdType::makeInt(4, false);
        Function.Params.push_back({"arg0", NdType::makeInt(4, false)});
        auto Variable = [](int Id) {
          MedVar Value;
          Value.Kind = MedVar::Temp;
          Value.Id = Id;
          Value.Size = 4;
          Value.TheArch = Arch::X64;
          return Value;
        };
        auto Assign = [](MedVar Dst, ExprPtr Value, bool Phi = false) {
          HighStmt Statement;
          Statement.Kind = StmtKind::Assign;
          Statement.Dst = HighExpr::makeVar(Dst);
          Statement.Val = std::move(Value);
          Statement.IsPhiCopy = Phi;
          return Statement;
        };
        MedVar Parameter = Variable(0);
        Parameter.Kind = MedVar::Param;
        const MedVar Counter = Variable(1), Old = Variable(2),
                     Value = Variable(3);
        auto Zero =
            HighExpr::makeBinop(NdOp::INT_EQUAL, HighExpr::makeVar(Counter),
                                HighExpr::makeConst(0, 4));
        Function.Body = {Assign(Counter, HighExpr::makeVar(Parameter), true),
                         Assign(Old, HighExpr::makeUndef(4), true)};
        HighStmt Loop;
        Loop.Kind = StmtKind::While;
        Loop.Cond = HighExpr::makeConst(1, 1);
        auto Select = std::make_shared<HighExpr>();
        Select->Kind = ExprKind::BinOp;
        Select->Op = NdOp::SELECT;
        Select->Type = NdType::makeInt(4, false);
        Select->Operands = {Zero, HighExpr::makeVar(Old),
                            HighExpr::makeVar(Counter)};
        Loop.Body.push_back(Assign(Value, Select));
        HighStmt Exit;
        Exit.Kind = StmtKind::IfElse;
        Exit.Cond = Zero;
        HighStmt Return;
        Return.Kind = StmtKind::Return;
        Return.RetVal = HighExpr::makeVar(Value);
        Exit.Body = {Return};
        Loop.Body.push_back(Exit);
        Loop.Body.push_back(Assign(
            Counter,
            HighExpr::makeBinop(NdOp::INT_SUB, HighExpr::makeVar(Counter),
                                HighExpr::makeConst(1, 4)),
            true));
        Loop.Body.push_back(Assign(Old, HighExpr::makeVar(Value), true));
        Function.Body.push_back(Loop);
        ASSERT_TRUE(HighCEmitter().emit({Function}, Output));
      }
      const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
      const std::string Oracle = R"(
int main(void) {
  if (deferred_scan(4) != 1 || unavailable_count != 0) return 1;
  if (deferred_scan(1) != 1 || unavailable_count != 0) return 2;
  if (deferred_scan(0) != 0 || unavailable_count != 1) return 3;
  return 0;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Guard + Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(CallExitRegisters, DeferredVoidCallsCannotProduceKnownValues) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    if (LLVM) {
      llvm::LLVMContext Context;
      llvm::Module Module("deferred-void-call", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(Context);
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(B.getInt32Ty(), {B.getInt32Ty()}, false),
          llvm::GlobalValue::ExternalLinkage, "deferred_void", Module);
      auto *Produce = llvm::Function::Create(
          llvm::FunctionType::get(B.getInt32Ty(), false),
          llvm::GlobalValue::ExternalLinkage, "produce_value", Module);
      auto *Effect = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), false),
          llvm::GlobalValue::ExternalLinkage, "reset_value", Module);
      auto *Entry = llvm::BasicBlock::Create(Context, "entry", F);
      auto *Reset = llvm::BasicBlock::Create(Context, "reset", F);
      auto *Define = llvm::BasicBlock::Create(Context, "define", F);
      auto *Join = llvm::BasicBlock::Create(Context, "join", F);
      B.SetInsertPoint(Entry);
      auto *Known = B.CreateCall(Produce);
      B.CreateCondBr(B.CreateICmpEQ(F->getArg(0), B.getInt32(0)), Join, Reset);
      B.SetInsertPoint(Reset);
      B.CreateCall(Effect);
      auto *Unknown = llvm_source_unknown::create(B, B.getInt32Ty());
      B.CreateCondBr(B.CreateICmpEQ(F->getArg(0), B.getInt32(2)), Define, Join);
      B.SetInsertPoint(Define);
      B.CreateBr(Join);
      B.SetInsertPoint(Join);
      auto *Value = B.CreatePHI(B.getInt32Ty(), 3, "value");
      Value->addIncoming(Known, Entry);
      Value->addIncoming(Unknown, Reset);
      Value->addIncoming(B.getInt32(41), Define);
      B.CreateRet(Value);
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
    } else {
      class VoidPrototype : public NullDebugContext {
      public:
        std::optional<FunctionSym>
        resolveFunction(va_t Address) const override {
          return resolvePrototype(Address == 0x1100   ? "produce_value"
                                  : Address == 0x1200 ? "reset_value"
                                                      : "");
        }
        std::optional<FunctionSym>
        resolvePrototype(llvm::StringRef Name) const override {
          if (Name != "reset_value" && Name != "produce_value")
            return std::nullopt;
          FunctionSym Symbol;
          Symbol.Name = Name.str();
          Symbol.PlatformConvention = true;
          Symbol.ReturnType = Name == "reset_value" ? NdType::makeVoid()
                                                    : NdType::makeInt(4, false);
          return Symbol;
        }
        bool hasInfo() const override { return true; }
      } Debug;
      HighFunc F;
      F.Name = "deferred_void";
      F.ReturnType = NdType::makeInt(4, false);
      F.Params = {{"arg0", F.ReturnType}};
      MedVar Value;
      Value.Kind = MedVar::Temp;
      Value.Id = 1;
      Value.Size = 4;
      Value.TheArch = Arch::X64;
      MedVar Mode = Value;
      Mode.Kind = MedVar::Param;
      Mode.Id = 0;
      auto Assign = [&](ExprPtr Expression, bool Phi = false) {
        HighStmt S;
        S.Kind = StmtKind::Assign;
        S.Dst = HighExpr::makeVar(Value, F.ReturnType);
        S.Val = std::move(Expression);
        S.IsPhiCopy = Phi;
        return S;
      };
      auto Call = [&](const char *Name) {
        auto E = HighExpr::makeCall(
            Name, llvm::StringRef(Name) == "produce_value" ? 0x1100 : 0x1200,
            {});
        E->Type = F.ReturnType;
        return E;
      };
      F.Body = {Assign(HighExpr::makeUndef(4), true),
                Assign(Call("produce_value"))};
      HighStmt Reset;
      Reset.Kind = StmtKind::If;
      Reset.Cond = HighExpr::makeVar(Mode, F.ReturnType);
      Reset.Body = {Assign(Call("reset_value"))};
      HighStmt Define;
      Define.Kind = StmtKind::If;
      Define.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL,
                                        HighExpr::makeVar(Mode, F.ReturnType),
                                        HighExpr::makeConst(2, 4));
      Define.Body = {Assign(HighExpr::makeConst(41, 4))};
      Reset.Body.push_back(Define);
      F.Body.push_back(Reset);
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeVar(Value, F.ReturnType);
      F.Body.push_back(Return);
      ASSERT_TRUE(HighCEmitter().emit({F}, Output, {}, &Debug));
    }
    const std::string Guard = R"(
static unsigned unavailable_count, produce_count, effect_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
    const std::string Oracle = R"(
uint32_t produce_value(void) { ++produce_count; return 37; }
void reset_value(void) { ++effect_count; }
int main(void) {
  if (deferred_void(0) != 37 || produce_count != 1 || effect_count || unavailable_count) return 1;
  if (deferred_void(2) != 41 || produce_count != 2 || effect_count != 1 || unavailable_count) return 2;
  if (deferred_void(1) != 0 || produce_count != 3 || effect_count != 2 || unavailable_count != 1) return 3;
  return 0;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Guard + Source + Oracle,
          {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(CallExitRegisters, UnknownOnlyJoinCopiesAreNotReads) {
  HighFunc Function;
  Function.Name = "unknown_join";
  Function.ReturnType = NdType::makeInt(4, false);
  Function.Params.push_back({"arg0", NdType::makeInt(4, false)});
  auto Variable = [](int Id) {
    MedVar Value;
    Value.Kind = MedVar::Temp;
    Value.Id = Id;
    Value.Size = 4;
    Value.TheArch = Arch::X64;
    return Value;
  };
  MedVar Parameter = Variable(0);
  Parameter.Kind = MedVar::Param;
  const MedVar Unknown = Variable(1), Join = Variable(2), Other = Variable(3);
  auto Assign = [](MedVar Destination, ExprPtr Value) {
    HighStmt Statement;
    Statement.Kind = StmtKind::Assign;
    Statement.Dst = HighExpr::makeVar(Destination);
    Statement.Val = std::move(Value);
    Statement.IsPhiCopy = true;
    return Statement;
  };
  Function.Body.push_back(Assign(Unknown, HighExpr::makeUndef(4)));
  Function.Body.push_back(Assign(Other, HighExpr::makeUndef(4)));
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Cond = HighExpr::makeVar(Parameter);
  HighStmt Effect;
  Effect.Kind = StmtKind::Call;
  Effect.CallExpr = HighExpr::makeCall("rand", 0x2000, {});
  Branch.Body = {Effect, Assign(Join, HighExpr::makeVar(Unknown))};
  Branch.ElseBody = {Assign(Join, HighExpr::makeVar(Other))};
  Function.Body.push_back(Branch);
  auto Selected = std::make_shared<HighExpr>();
  Selected->Kind = ExprKind::BinOp;
  Selected->Op = NdOp::SELECT;
  Selected->Type = Function.ReturnType;
  Selected->Operands = {HighExpr::makeBinop(NdOp::INT_EQUAL,
                                            HighExpr::makeVar(Parameter),
                                            HighExpr::makeConst(2, 4)),
                        HighExpr::makeVar(Join), HighExpr::makeConst(17, 4)};
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = Selected;
  Function.Body.push_back(Return);
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  ASSERT_TRUE(HighCEmitter().emit({Function}, Output));
  const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
  const std::string Oracle = R"(
int main(void) {
  if (unknown_join(0) != 17 || unavailable_count != 0) return 1;
  if (unknown_join(1) != 17 || unavailable_count != 0) return 2;
  if (unknown_join(2) != 0 || unavailable_count != 1) return 3;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Guard + Source + Oracle,
        {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(CallExitRegisters, AbsorbingBitMasksDoNotReadUnknownOperands) {
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (bool IsAnd : {false, true})
      for (bool Swap : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(Bytes);
          SCOPED_TRACE(IsAnd);
          SCOPED_TRACE(Swap);
          SCOPED_TRACE(LLVM);
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          if (LLVM) {
            llvm::LLVMContext Context;
            llvm::Module Module("unknown-bit-mask", Context);
            Module.setDataLayout("e-p:64:64");
            auto *Word = llvm::IntegerType::get(Context, Bytes * 8);
            auto *Function = llvm::Function::Create(
                llvm::FunctionType::get(Word, {Word}, false),
                llvm::GlobalValue::ExternalLinkage, "masked_unknown", Module);
            llvm::IRBuilder<> Builder(
                llvm::BasicBlock::Create(Context, "entry", Function));
            llvm::Value *Left = llvm_source_unknown::create(Builder, Word);
            llvm::Value *Right = Function->getArg(0);
            if (Swap)
              std::swap(Left, Right);
            Builder.CreateRet(IsAnd ? Builder.CreateAnd(Left, Right)
                                    : Builder.CreateOr(Left, Right));
            ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
            ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
          } else {
            HighFunc Function;
            Function.Name = "masked_unknown";
            Function.ReturnType = NdType::makeInt(Bytes, false);
            Function.Params.push_back({"arg0", Function.ReturnType});
            MedVar Parameter;
            Parameter.Kind = MedVar::Param;
            Parameter.Id = 0;
            Parameter.Size = Bytes;
            Parameter.TheArch = Arch::X64;
            auto Left = HighExpr::makeUndef(Bytes);
            auto Right = HighExpr::makeVar(Parameter, Function.ReturnType);
            if (Swap)
              std::swap(Left, Right);
            HighStmt Return;
            Return.Kind = StmtKind::Return;
            Return.RetVal = HighExpr::makeBinop(
                IsAnd ? NdOp::INT_AND : NdOp::INT_OR, Left, Right);
            Return.RetVal->Type = Function.ReturnType;
            Function.Body.push_back(Return);
            ASSERT_TRUE(HighCEmitter().emit({Function}, Output));
          }
          const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
          const std::string Mask =
              IsAnd ? "0" : "UINT" + std::to_string(Bytes * 8) + "_MAX";
          const std::string Oracle = "\nint main(void) {\n"
                                     "  if (masked_unknown(" +
                                     Mask + ") != " + Mask +
                                     " || unavailable_count != 0) return 1;\n"
                                     "  masked_unknown(" +
                                     (IsAnd ? "1" : "0") +
                                     ");\n"
                                     "  return unavailable_count != 1;\n}\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Guard + Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
}

TEST(CallExitRegisters, AbsorbingImmediateMasksDoNotReadEntryRegisters) {
  for (bool IsAnd : {false, true}) {
    const auto Image = makeImage(
        {0x49, 0x83, static_cast<uint8_t>(IsAnd ? 0xE2 : 0xCA),
         static_cast<uint8_t>(IsAnd ? 0 : 0xFF), // and/or r10, immediate
         0x4C, 0x89, 0xD0, 0xC3},                // mov rax,r10; ret
        {{Text, "masked_entry"}}, {});
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(IsAnd);
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output));
        } else
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output));
        EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
        const std::string Oracle =
            "\nint main(void) { return (uint64_t)masked_entry() != " +
            std::string(IsAnd ? "0" : "UINT64_MAX") + "; }\n";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source + Oracle,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
  }
}

TEST(CallExitRegisters, PartialRegisterReadsObserveOnlySelectedBits) {
  for (bool LLVM : {false, true})
    for (unsigned Bytes : {1u, 2u, 4u})
      for (unsigned Offset : {0u, 1u, 3u})
        for (bool ObserveUpper : {false, true}) {
          const uint64_t Mask = (uint64_t{1} << (Bytes * 8)) - 1;
          const unsigned ReadOffset = ObserveUpper ? 7 : Offset;
          SCOPED_TRACE(Bytes);
          SCOPED_TRACE(Offset);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(ObserveUpper);
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          if (LLVM) {
            llvm::LLVMContext Context;
            llvm::Module Module("partial-register-read", Context);
            Module.setDataLayout("e-p:64:64");
            auto *Byte = llvm::Type::getIntNTy(Context, Bytes * 8);
            auto *Word = llvm::Type::getInt64Ty(Context);
            auto *Function = llvm::Function::Create(
                llvm::FunctionType::get(Byte, {Byte}, false),
                llvm::GlobalValue::ExternalLinkage, "read_partial", Module);
            llvm::IRBuilder<> Builder(
                llvm::BasicBlock::Create(Context, "entry", Function));
            auto *Unknown = llvm_source_unknown::create(Builder, Word);
            auto *Upper = Builder.CreateAnd(
                Unknown, Builder.getInt64(~(Mask << (Offset * 8))));
            auto *Packed = Builder.CreateOr(
                Upper,
                Builder.CreateShl(Builder.CreateZExt(Function->getArg(0), Word),
                                  Offset * 8));
            if (ReadOffset)
              Packed = Builder.CreateLShr(Packed, ReadOffset * 8);
            Builder.CreateRet(Builder.CreateTrunc(Packed, Byte));
            ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
            ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
          } else {
            HighFunc Function;
            Function.Name = "read_partial";
            Function.ReturnType = NdType::makeInt(Bytes, false);
            Function.Params.push_back({"arg0", Function.ReturnType});
            MedVar Parameter;
            Parameter.Kind = MedVar::Param;
            Parameter.Id = 0;
            Parameter.Size = Bytes;
            Parameter.TheArch = Arch::X64;
            auto Lower = HighExpr::makeUnary(
                NdOp::INT_ZEXT,
                HighExpr::makeVar(Parameter, Function.ReturnType));
            Lower->Type = NdType::makeInt(8, false);
            Lower = HighExpr::makeBinop(NdOp::INT_LEFT, Lower,
                                        HighExpr::makeConst(Offset * 8, 8));
            auto Upper = HighExpr::makeBinop(
                NdOp::INT_AND, HighExpr::makeUndef(8),
                HighExpr::makeConst(~(Mask << (Offset * 8)), 8));
            auto Packed = HighExpr::makeBinop(NdOp::INT_OR, Upper, Lower);
            auto Read = HighExpr::makeBinop(NdOp::SUBBYTES, Packed,
                                            HighExpr::makeConst(ReadOffset, 4));
            Read->Type = Function.ReturnType;
            HighStmt Return;
            Return.Kind = StmtKind::Return;
            Return.RetVal = Read;
            Function.Body.push_back(Return);
            ASSERT_TRUE(HighCEmitter().emit({Function}, Output));
          }
          const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
          const std::string Oracle = ObserveUpper ? R"(
int main(void) {
  read_partial(0xa5);
  return unavailable_count != 1;
}
)"
                                                  : R"(
int main(void) {
  const uint64_t mask = (UINT64_C(1) << (sizeof(read_partial(0)) * 8)) - 1;
  uint64_t seed = 1;
  for (unsigned i = 0; i < 1024; ++i) {
    seed = seed * UINT64_C(6364136223846793005) + 1;
    const uint64_t value = i < 256 ? i : (seed & mask);
    if (read_partial(value) != value || unavailable_count != 0) return 1;
  }
  return 0;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Guard + Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
}

TEST(CallExitRegisters, LowReadsDoNotReplaceAPropagatedWideConstantReturn) {
  for (const auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (const unsigned Bytes : {1u, 2u, 4u})
      for (const bool Rewrite : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(Rewrite);
        // A store consumes AL/AX/EAX without changing the full RAX value.
        // Its synthetic low register view must not become a new return write
        // after the original MOVABS and RETURN operands become constants.
        std::vector<uint8_t> Code = {0x48, 0xb8, 0xab, 0xed, 0xff,
                                     0xff, 0x44, 0x33, 0x22, 0x11};
        if (Bytes == 2)
          Code.push_back(0x66);
        Code.push_back(Bytes == 1 ? 0x88 : 0x89);
        Code.push_back(Format == BinaryFormat::COFF ? 0x01 : 0x07);
        if (Rewrite)
          Code.insert(Code.end(), {0xb8, 0x10, 0x32, 0x54, 0x76});
        Code.push_back(0xc3);
        auto Image = makeImage(Code, {{Text, "read_low"}}, {});
        Image.Format = Format;
        for (const bool LLVM : {false, true})
          for (const bool NoOpt : {false, true}) {
            SCOPED_TRACE(LLVM);
            SCOPED_TRACE(NoOpt);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.OnlyFunctionEntries = {Text};
            Options.LiftMode = LLVM;
            Options.SourceProjection = true;
            Options.NoOpt = NoOpt;
            auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source;
            llvm::raw_string_ostream Output(Source);
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            if (LLVM) {
              ASSERT_TRUE(Result.LlvmModule);
              ASSERT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
              ASSERT_TRUE(
                  LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
            } else
              ASSERT_TRUE(
                  HighCEmitter().emit(Result.HighFuncs, Output, COptions));
            const auto Expected = Rewrite ? "UINT64_C(0x76543210)"
                                          : "UINT64_C(0x11223344ffffedab)";
            const auto Mask = (uint64_t{1} << (8 * Bytes)) - 1;
            const std::string Oracle = R"(
int main(void) {
  uint64_t out = UINT64_C(0xaabbccddeeff0011);
  if ((uint64_t)read_low(&out) != )" + std::string(Expected) +
                                       R"() return 1;
  const uint64_t mask = )" + std::to_string(Mask) +
                                       R"(;
  return out != ((UINT64_C(0xaabbccddeeff0011) & ~mask) |
                 (UINT64_C(0x11223344ffffedab) & mask));
}
)";
            for (llvm::StringRef Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  Source + Oracle,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
          }
      }
}

TEST(CallExitRegisters, BitScanLoopsDeferClobberedDestinationReads) {
  for (bool Forward : {false, true})
    for (bool Initialized : {false, true})
      for (bool WrapResult : {false, true}) {
        SCOPED_TRACE(Forward);
        SCOPED_TRACE(Initialized);
        SCOPED_TRACE(WrapResult);
        // Keep the source in EBX across rand(), which leaves ECX unavailable.
        // Repeated BSF/BSR removes one set bit at a time. The zero-source exit
        // observes the preserved destination; a nonempty input defines it
        // first.
        std::vector<uint8_t> Code = {0x53, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xCB};
        const auto Call = throughSlot(Text + Code.size(), slot(0));
        Code.insert(Code.end(), Call.begin(), Call.end());
        if (Initialized)
          Code.insert(Code.end(), {0xB9, 0x10, 0x32, 0x54, 0x76});
        Code.insert(Code.end(),
                    {0x0F, static_cast<uint8_t>(Forward ? 0xBC : 0xBD), 0xCB,
                     0x74, 0x0B, 0xB8, 1, 0, 0, 0, 0xD3, 0xE0, 0x31, 0xC3, 0xEB,
                     0xF0, 0x89, 0xC8});
        // The folded zero-input return must retain unknown observations even
        // inside a scalar expression, not only as a bare return value.
        if (WrapResult)
          Code.insert(Code.end(), {0x83, 0xF0, 0x01}); // xor eax,1
        Code.insert(Code.end(), {0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
        auto Image = makeImage(Code, {{Text, "scan_bits"}}, {"rand"});
        ASSERT_TRUE(Image.recordImportStorageSlot(
            Iat, "rand", 0, ImportStorageEvidence::LoaderBind));
        for (bool LLVM : {false, true})
          for (bool NoOpt : {false, true}) {
            SCOPED_TRACE(LLVM);
            SCOPED_TRACE(NoOpt);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.OnlyFunctionEntries = {Text};
            Options.LiftMode = LLVM;
            Options.SourceProjection = true;
            Options.NoOpt = NoOpt;
            auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source;
            llvm::raw_string_ostream Output(Source);
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            if (LLVM) {
              ASSERT_TRUE(Result.LlvmModule);
              ASSERT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
              ASSERT_TRUE(
                  LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
            } else
              ASSERT_TRUE(
                  HighCEmitter().emit(Result.HighFuncs, Output, COptions));
            const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
            const std::string Oracle = R"(
int main(void) {
  const uint32_t result_mask = )" + std::string(WrapResult ? "1" : "0") +
                                       R"(;
  for (unsigned bit = 0; bit < 32; ++bit)
    if (scan_bits((uint32_t)1 << bit) != (bit ^ result_mask) || unavailable_count) return 1;
  if (scan_bits(0x20000081u) != ()" + std::string(Forward ? "29" : "0") +
                                       R"( ^ result_mask)
      || unavailable_count) return 2;
  if (scan_bits(0) != ()" + std::string(Initialized ? "0x76543210u" : "0") +
                                       R"( ^ result_mask)
      || unavailable_count != )" + std::string(Initialized ? "0" : "1") +
                                       R"()
    return 3;
  return 0;
}
)";
            for (llvm::StringRef Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  Guard + Source + Oracle,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
          }
      }
}

TEST(CallExitRegisters, DeferredPhiCopiesPreserveParallelEdgesAndWidths) {
  llvm::LLVMContext Context;
  llvm::Module Module("deferred-phi-swaps", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Word = llvm::Type::getInt32Ty(Context);
  auto *Byte = llvm::Type::getInt8Ty(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word, Word}, false),
      llvm::GlobalValue::ExternalLinkage, "swap_unknown", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
  auto *Loop = llvm::BasicBlock::Create(Context, "loop", Function);
  auto *Step = llvm::BasicBlock::Create(Context, "step", Function);
  auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
  auto *Read = llvm::BasicBlock::Create(Context, "read", Function);
  auto *Skip = llvm::BasicBlock::Create(Context, "skip", Function);
  llvm::IRBuilder<> Builder(Entry);
  auto *Unknown = llvm_source_unknown::create(Builder, Byte);
  auto *UnusedWide = Builder.CreateZExt(Unknown, Word);
  Builder.CreateBr(Loop);
  Builder.SetInsertPoint(Loop);
  auto *Counter = Builder.CreatePHI(Word, 2, "counter");
  auto *Left = Builder.CreatePHI(Byte, 2, "left");
  auto *Right = Builder.CreatePHI(Byte, 2, "right");
  auto *Unused = Builder.CreatePHI(Word, 2, "unused");
  Counter->addIncoming(Function->getArg(0), Entry);
  Left->addIncoming(Unknown, Entry);
  Right->addIncoming(Builder.getInt8(0xF2), Entry);
  Unused->addIncoming(UnusedWide, Entry);
  Builder.CreateCondBr(Builder.CreateICmpEQ(Counter, Builder.getInt32(0)), Exit,
                       Step);
  Builder.SetInsertPoint(Step);
  Counter->addIncoming(Builder.CreateSub(Counter, Builder.getInt32(1)), Step);
  Left->addIncoming(Right, Step);
  Right->addIncoming(Left, Step);
  // A copy-only cycle has no observation or payload declaration.
  Unused->addIncoming(
      Builder.CreateZExt(Builder.CreateTrunc(Unused, Byte), Word), Step);
  Builder.CreateBr(Loop);
  Builder.SetInsertPoint(Exit);
  // The casts are transport too. Merely crossing them on the skipped read
  // must not observe the unavailable byte or lose sign extension.
  auto *Signed = Builder.CreateSExt(Right, Word);
  Builder.CreateCondBr(
      Builder.CreateICmpNE(Function->getArg(1), Builder.getInt32(0)), Read,
      Skip);
  Builder.SetInsertPoint(Read);
  Builder.CreateRet(Signed);
  Builder.SetInsertPoint(Skip);
  Builder.CreateRet(Builder.getInt32(17));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
  const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
  const std::string Oracle = R"(
int main(void) {
  for (unsigned n = 0; n < 8; ++n) {
    if (swap_unknown(n, 0) != 17 || unavailable_count) return 1;
    int32_t result = swap_unknown(n, 1);
    if (n & 1) {
      if (result != 0 || unavailable_count != 1) return 2;
    } else if (result != -14 || unavailable_count) return 3;
    unavailable_count = 0;
  }
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Guard + Source + Oracle,
        {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(CallExitRegisters, DispatchPhiRetainsOnlyObservedTransport) {
  // A large jump table can carry the same register around a loop on
  // hundreds of edges. Its only incoming load must be defined whenever
  // we print that transfer. Repeated loop edges are not observations.
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    llvm::LLVMContext Context;
    llvm::Module Module("dispatch-phi", Context);
    Module.setDataLayout("e-p:64:64");
    auto *Word = llvm::Type::getInt32Ty(Context);
    auto *Ptr = llvm::PointerType::getUnqual(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word, Ptr}, false),
        llvm::GlobalValue::ExternalLinkage, "dispatch_value", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Read = llvm::BasicBlock::Create(Context, "read", Function);
    auto *Loop = llvm::BasicBlock::Create(Context, "loop", Function);
    auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
    llvm::IRBuilder<> Builder(Entry);
    auto *Index = Function->getArg(0);
    auto *Unknown = llvm_source_unknown::create(Builder, Word);
    Builder.CreateCondBr(Builder.CreateICmpEQ(Index, Builder.getInt32(0)), Loop,
                         Read);
    Builder.SetInsertPoint(Read);
    auto *Input = Builder.CreateLoad(Word, Function->getArg(1), "payload");
    Builder.CreateBr(Loop);
    Builder.SetInsertPoint(Loop);
    constexpr unsigned Cases = 128;
    auto *Carrier = Builder.CreatePHI(Word, Cases + 2, "carrier");
    Carrier->addIncoming(Unknown, Entry);
    Carrier->addIncoming(Input, Read);
    auto *Dispatch = Builder.CreateSwitch(Index, Exit, Cases);
    for (unsigned I = 1; I <= Cases; ++I) {
      Dispatch->addCase(Builder.getInt32(I), Loop);
      Carrier->addIncoming(Carrier, Loop);
    }
    Builder.SetInsertPoint(Exit);
    Builder.CreateRet(Observed ? static_cast<llvm::Value *>(Carrier) : Index);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
    EXPECT_EQ(Source.find("__builtin_trap") != std::string::npos, Observed);
    if (!Observed) {
      EXPECT_EQ(Source.find("carrier"), std::string::npos);
      EXPECT_EQ(Source.find("payload"), std::string::npos);
    }
    const std::string Oracle = R"(
int main(void) {
  uint32_t input = 173;
  return dispatch_value(257, &input) != )" +
                               std::string(Observed ? "173" : "257") + R"(;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + Oracle, {Level, "-Werror=uninitialized"});
  }
}

TEST(CallExitRegisters, TypedMemberStoresRetainUnknownExpressions) {
  for (const TypeRef &Field :
       {NdType::makeInt(8, false), NdType::makePtr(NdType::makeVoid()),
        NdType::makeFloat(8)}) {
    auto Record = NdType::makeNamedRecord("unknown_destination", 8);
    Record->FieldDisplayNames = {"value"};
    Record->FieldDisplayOffsets = {0};
    Record->FieldDisplayTypes = {Field};
    const auto Pointer = NdType::makePtr(Record);
    HighFunc Function;
    Function.Name = "observe_unknown_member";
    Function.Entry = Text;
    Function.ReturnType = NdType::makeVoid();
    Function.Params.push_back({"arg0", Pointer});
    MedVar Parameter;
    Parameter.Kind = MedVar::Param;
    Parameter.Id = 0;
    Parameter.Size = 8;
    Parameter.TheArch = Arch::X64;
    HighStmt Store;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = HighExpr::makeVar(Parameter, Pointer);
    Store.StoreVal = HighExpr::makeUndef(8);
    Store.StoreVal->Type = Field;
    Function.Body.push_back(Store);
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Output));
    const std::string FieldSpelling = Field->Kind == NdTypeKind::Ptr ? "void*"
                                      : Field->Kind == NdTypeKind::Float
                                          ? "double"
                                          : "uint64_t";
    // Pointer-only display records are supplied by the caller's header.
    const std::string Guard =
        "#include <stdint.h>\nstruct unknown_destination { " + FieldSpelling +
        " value; };\n" + R"(
#include <stdlib.h>
static void unavailable(void) { exit(0); }
#define __builtin_trap() unavailable()
)";
    const std::string Oracle = R"(
int main(void) {
  struct unknown_destination destination = {0};
  observe_unknown_member(&destination);
  return 1;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Guard + Source + Oracle,
          {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(CallExitRegisters, OpaqueExitDoesNotInventAStoredValue) {
  constexpr va_t Producer = Text + 0x80;
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    const bool Windows = Format == BinaryFormat::COFF;
    const uint8_t Frame = Windows ? 32 : 0;
    std::vector<uint8_t> Code(0x110, 0xCC);
    // CPUID supplies dynamic extra outputs outside the ordinary source ABI.
    // Until a call-state contract recovers them, an observed store must remain
    // explicitly unavailable through source optimization and both C routes.
    std::vector<uint8_t> Caller = {
        0x53, 0x48, 0x89, static_cast<uint8_t>(Windows ? 0xCB : 0xFB),
        0x48, 0x83, 0xEC, Frame,
        0xE8};
    const auto Displacement = rel32(Text + Caller.size() + 4, Producer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    const std::vector<uint8_t> Suffix = {
        0x48,  0x89, static_cast<uint8_t>(Windows ? 0x0B : 0x3B),
        0x48,  0x83, 0xC4,
        Frame, 0x5B, 0xC3};
    Caller.insert(Caller.end(), Suffix.begin(), Suffix.end());
    put(Code, Text, Caller);
    std::vector<uint8_t> Callee = {0x53, 0x31, 0xC0, 0x31,
                                   0xC9, 0x0F, 0xA2, 0x5B};
    if (!Windows)
      Callee.insert(Callee.end(), {0x89, 0xCF});
    Callee.insert(Callee.end(), {0xB8, 1, 0, 0, 0, 0xC3});
    put(Code, Producer, Callee);
    for (unsigned I = 0; I < 6; ++I)
      put(Code, Text + 0xA0 + 16 * I,
          {0xB8, static_cast<uint8_t>(I + 2), 0, 0, 0, 0xC3});
    auto Image = makeImage(Code,
                           {{Text, "observe_exit"},
                            {Producer, "produce_exit"},
                            {Text + 0xA0, "independent_a"},
                            {Text + 0xB0, "independent_b"},
                            {Text + 0xC0, "independent_c"},
                            {Text + 0xD0, "independent_d"},
                            {Text + 0xE0, "independent_e"},
                            {Text + 0xF0, "independent_f"}},
                           {});
    Image.Format = Format;
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true})
        for (bool Shards : {false, true}) {
          if (Shards && !LLVM)
            continue;
          SCOPED_TRACE(Shards);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text, Producer};
          if (Shards)
            for (unsigned I = 0; I < 6; ++I)
              Options.OnlyFunctionEntries.insert(Text + 0xA0 + 16 * I);
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          ASSERT_EQ(Result.MedFuncs.size(), Shards ? 8u : 2u);
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(LLVMCEmitter().emit(
                *Result.LlvmModule, Output, COptions, nullptr, nullptr,
                Result.LlvmModule->getFunction("observe_exit")));
          } else {
            std::erase_if(Result.HighFuncs, [](const HighFunc &Function) {
              return Function.Entry != Text;
            });
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          }
          const llvm::StringRef Generated(Source);
          std::string Provider;
          if (Generated.contains(", produce_exit) __asm__(")) {
            // Open declarations carry a linker name, not a C signature for
            // a definition. Bind the independent oracle to that same name.
            if (Generated.contains(
                    ", produce_exit) __asm__(\"produce_exit\")")) {
              Provider = R"(
int64_t neverd_test_producer(void) __asm__("produce_exit");
)";
            } else {
              ASSERT_TRUE(Generated.contains(
                  ", produce_exit) __asm__(__NEVERD_WIN64_STR("
                  "__USER_LABEL_PREFIX__) \"produce_exit\")"))
                  << Source;
              Provider = R"(
#define NEVERD_TEST_STRING_INNER(x) #x
#define NEVERD_TEST_STRING(x) NEVERD_TEST_STRING_INNER(x)
int64_t neverd_test_producer(void)
    __asm__(NEVERD_TEST_STRING(__USER_LABEL_PREFIX__) "produce_exit");
#undef NEVERD_TEST_STRING
#undef NEVERD_TEST_STRING_INNER
)";
            }
            Provider += R"(
int64_t neverd_test_producer(void) { ++observed_calls; return 1; }
)";
          } else {
            const auto Name = Source.find(" produce_exit(");
            ASSERT_NE(Name, std::string::npos) << Source;
            const auto Start = Source.rfind('\n', Name) + 1;
            const auto End = Source.find(';', Name);
            ASSERT_NE(End, std::string::npos) << Source;
            Provider = Source.substr(Start, End - Start) +
                       " { ++observed_calls; return 1; }\n";
          }
          const std::string Guard = R"(
#include <stdint.h>
#include <stdlib.h>
static uint64_t observed_output = 999;
static unsigned observed_calls;
static void unavailable(void) {
  exit(observed_output == 999 && observed_calls == 1 ? 0 : 2);
}
#define __builtin_trap() unavailable()
)";
          const std::string Oracle = R"(
int main(void) {
  observe_exit(&observed_output);
  return 1;
}
)";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Guard + Source + Provider + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
  }
}

/// HighC for the functions at \p Entries of \p Img.
std::string liftEntries(const BinaryImage &Img, std::set<va_t> Entries) {
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, std::move(Entries));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  return Source;
}

/// The definition of function \p Name in \p Source: the line naming it that
/// opens a body, not a declaration before it.
std::string body(const std::string &Source, const std::string &Name) {
  const std::string Head = " " + Name + "(";
  for (size_t At = Source.find(Head); At != std::string::npos;
       At = Source.find(Head, At + 1)) {
    const size_t LineEnd = Source.find('\n', At);
    if (LineEnd == std::string::npos || Source[LineEnd - 1] != '{')
      continue;
    const size_t Close = Source.find("\n}", LineEnd);
    if (Close == std::string::npos)
      return {};
    const size_t Start = Source.rfind('\n', At) + 1;
    return Source.substr(Start, Close + 2 - Start);
  }
  return {};
}

unsigned family(uint64_t RegOff) { return static_cast<unsigned>(RegOff / 8); }

TEST(Win64CallContract, ADeclaredCallerCanHandUntouchedWordsToAThunk) {
  // relay selects the routine in RCX without reading any of its parameters.
  // Only its signature witnesses the arguments still held in RDX, R8 and R9.
  constexpr va_t Relay = Text + 0x40, Thunk = Text + 0x60, Target = Text + 0x80;
  std::vector<uint8_t> Code(0x100, 0xCC);
  put(Code, Text, {0x48, 0x83, 0xEC, 0x28,       // sub rsp, 28h
                   0x31, 0xC9,                   // xor ecx, ecx
                   0xBA, 2,    0,    0,    0,    // mov edx, 2
                   0x41, 0xB8, 3,    0,    0, 0, // mov r8d, 3
                   0x41, 0xB9, 4,    0,    0, 0, // mov r9d, 4
                   0xE8});
  put(Code, Text + 24, rel32(Text + 28, Relay));
  const std::vector<uint8_t> Leave = {0x48, 0x83, 0xC4, 0x28, 0xC3};
  put(Code, Text + 28, Leave);
  put(Code, Relay, {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x0D});
  put(Code, Relay + 7, rel32(Relay + 11, Target));
  put(Code, Relay + 11, {0xE8});
  put(Code, Relay + 12, rel32(Relay + 16, Thunk));
  put(Code, Relay + 16, Leave);
  put(Code, Thunk,
      {0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xC8, // mov rax, rcx
       0xFF, 0xD0});                             // call rax
  put(Code, Thunk + 9, Leave);
  put(Code, Target,
      {0x4A, 0x8D, 0x04, 0x42, // lea rax, [rdx+r8*2]
       0x4A, 0x8D, 0x04, 0x88, // lea rax, [rax+r9*4]
       0xC3});
  const auto Image = makeImage(Code,
                               {{Text, "caller"},
                                {Relay, "relay"},
                                {Thunk, "thunk"},
                                {Target, "target"}},
                               {});
  class Signature : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveCallSignature(va_t Entry) const override {
      if (Entry != Relay)
        return std::nullopt;
      FunctionSym F;
      F.Name = "relay";
      F.Addr = Entry;
      F.StatesCall = true;
      const TypeRef Word = NdType::makeInt(8);
      F.ReturnType = Word;
      F.Params = {
          {"first", Word}, {"second", Word}, {"third", Word}, {"fourth", Word}};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  for (const bool Declared : {false, true})
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(Declared);
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      auto *Info = Declared ? &Debug : nullptr;
      auto Result = Pipeline().run(Image, Context, Options, Info);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.CallPrototypeArguments.count(Relay), Declared ? 1u : 0u);
      ASSERT_TRUE(Result.CallArgumentForwarders.count(Thunk));
      const auto &Reads = Result.CallEntryReadGPRs;
      ASSERT_TRUE(Reads.count(Thunk));
      for (const auto Reg : {x86reg::RDX, x86reg::R8, x86reg::R9})
        EXPECT_EQ(Reads.at(Thunk)[family(Reg)], Declared ? 8u : 0u);
      CEmitterOptions C;
      C.TheArch = Image.Arch;
      C.Format = Image.Format;
      C.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        ASSERT_TRUE(
            LLVMCEmitter().emit(*Result.LlvmModule, Out, C, Info, &Image));
      } else {
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C, Info));
      }
      const std::string Body = body(Source, "thunk");
      ASSERT_FALSE(Body.empty()) << Source;
      EXPECT_EQ(Body.find("arg1, arg2, arg3)") != std::string::npos, Declared)
          << Source;
      if (Declared) {
        const std::string RelayText = body(Source, "relay");
        EXPECT_NE(RelayText.find("thunk("), std::string::npos) << Source;
        EXPECT_NE(RelayText.find(", arg1, arg2, arg3)"), std::string::npos)
            << Source;
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  return relay(1, 2, 3, 4) != 24 ||
         relay(1, 0x100000002LL, 0x300000003LL, 0x500000004LL) != 0x1B00000018LL;
}
)C",
                                                    {Level});
      }
    }
}

TEST(Win64CallContract, CpuidScratchExchangeAddsNoPhantomParameters) {
  constexpr va_t Query = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  std::vector<uint8_t> Call = {0xE8};
  for (uint8_t B : rel32(Text + 9, Query))
    Call.push_back(B);
  put(Code, Text, framed({Call}));
  put(Code, Query, {0x31, 0xC0,             // xor eax, eax
                    0x31, 0xC9,             // xor ecx, ecx
                    0x4C, 0x87, 0xC3,       // xchg rbx, r8
                    0x0F, 0xA2,             // cpuid
                    0x4C, 0x87, 0xC3,       // xchg rbx, r8
                    0x44, 0x31, 0xC0,       // xor eax, r8d
                    0x31, 0xC8, 0x31, 0xD0, // xor eax, ecx; xor eax, edx
                    0xC3});                 // ret
  const BinaryImage Img =
      makeImage(Code, {{Text, "query_wrapper"}, {Query, "cpu_query"}}, {});
  for (bool IncludeCallee : {false, true}) {
    SCOPED_TRACE(IncludeCallee);
    const std::set<va_t> Entries =
        IncludeCallee ? std::set<va_t>{Text, Query} : std::set<va_t>{Text};
    const std::string Source = liftEntries(Img, Entries);
    EXPECT_NE(Source.find("query_wrapper(void)"), std::string::npos) << Source;
    EXPECT_NE(Source.find("cpu_query()"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
    if (IncludeCallee)
      EXPECT_NE(Source.find("cpu_query(void)"), std::string::npos) << Source;

    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.LiftMode = true;
    Opts.SourceProjection = true;
    Opts.NoOpt = true;
    Opts.OnlyFunctionEntries = Entries;
    auto Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_NE(Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    if (IncludeCallee) {
      auto *Callee = Result.LlvmModule->getFunction("cpu_query");
      ASSERT_NE(Callee, nullptr);
      EXPECT_EQ(Callee->arg_size(), 0u);
    }
    auto *Caller = Result.LlvmModule->getFunction("query_wrapper");
    ASSERT_NE(Caller, nullptr);
    EXPECT_EQ(Caller->arg_size(), 0u);
    unsigned Calls = 0;
    for (auto &Block : *Caller)
      for (auto &Instruction : Block)
        if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction);
            Call && !llvm_source_unknown::isValue(Call) &&
            (!Call->getCalledFunction() ||
             !Call->getCalledFunction()->isIntrinsic())) {
          ++Calls;
          EXPECT_EQ(Call->arg_size(), 0u);
        }
    EXPECT_EQ(Calls, 1u);
    // Unoptimized IR may keep unobserved entry-state transport. Neither the
    // wrapper nor its CPUID helper may turn that transport into a source read.
    std::string LLVMSource;
    llvm::raw_string_ostream Output(LLVMSource);
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
    EXPECT_EQ(LLVMSource.find("unknown machine state"), std::string::npos)
        << LLVMSource;
  }
}

TEST(Win64CallContract, ACallThroughTheImportSlotPassesTheCallersArguments) {
  // wrap(s, f) calls fputs through its slot without writing RCX or RDX.
  constexpr va_t Wrap = Text;
  std::vector<uint8_t> Code(0x20, 0xCC);
  put(Code, Wrap, framed({throughSlot(Wrap + 4, slot(0))}));
  const BinaryImage Img = makeImage(Code, {{Wrap, "wrap"}}, {"fputs"});
  const std::string Source = liftEntries(Img, {Wrap});
  const std::string Body = body(Source, "wrap");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(
      Body.find("fputs((void *)(uintptr_t)arg0, (void *)(uintptr_t)arg1)"),
      std::string::npos)
      << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(Win64CallContract, ImmutableImportReferencesKeepIncomingArguments) {
  constexpr va_t Reference = Text + 0x1000;
  for (const char *Name : {"exit", "_exit", "fputs"})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(NoOpt);
      std::vector<uint8_t> Load = {0x48, 0x8b, 0x05}; // mov rax,[rip+refptr]
      const auto Displacement = rel32(Text + 11, Reference);
      Load.insert(Load.end(), Displacement.begin(), Displacement.end());
      auto Image = makeImage(framed({Load, {0xff, 0x10}}),
                             {{Text, "reference_wrapper"}}, {Name});
      Segment Data;
      Data.VA = Reference;
      Data.Size = Data.FileSz = 8;
      Data.Flags = SegmentFlags::Readable;
      Data.Data.resize(8);
      writeLE<uint64_t>(Data.Data.data(), Iat);
      Image.Segments.push_back(std::move(Data));
      for (auto &Segment : Image.Segments) {
        Segment.FileSz = Segment.Data.size();
        Section Storage;
        Storage.VA = Segment.VA;
        Storage.Flags = Segment.Flags;
        Storage.Size = Segment.Size;
        Storage.FileSz = Segment.FileSz;
        Image.Sections.push_back(std::move(Storage));
      }
      Image.DataPtrRelocSlots.insert(Reference);
      Image.DataPtrRelocTargetOwners.emplace(Reference, Iat);
      Image.BaseRelocations.push_back(
          {Reference, llvm::COFF::IMAGE_REL_BASED_DIR64});
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, Name, 0, ImportStorageEvidence::LoaderBind));
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.LiftMode = Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      Options.OnlyFunctionEntries = {Text};
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_NE(Result.LlvmModule, nullptr);
      ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      auto *Wrapper = Result.LlvmModule->getFunction("reference_wrapper");
      auto *Callee = Result.LlvmModule->getFunction(Name);
      ASSERT_NE(Wrapper, nullptr);
      ASSERT_NE(Callee, nullptr);
      const unsigned Arguments = llvm::StringRef(Name) == "fputs" ? 2 : 1;
      ASSERT_EQ(Wrapper->arg_size(), Arguments);
      ASSERT_EQ(Callee->arg_size(), Arguments);
      unsigned Calls = 0;
      for (const auto &Block : *Wrapper)
        for (const auto &Instruction : Block)
          if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction);
              Call && Call->getCalledFunction() == Callee) {
            ++Calls;
            ASSERT_EQ(Call->arg_size(), Arguments);
            for (unsigned I = 0; I < Arguments; ++I)
              EXPECT_EQ(Call->getArgOperand(I)->stripPointerCasts(),
                        Wrapper->getArg(I)->stripPointerCasts());
          }
      EXPECT_EQ(Calls, 1u);
    }
}

TEST(Win64CallContract, LLVMImportCallKeepsUnwrittenLeadingArgument) {
  // run_pipe(command): RCX is forwarded, only the second argument is set.
  constexpr va_t Wrap = Text;
  std::vector<uint8_t> Code(0x20, 0xCC);
  put(Code, Wrap,
      framed({{0xBA, 0x45, 0x23, 0x01, 0x00}, throughSlot(Wrap + 9, slot(0))}));
  BinaryImage Img = makeImage(Code, {{Wrap, "wrap"}}, {"_popen"});
  ASSERT_TRUE(Img.recordImportStorageSlot(slot(0), "_popen", 0,
                                          ImportStorageEvidence::PointerTable));
  for (bool NoOpt : {true, false}) {
    SCOPED_TRACE(NoOpt);
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.LiftMode = true;
    Opts.SourceProjection = true;
    Opts.NoOpt = NoOpt;
    Opts.OnlyFunctionEntries = {Wrap};
    auto Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_NE(Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    auto *Caller = Result.LlvmModule->getFunction("wrap");
    auto *Callee = Result.LlvmModule->getFunction("_popen");
    ASSERT_NE(Caller, nullptr);
    ASSERT_NE(Callee, nullptr);
    ASSERT_EQ(Caller->arg_size(), 1u);
    ASSERT_EQ(Callee->arg_size(), 2u);
    unsigned Calls = 0;
    for (auto &Block : *Caller)
      for (auto &Instruction : Block)
        if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction);
            Call && Call->getCalledFunction() == Callee) {
          ++Calls;
          EXPECT_EQ(Call->getFunctionType(), Callee->getFunctionType());
          ASSERT_EQ(Call->arg_size(), 2u);
          EXPECT_EQ(Call->getArgOperand(0), Caller->getArg(0));
          auto *Second =
              llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(1));
          ASSERT_NE(Second, nullptr);
          EXPECT_EQ(Second->getZExtValue(), 0x12345u);
        }
    EXPECT_EQ(Calls, 1u);
  }
}

TEST(Win64CallContract, SavedXmmRegistersDoNotShiftTheFifthParameter) {
  // Sum five integer arguments while saving/restoring nonvolatile XMM6/7.
  // The save slots are frame state, never extra parameters between R9 and
  // the incoming stack argument.
  const std::vector<uint8_t> Code{
      0x48, 0x83, 0xEC, 0x48,       // sub rsp,72
      0x0F, 0x29, 0x74, 0x24, 0x20, // movaps [rsp+32],xmm6
      0x0F, 0x29, 0x7C, 0x24, 0x30, // movaps [rsp+48],xmm7
      0x66, 0x0F, 0xEF, 0xF6,       // pxor xmm6,xmm6
      0x66, 0x0F, 0xEF, 0xFF,       // pxor xmm7,xmm7
      0x48, 0x8B, 0x44, 0x24, 0x70, // mov rax,[rsp+112]
      0x48, 0x01, 0xC8,             // add rax,rcx
      0x48, 0x01, 0xD0,             // add rax,rdx
      0x4C, 0x01, 0xC0,             // add rax,r8
      0x4C, 0x01, 0xC8,             // add rax,r9
      0x0F, 0x28, 0x74, 0x24, 0x20, // movaps xmm6,[rsp+32]
      0x0F, 0x28, 0x7C, 0x24, 0x30, // movaps xmm7,[rsp+48]
      0x48, 0x83, 0xC4, 0x48, 0xC3};
  const auto Image = makeImage(Code, {{Text, "sum_five"}}, {});
  for (bool NoOpt : {true, false}) {
    SCOPED_TRACE(NoOpt);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = true;
    Options.SourceProjection = true;
    Options.NoOpt = NoOpt;
    Options.OnlyFunctionEntries = {Text};
    const auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_NE(Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    auto *Function = Result.LlvmModule->getFunction("sum_five");
    ASSERT_NE(Function, nullptr);
    ASSERT_EQ(Function->arg_size(), 5u);
    for (const auto &Argument : Function->args())
      EXPECT_TRUE(Argument.getType()->isIntegerTy(64));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, {}));
    const std::string Driver = R"(
int main(void) {
  for (uint64_t i = 0; i != 1024; ++i) {
    uint64_t a = i * UINT64_C(0x9e3779b97f4a7c15);
    uint64_t b = ~a, c = i << 32, d = i * i, e = (i + 1) << 40;
    if (sum_five(a, b, c, d, e) != a + b + c + d + e) return 1;
  }
  return 0;
}
)";
    for (llvm::StringRef Optimization : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + Driver,
          {Optimization, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(Win64CallContract, AThunkJumpingThroughTheSlotForwardsTheArguments) {
  // A MinGW thunk `jmp [__imp_fputs]`, called by wrap(s, f) without writing
  // RCX or RDX: both read the parameters fputs reads.
  constexpr va_t Wrap = Text, Thunk = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> Call = {0xE8};
  for (uint8_t B : rel32(Wrap + 4 + 5, Thunk))
    Call.push_back(B);
  put(Code, Wrap, framed({Call}));
  put(Code, Thunk, throughSlot(Thunk, slot(0), /*Jump=*/true));
  const BinaryImage Img =
      makeImage(Code, {{Wrap, "wrap"}, {Thunk, "fputs_thunk"}}, {"fputs"});
  const std::string Source = liftEntries(Img, {Wrap, Thunk});
  const std::string ThunkBody = body(Source, "fputs_thunk");
  ASSERT_FALSE(ThunkBody.empty()) << Source;
  EXPECT_NE(
      ThunkBody.find("fputs((void *)(uintptr_t)arg0, (void *)(uintptr_t)arg1)"),
      std::string::npos)
      << ThunkBody;
  const std::string WrapBody = body(Source, "wrap");
  ASSERT_FALSE(WrapBody.empty()) << Source;
  EXPECT_NE(WrapBody.find("fputs_thunk(arg0, arg1)"), std::string::npos)
      << WrapBody;
  for (const std::string &Body : {ThunkBody, WrapBody})
    EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(Win64CallContract, AThunkForwardsTheStackArgumentsItsImportReads) {
  // A MinGW thunk `jmp [__imp___getmainargs]`, called by wrap(a, b, c, d, e)
  // with its own arguments: __getmainargs reads a fifth on the stack, which
  // wrap stores at [rsp+20h] and the thunk leaves where its caller put it.
  constexpr va_t Wrap = Text, Thunk = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> Body = {
      0x48, 0x83, 0xEC, 0x38,       // sub rsp, 38h
      0x48, 0x8B, 0x44, 0x24, 0x60, // mov rax, [rsp+60h]
      0x48, 0x89, 0x44, 0x24, 0x20, // mov [rsp+20h], rax
      0xE8};                        // call Thunk
  for (uint8_t B : rel32(Wrap + Body.size() + 4, Thunk))
    Body.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x38, 0xC3}) // add rsp, 38h; ret
    Body.push_back(B);
  put(Code, Wrap, Body);
  put(Code, Thunk, throughSlot(Thunk, slot(0), /*Jump=*/true));
  BinaryImage Img = makeImage(
      Code, {{Wrap, "wrap"}, {Thunk, "getmainargs_thunk"}}, {"__getmainargs"});
  // The PE loader records the thunk as the import's stub.
  ASSERT_TRUE(Img.recordImportStub(Thunk, 0));
  const std::string Source = liftEntries(Img, {Wrap, Thunk});
  const std::string ThunkBody = body(Source, "getmainargs_thunk");
  ASSERT_FALSE(ThunkBody.empty()) << Source;
  EXPECT_NE(ThunkBody.find("arg4)"), std::string::npos) << ThunkBody;
  const std::string WrapBody = body(Source, "wrap");
  ASSERT_FALSE(WrapBody.empty()) << Source;
  // A call to the stub names the import.
  EXPECT_NE(WrapBody.find("__getmainargs("), std::string::npos) << WrapBody;
  EXPECT_NE(WrapBody.find("arg4)"), std::string::npos) << WrapBody;
  for (const std::string &Body : {ThunkBody, WrapBody})
    EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(Win64CallContract, OwnedX87ContextKeepsCallSetupAndTailArguments) {
  // Win64 owns the x87 stack as one context and publishes it around every
  // call. That transport neither ends the stores that set a call's stack
  // arguments nor separates a tail jump from its return.
  constexpr va_t Caller = Text, Thunk = Text + 0x60;
  std::vector<uint8_t> Code(0x80, 0xCC);
  std::vector<uint8_t> CallerCode = {
      0x48, 0x83, 0xEC, 0x48,                         // sub rsp, 48h
      0xD9, 0xE8, 0xDD, 0xD8,                         // fld1; fstp st(0)
      0x48, 0xC7, 0x44, 0x24, 0x20, 0xF5, 0x01, 0, 0, // mov [rsp+20h], 501
      0x48, 0xC7, 0x44, 0x24, 0x28, 0x5A, 0x02, 0, 0, // mov [rsp+28h], 602
      0x48, 0xC7, 0x44, 0x24, 0x30, 0xBF, 0x02, 0, 0, // mov [rsp+30h], 703
      0x48, 0xC7, 0x44, 0x24, 0x38, 0x24, 0x03, 0, 0, // mov [rsp+38h], 804
      0x41, 0xB9, 4,    0,    0,    0,                // mov r9d, 4
      0x41, 0xB8, 3,    0,    0,    0,                // mov r8d, 3
      0xBA, 2,    0,    0,    0,                      // mov edx, 2
      0xB9, 1,    0,    0,    0};                     // mov ecx, 1
  const auto Call = throughSlot(Caller + CallerCode.size(), slot(0));
  CallerCode.insert(CallerCode.end(), Call.begin(), Call.end());
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x48, 0xC3}) // add rsp, 48h; ret
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  // The thunk changes x87 state, then jumps to the import with its own
  // caller's arguments, four of them in that caller's outgoing stack area.
  std::vector<uint8_t> ThunkCode = {0xD9, 0xE8, 0xDD, 0xD8}; // fld1; fstp st(0)
  const auto Jump =
      throughSlot(Thunk + ThunkCode.size(), slot(0), /*Jump=*/true);
  ThunkCode.insert(ThunkCode.end(), Jump.begin(), Jump.end());
  put(Code, Thunk, ThunkCode);
  const BinaryImage Img = makeImage(
      Code, {{Caller, "caller"}, {Thunk, "x87_thunk"}}, {"RtlVirtualUnwind"});
  const std::string Source = liftEntries(Img, {Caller, Thunk});
  EXPECT_NE(Source.find("neverd_x87_"), std::string::npos) << Source;
  const std::string CallerBody = body(Source, "caller");
  ASSERT_FALSE(CallerBody.empty()) << Source;
  EXPECT_NE(CallerBody.find("RtlVirtualUnwind("), std::string::npos)
      << CallerBody;
  // 501, 602, 703 and 804, as C writes numbers by default.
  for (const char *Value : {"0x1F5", "0x25A", "0x2BF", "0x324"})
    EXPECT_NE(CallerBody.find(Value), std::string::npos) << Value << '\n'
                                                         << CallerBody;
  const std::string ThunkBody = body(Source, "x87_thunk");
  ASSERT_FALSE(ThunkBody.empty()) << Source;
  EXPECT_NE(ThunkBody.find("arg7)"), std::string::npos) << ThunkBody;
  for (const std::string &Text : {CallerBody, ThunkBody})
    EXPECT_EQ(Text.find("unknown value"), std::string::npos) << Text;
}

TEST(Win64CallContract, AFormatReadsTheArgumentsTheCallerForwards) {
  // A wrapper replaces RCX with the format and passes the other three
  // registers unchanged. The fifth argument goes above the shadow space.
  // EAX holds that value, not a System V count of vector arguments.
  constexpr va_t Format = Text + 0x1000, Call = Text + 21;
  auto Wrapper = [&](std::string Message, const char *Name = "printf",
                     std::vector<uint8_t> Load = {0x48, 0x8D, 0x0D}) {
    BinaryImage Img =
        makeImage(framed({{0xB8, 7, 0, 0, 0},             // mov eax, 7
                          {0x48, 0x89, 0x44, 0x24, 0x20}, // mov [rsp+20h], rax
                          Load,
                          rel32(Call, Format), // lea reg, [fmt]
                          throughSlot(Call, slot(0))}),
                  {{Text, "report"}}, {Name});
    Segment Data;
    Data.Name = ".rdata";
    Data.VA = Format;
    Data.Flags = SegmentFlags::Readable;
    Data.Data.assign(Message.begin(), Message.end());
    Data.Data.push_back(0);
    Data.Size = Data.FileSz = Data.Data.size();
    Section Storage;
    Storage.Name = Data.Name;
    Storage.VA = Data.VA;
    Storage.Flags = Data.Flags;
    Storage.Size = Storage.FileSz = Data.FileSz;
    Img.Sections.push_back(std::move(Storage));
    Img.Segments.push_back(std::move(Data));
    return Img;
  };
  const std::string Message = "%lu %lld %u %p";
  for (const auto &Entries : {std::set<va_t>{}, std::set<va_t>{Text}}) {
    llvm::LLVMContext Ctx;
    const auto Result = run(Wrapper(Message), Ctx, Entries);
    ASSERT_TRUE(Result.CallEntryReadGPRs.count(Text));
    const auto &Reads = Result.CallEntryReadGPRs.at(Text);
    EXPECT_EQ(Reads[family(x86reg::RDX)], 4u);
    EXPECT_EQ(Reads[family(x86reg::R8)], 8u);
    EXPECT_EQ(Reads[family(x86reg::R9)], 4u);
    ASSERT_TRUE(Result.FormattedCalls.count(Call));
    const auto &Args = Result.FormattedCalls.at(Call).Arguments;
    ASSERT_EQ(Args.size(), 5u);
    EXPECT_EQ(Args[0].Register, x86reg::RCX);
    EXPECT_TRUE(Args[0].Pointer);
    EXPECT_EQ(Args[1].Bytes, 4u);
    EXPECT_EQ(Args[2].Bytes, 8u);
    EXPECT_EQ(Args[3].Bytes, 4u);
    EXPECT_EQ(Args[4].EntryStackOffset, 40u);
    EXPECT_EQ(Args[4].Bytes, 8u);
    EXPECT_TRUE(Args[4].Pointer);
  }
  // A stream or destination precedes the format in RDX. snprintf also
  // has a size, moving the format to R8. A star consumes an int.
  for (const char *Name : {"fprintf", "sprintf", "snprintf"}) {
    SCOPED_TRACE(Name);
    const bool Sized = std::string_view(Name) == "snprintf";
    auto Image = Sized ? Wrapper("%*lld", Name, {0x4c, 0x8d, 0x05})
                       : Wrapper("%u %*lld", Name, {0x48, 0x8d, 0x15});
    Image.Imports.front().Module = "UCRTBASE.dll";
    llvm::LLVMContext Ctx;
    const auto Result = run(Image, Ctx, {Text});
    ASSERT_TRUE(Result.FormattedCalls.count(Call));
    const auto &Args = Result.FormattedCalls.at(Call).Arguments;
    ASSERT_EQ(Args.size(), 5u);
    EXPECT_EQ(Args[Sized ? 2 : 1].Register, Sized ? x86reg::R8 : x86reg::RDX);
    EXPECT_TRUE(Args[Sized ? 2 : 1].Pointer);
    EXPECT_EQ(Args[3].Register, x86reg::R9);
    EXPECT_EQ(Args[3].Bytes, 4u);
    EXPECT_EQ(Args[4].EntryStackOffset, 40u);
    EXPECT_EQ(Args[4].Bytes, 8u);
  }
  auto Unbound = [&](const BinaryImage &Image) {
    llvm::LLVMContext Ctx;
    EXPECT_TRUE(run(Image, Ctx, {Text}).FormattedCalls.empty());
  };
  for (const char *Unsupported :
       {"%d %f", "%d %n", "%ls", "%3$d", "%1$d", "%qd", "%d %", "%'i"}) {
    SCOPED_TRACE(Unsupported);
    Unbound(Wrapper(Unsupported));
  }
  BinaryImage Unmapped = Wrapper(Message);
  Unmapped.Sections.clear();
  Unbound(Unmapped);
  BinaryImage Header = Wrapper(Message);
  Header.Sections.back().IsImageHeader = true;
  Unbound(Header);
  BinaryImage Foreign = Wrapper(Message);
  Foreign.Imports.front().Module = "example.dll";
  Unbound(Foreign);
  Unbound(Wrapper(Message, "warnx"));
  BinaryImage Writable = Wrapper(Message);
  Writable.Segments.back().Flags =
      SegmentFlags::Readable | SegmentFlags::Writable;
  Unbound(Writable);
  BinaryImage Truncated = Wrapper(Message);
  Truncated.Segments.back().Data.back() = 'x';
  Unbound(Truncated);
  BinaryImage Patched = Wrapper(Message);
  Patched.BytePatchRanges.emplace_back(Format + Message.size(), 1);
  Unbound(Patched);
  BinaryImage Relocated = Wrapper(Message);
  Relocated.BaseRelocations.push_back({Format - 1, 10}); // DIR64
  Unbound(Relocated);
}

TEST(Win64CallContract, TheRuntimesOwnPrototypeFixesWhatItsSlotReads) {
  // One function calls each import through its slot.  calloc reads RCX and
  // RDX by the C library's arity, _initterm by the Windows C runtime's own
  // prototype, and _lock reads RCX alone as that runtime declares it.
  // __getmainargs reads all four registers and a fifth argument on the
  // stack.  _pipe(fds, size, mode) has no fixed reads: POSIX pipe(fds) is
  // another function.
  const std::vector<const char *> Imports = {"calloc", "_initterm", "_lock",
                                             "__getmainargs", "_pipe"};
  constexpr va_t Caller = Text;
  std::vector<uint8_t> Code(0x48, 0xCC);
  std::vector<std::vector<uint8_t>> Calls;
  for (size_t I = 0; I < Imports.size(); ++I)
    Calls.push_back(throughSlot(Caller + 4 + 6 * I, slot(I)));
  put(Code, Caller, framed(Calls));
  const BinaryImage Img = makeImage(Code, {{Caller, "caller"}}, Imports);
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, {Caller});
  const auto &Reads = Result.CallEntryReadGPRs;
  for (size_t I = 0; I < 2; ++I) {
    SCOPED_TRACE(Imports[I]);
    ASSERT_TRUE(Reads.count(slot(I)));
    EXPECT_EQ(Reads.at(slot(I))[family(x86reg::RCX)], 8u);
    EXPECT_EQ(Reads.at(slot(I))[family(x86reg::RDX)], 8u);
    EXPECT_EQ(Reads.at(slot(I))[family(x86reg::R8)], 0u);
  }
  ASSERT_TRUE(Reads.count(slot(2)));
  EXPECT_EQ(Reads.at(slot(2))[family(x86reg::RCX)], 8u);
  EXPECT_EQ(Reads.at(slot(2))[family(x86reg::RDX)], 0u);
  ASSERT_TRUE(Reads.count(slot(3)));
  EXPECT_EQ(Reads.at(slot(3))[family(x86reg::R9)], 8u);
  // Stack arguments count positions, the registers' included.
  ASSERT_TRUE(Result.CallEntryStackArgs.count(slot(3)));
  EXPECT_EQ(Result.CallEntryStackArgs.at(slot(3)), 5);
  EXPECT_EQ(Result.CallEntryStackArgs.at(slot(0)), 0);
  EXPECT_FALSE(Reads.count(slot(4)));
}

TEST(Win64CallContract, KernelEntryContractsRetainTheirStackArguments) {
  constexpr va_t Stub = Text + 0x80;
  std::vector<uint8_t> Code(0xA0, 0xCC);
  // sub rsp,38h; three DWORD stack arguments; four register arguments.
  std::vector<uint8_t> Caller = {
      0x48, 0x83, 0xEC, 0x38, 0xC7, 0x44, 0x24, 0x20, 23, 0,    0,
      0,    0xC7, 0x44, 0x24, 0x28, 29,   0,    0,    0,  0xC7, 0x44,
      0x24, 0x30, 31,   0,    0,    0,    0x41, 0xB9, 19, 0,    0,
      0,    0x41, 0xB8, 17,   0,    0,    0,    0xBA, 13, 0,    0,
      0,    0xB9, 11,   0,    0,    0,    0xE8};
  const auto Displacement = rel32(Text + Caller.size() + 4, Stub);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
  put(Code, Text, Caller);
  // The entry's own body need not read arguments consumed by its dispatcher.
  put(Code, Stub, {0x4C, 0x8B, 0xD1, 0x31, 0xC0, 0xC3});
  auto Image = makeImage(Code, {{Text, "kernel_call"}}, {});
  Image.Exports.push_back({"ZwDuplicateObject", 1, Stub});
  for (bool DynamicFrame : {false, true}) {
    SCOPED_TRACE(DynamicFrame);
    if (DynamicFrame) {
      // A private stack switch leaves no bounded incoming-slot body summary.
      // The same documented call contract still owns all seven positions.
      auto &TextSegment = Image.Segments.front();
      const uint8_t StubCode[] = {0x48, 0x89, 0xD4, 0x48, 0x8B,
                                  0x44, 0x24, 0x38, 0xC3};
      std::copy(std::begin(StubCode), std::end(StubCode),
                TextSegment.Data.begin() + (Stub - Text));
    }
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_TRUE(Result.CallEntryStackArgs.count(Stub));
        ASSERT_EQ(Result.CallEntryStackArgs.at(Stub), 7);
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
        ASSERT_EQ(Result.MedFuncs.front().CallInfos.front().Args.size(), 7u);
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                          nullptr, &Image));
        } else
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
        const std::string Oracle =
            std::string(LLVM ? "uint64_t" : "int64_t") + R"(
 ZwDuplicateObject(uint64_t a, uint64_t b, uint64_t c,
                           uint64_t d, uint32_t e, uint32_t f, uint32_t g) {
  return a == 11 && b == 13 && c == 17 && d == 19 &&
         e == 23 && f == 29 && g == 31;
}
int main(void) { return kernel_call() != 1; }
)";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(Source + Oracle, {Level});
      }
  }
}

TEST(Win64CallContract, CallersPassWhatAnExportedRoutinesPrototypeDeclares) {
  // The image exports a system call stub that reads only RCX itself: the
  // kernel's dispatcher reads the rest of the five parameters its prototype
  // declares, the fifth from the stack.  It also exports a routine whose
  // body reads R9 past the three parameters its prototype declares, which
  // its summary keeps.
  constexpr va_t Caller = Text, Stub = Text + 0x30, Extra = Text + 0x40;
  std::vector<uint8_t> Code(0x48, 0xCC);
  // sub rsp, 38h; mov qword [rsp+20h], 0; mov r9d, 4; lea r8, [rsp+30h];
  // mov edx, 12; mov rcx, -2; call Stub; add rsp, 38h; ret
  std::vector<uint8_t> CallerCode = {
      0x48, 0x83, 0xEC, 0x38, 0x48, 0xC7, 0x44, 0x24, 0x20, 0x00,
      0x00, 0x00, 0x00, 0x41, 0xB9, 0x04, 0x00, 0x00, 0x00, 0x4C,
      0x8D, 0x44, 0x24, 0x30, 0xBA, 0x0C, 0x00, 0x00, 0x00, 0x48,
      0xC7, 0xC1, 0xFE, 0xFF, 0xFF, 0xFF, 0xE8};
  for (uint8_t B : rel32(Caller + CallerCode.size() + 4, Stub))
    CallerCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x38, 0xC3})
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  // mov r10, rcx; mov eax, 5; ret
  put(Code, Stub, {0x4C, 0x8B, 0xD1, 0xB8, 0x05, 0x00, 0x00, 0x00, 0xC3});
  // mov rax, r9; ret
  put(Code, Extra, {0x4C, 0x89, 0xC8, 0xC3});
  BinaryImage Img = makeImage(Code, {{Caller, "caller"}}, {});
  Img.Exports.push_back({"QueryThing", 1, Stub});
  Img.Exports.push_back({"AllocateThing", 2, Extra});
  class ExportedPrototypes : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Addr) const override {
      if (Addr != Stub && Addr != Extra)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Addr;
      Function.PrototypeLibrary = "windows-user-x64";
      const TypeRef Pointer = NdType::makePtr(NdType::makeVoid());
      if (Addr == Stub) {
        Function.Name = "QueryThing";
        Function.ReturnType = NdType::makeInt(4, true);
        Function.Params = {{"Handle", Pointer},
                           {"Class", NdType::makeInt(4, true)},
                           {"Buffer", Pointer},
                           {"Length", NdType::makeInt(4)},
                           {"Returned", Pointer}};
      } else {
        Function.Name = "AllocateThing";
        Function.ReturnType = Pointer;
        Function.Params = {{"Heap", Pointer},
                           {"Flags", NdType::makeInt(4)},
                           {"Size", NdType::makeInt(8)}};
      }
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Dbg;
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Caller, Extra};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts, &Dbg);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.CallEntryStackArgs.count(Stub));
  EXPECT_EQ(Result.CallEntryStackArgs.at(Stub), 5);
  // Each parameter is read as wide as the prototype declares it, which a
  // caller setting only the low bytes of an argument register fills.
  const auto &Reads = Result.CallEntryReadGPRs;
  ASSERT_TRUE(Reads.count(Stub));
  EXPECT_EQ(Reads.at(Stub)[family(x86reg::RCX)], 8u);
  EXPECT_EQ(Reads.at(Stub)[family(x86reg::RDX)], 4u);
  EXPECT_EQ(Reads.at(Stub)[family(x86reg::R8)], 8u);
  EXPECT_EQ(Reads.at(Stub)[family(x86reg::R9)], 4u);
  ASSERT_TRUE(Reads.count(Extra));
  EXPECT_EQ(Reads.at(Extra)[family(x86reg::RCX)], 8u);
  EXPECT_EQ(Reads.at(Extra)[family(x86reg::RDX)], 4u);
  EXPECT_EQ(Reads.at(Extra)[family(x86reg::R9)], 8u);
}

TEST(Win64CallContract, AGuardedBsrCalleeReadsNoDestinationRegister) {
  // The callee runs `bsr r8, rcx` only where RCX is nonzero, so it always
  // writes R8 and never reads the old value. The run lifts the callee only
  // for its summary, and that body is folded like a published one: its
  // summary reads RCX and not R8, which the caller never sets.
  constexpr va_t Caller = Text, Callee = Text + 0x20;
  std::vector<uint8_t> Code(0x40, 0xCC);
  // sub rsp, 28h; call Callee; add rsp, 28h; ret
  std::vector<uint8_t> CallerCode = {0x48, 0x83, 0xEC, 0x28, 0xE8};
  for (uint8_t B : rel32(Caller + CallerCode.size() + 4, Callee))
    CallerCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x28, 0xC3})
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  // test rcx, rcx; je zero; bsr r8, rcx; mov rax, r8; ret;
  // zero: xor eax, eax; ret
  put(Code, Callee,
      {0x48, 0x85, 0xC9, 0x74, 0x08, 0x4C, 0x0F, 0xBD, 0xC1, 0x4C, 0x89, 0xC0,
       0xC3, 0x31, 0xC0, 0xC3});
  const BinaryImage Img =
      makeImage(Code, {{Caller, "caller"}, {Callee, "highest_bit"}}, {});
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, {Caller});
  const auto &Reads = Result.CallEntryReadGPRs;
  ASSERT_TRUE(Reads.count(Callee));
  EXPECT_EQ(Reads.at(Callee)[family(x86reg::RCX)], 8u);
  EXPECT_EQ(Reads.at(Callee)[family(x86reg::R8)], 0u);
}

TEST(Win64CallContract, DirectByteReaderUsesTheWrittenPartOfTheRegister) {
  constexpr va_t Reader = Text + 0x40;
  const auto Random = throughSlot(Text + 4, Iat);
  std::vector<uint8_t> Prefix = Random;
  Prefix.insert(Prefix.end(), {0xb1, 0xa5, 0xe8}); // mov cl,0xa5; call reader
  const auto Relative = rel32(Text + 4 + Prefix.size() + 4, Reader);
  Prefix.insert(Prefix.end(), Relative.begin(), Relative.end());
  enum class Read { UnsignedByte, SignedByte, Whole };
  for (auto Mode : {Read::UnsignedByte, Read::SignedByte, Read::Whole}) {
    const bool Whole = Mode == Read::Whole;
    std::vector<uint8_t> Code(0x48, 0xcc);
    put(Code, Text, framed({Prefix}));
    if (Whole)
      put(Code, Reader, {0x48, 0x89, 0xc8, 0xc3}); // mov rax,rcx; ret
    else if (Mode == Read::SignedByte)
      put(Code, Reader, {0x0f, 0xbe, 0xc1, 0xc3}); // movsx eax,cl; ret
    else
      put(Code, Reader, {0x0f, 0xb6, 0xc1, 0xc3}); // movzx eax,cl; ret
    const auto Image =
        makeImage(Code, {{Text, "caller"}, {Reader, "reader"}}, {"rand"});
    for (bool Selected : {false, true})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(testing::Message() << static_cast<int>(Mode) << ':'
                                        << Selected << ':' << LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.SourceProjection = true;
        Options.LiftMode = LLVM;
        Options.OnlyFunctionEntries = {Text};
        if (Selected)
          Options.OnlyFunctionEntries.insert(Reader);
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        if (Selected && !LLVM && !Whole) {
          const auto It =
              llvm::find_if(Result.HighFuncs, [](const HighFunc &F) {
                return F.Name == "reader";
              });
          ASSERT_NE(It, Result.HighFuncs.end());
          ASSERT_EQ(It->Params.size(), 1u);
          ASSERT_TRUE(It->Params.front().Type);
          EXPECT_EQ(It->Params.front().Type->Size, 1u);
          EXPECT_FALSE(It->Params.front().Type->IsSigned);
        }
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions)
                 : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
        EXPECT_EQ(Source.find("__builtin_trap()") != std::string::npos, Whole)
            << Source;
        if (Selected && !Whole) {
          const std::string Expected =
              Mode == Read::SignedByte ? "0xffffffa5u" : "0xa5u";
          source_call_execution_test::compileAndRun(
              Source + "\nint main(void) { return (uint32_t)reader(0xa5) != " +
                  Expected + "; }\n",
              {"-O2"});
        }
      }
  }
}

TEST(Win64CallContract, SelectedAndPreparedSummariesReadTheCompleteChain) {
  // caller -> f1 -> ... -> fN, each passing its argument registers on, and
  // fN reads R9. A selected run must reach that read without prior warming,
  // through a chain deeper than the former four-call cutoff.
  constexpr size_t Chain = 17;
  constexpr va_t Stride = 0x20;
  std::vector<uint8_t> Code((Chain + 1) * Stride, 0xCC);
  std::vector<std::pair<va_t, const char *>> Functions;
  std::vector<std::string> Names;
  Names.reserve(Chain + 1);
  for (size_t I = 0; I <= Chain; ++I) {
    const va_t At = Text + I * Stride;
    Names.push_back("chain_" + std::to_string(I));
    Functions.emplace_back(At, Names.back().c_str());
    if (I == Chain) {
      // mov rax, r9; ret
      put(Code, At, {0x4C, 0x89, 0xC8, 0xC3});
      break;
    }
    // sub rsp, 28h; call next; add rsp, 28h; ret
    std::vector<uint8_t> Call = {0xE8};
    for (uint8_t B : rel32(At + 9, At + Stride))
      Call.push_back(B);
    put(Code, At, framed({Call}));
  }
  const BinaryImage Img = makeImage(Code, Functions, {});
  const va_t First = Text + Stride, Last = Text + Chain * Stride;
  llvm::LLVMContext Ctx;
  PipelineAnalysisCache Cache;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Text};
  Opts.AnalysisCache = &Cache;
  const PipelineResult Closure = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Closure.Success) << Closure.Error;
  ASSERT_TRUE(Closure.CallEntryReadGPRs.count(Last));
  ASSERT_TRUE(Closure.CallEntryReadGPRs.count(First));
  EXPECT_EQ(Closure.CallEntryReadGPRs.at(First)[family(x86reg::R9)], 8u);
  ASSERT_TRUE(Pipeline().prepareCallSummaries(Img, Opts, nullptr));
  const PipelineResult Prepared = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Prepared.Success) << Prepared.Error;
  PipelineOptions WholeOpts;
  WholeOpts.EmitDumpOutput = false;
  const PipelineResult Whole = Pipeline().run(Img, Ctx, WholeOpts);
  ASSERT_TRUE(Whole.Success) << Whole.Error;
  for (size_t I = 1; I <= Chain; ++I) {
    const va_t Entry = Text + I * Stride;
    SCOPED_TRACE(Names[I]);
    ASSERT_TRUE(Prepared.CallEntryReadGPRs.count(Entry));
    ASSERT_TRUE(Whole.CallEntryReadGPRs.count(Entry));
    EXPECT_EQ(Prepared.CallEntryReadGPRs.at(Entry)[family(x86reg::R9)], 8u);
    EXPECT_EQ(Prepared.CallEntryReadGPRs.at(Entry),
              Whole.CallEntryReadGPRs.at(Entry));
    EXPECT_EQ(Prepared.CallMayWriteGPRs.at(Entry),
              Whole.CallMayWriteGPRs.at(Entry));
    EXPECT_EQ(Closure.CallEntryReadGPRs.at(Entry),
              Whole.CallEntryReadGPRs.at(Entry));
    EXPECT_EQ(Closure.CallMayWriteGPRs.at(Entry),
              Whole.CallMayWriteGPRs.at(Entry));
    ASSERT_TRUE(Closure.CallBodyMayWriteGPRs.contains(Entry));
    EXPECT_EQ(Closure.CallBodyMayWriteGPRs.at(Entry), 0xFFFF0011u);
    EXPECT_EQ(Prepared.CallBodyMayWriteGPRs.at(Entry),
              Closure.CallBodyMayWriteGPRs.at(Entry));
    EXPECT_EQ(Whole.CallBodyMayWriteGPRs.at(Entry),
              Closure.CallBodyMayWriteGPRs.at(Entry));
  }
}

TEST(Win64CallContract, AnOutgoingArgumentMayReuseAnAddressTakenLocal) {
  constexpr va_t Initialize = Text + 0x80, Consume = Text + 0xA0;
  std::vector<uint8_t> Code(0xC0, 0xCC);
  // sub rsp,38h; lea rcx,[rsp+20h]; call initialize_local
  std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x38, 0x48,
                                 0x8D, 0x4C, 0x24, 0x20, 0xE8};
  auto Displacement = rel32(Text + Caller.size() + 4, Initialize);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  // The same slot now supplies the fifth argument, with a new value.
  // mov qword [rsp+20h],23; mov r9d,19; mov r8d,17; mov edx,13;
  // mov ecx,11; call consume_values; add rsp,38h; ret
  Caller.insert(Caller.end(),
                {0x48, 0xC7, 0x44, 0x24, 0x20, 23,   0,  0, 0, 0x41, 0xB9,
                 19,   0,    0,    0,    0x41, 0xB8, 17, 0, 0, 0,    0xBA,
                 13,   0,    0,    0,    0xB9, 11,   0,  0, 0, 0xE8});
  Displacement = rel32(Text + Caller.size() + 4, Consume);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x38, 0xC3});
  put(Code, Text, Caller);
  put(Code, Initialize, {0x48, 0xC7, 0x01, 37, 0, 0, 0, 0x31, 0xC0, 0xC3});
  // Only the fifth parameter is read by this body; its prototype fixes
  // all five positions, including the four registers.
  put(Code, Consume, {0x48, 0x8B, 0x44, 0x24, 0x28, 0xC3});
  BinaryImage Image = makeImage(Code, {{Text, "reuse_outgoing_slot"}}, {});
  Image.Exports.push_back({"initialize_local", 1, Initialize});
  Image.Exports.push_back({"consume_values", 2, Consume});
  class Prototypes : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Initialize && Address != Consume)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.PrototypeLibrary = "windows-user-x64";
      const TypeRef Integer = NdType::makeInt(8, false);
      if (Address == Initialize) {
        Function.Name = "initialize_local";
        Function.ReturnType = Integer;
        Function.Params = {{"slot", Integer}};
      } else {
        Function.Name = "consume_values";
        Function.ReturnType = Integer;
        Function.Params = {{"a", Integer},
                           {"b", Integer},
                           {"c", Integer},
                           {"d", Integer},
                           {"e", Integer}};
      }
      return Function;
    }
  } Debug;
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_TRUE(Result.CallEntryStackArgs.count(Consume));
      ASSERT_EQ(Result.CallEntryStackArgs.at(Consume), 5);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                        &Debug, &Image));
      } else
        ASSERT_TRUE(
            HighCEmitter().emit(Result.HighFuncs, Output, COptions, &Debug));
      const std::string Oracle = R"(
static unsigned initialized;
uint64_t initialize_local(uint64_t slot) {
  *(uint64_t *)(uintptr_t)slot = 37;
  ++initialized;
  return 0;
}
uint64_t consume_values(uint64_t a, uint64_t b, uint64_t c,
                        uint64_t d, uint64_t e) {
  return a == 11 && b == 13 && c == 17 && d == 19 && e == 23;
}
int main(void) { return reuse_outgoing_slot() != 1 || initialized != 1; }
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(Win64CallContract, TheStartupsKernel32CallsReadWhatTheyDeclare) {
  // MSVC's startup code calls these through their slots.  IsDebuggerPresent
  // takes no argument, GetModuleHandleW one, and RtlVirtualUnwind four in
  // registers and four on the stack.
  const std::vector<const char *> Imports = {
      "IsDebuggerPresent", "GetModuleHandleW", "RtlVirtualUnwind"};
  constexpr va_t Caller = Text;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<std::vector<uint8_t>> Calls;
  for (size_t I = 0; I < Imports.size(); ++I)
    Calls.push_back(throughSlot(Caller + 4 + 6 * I, slot(I)));
  put(Code, Caller, framed(Calls));
  const BinaryImage Img = makeImage(Code, {{Caller, "caller"}}, Imports);
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, {Caller});
  const auto &Reads = Result.CallEntryReadGPRs;
  if (Reads.count(slot(0)))
    for (unsigned Bytes : Reads.at(slot(0)))
      EXPECT_EQ(Bytes, 0u);
  ASSERT_TRUE(Reads.count(slot(1)));
  EXPECT_EQ(Reads.at(slot(1))[family(x86reg::RCX)], 8u);
  EXPECT_EQ(Reads.at(slot(1))[family(x86reg::RDX)], 0u);
  ASSERT_TRUE(Reads.count(slot(2)));
  EXPECT_EQ(Reads.at(slot(2))[family(x86reg::R9)], 8u);
  ASSERT_TRUE(Result.CallEntryStackArgs.count(slot(2)));
  EXPECT_EQ(Result.CallEntryStackArgs.at(slot(2)), 8);
  const std::string Source = body(liftEntries(Img, {Caller}), "caller");
  EXPECT_NE(Source.find("IsDebuggerPresent();"), std::string::npos) << Source;
}

TEST(Win64CallContract, ACallNamesTheFunctionNotItsObjectsSection) {
  // MinGW links each object's code with the section's own symbol where the
  // object's first function starts: `.text` comes first in the symbol table,
  // then _setargv.  A call from a function decompiled alone names _setargv,
  // as the function decompiled alone is named.
  constexpr va_t Caller = Text;
  constexpr va_t Callee = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> Call = {0xE8}; // call rel32
  for (uint8_t B : rel32(Caller + 9, Callee))
    Call.push_back(B);
  put(Code, Caller, framed({Call}));
  put(Code, Callee, {0x31, 0xC0, 0xC3}); // xor eax, eax; ret
  BinaryImage Img = makeImage(Code, {{Caller, "caller"}}, {"calloc"});
  Symbol Section;
  Section.Name = ".text";
  Section.Addr = Callee;
  Img.Symbols.push_back(std::move(Section));
  Symbol Function;
  Function.Name = "_setargv";
  Function.Addr = Callee;
  Function.IsFunc = true;
  Img.Symbols.push_back(std::move(Function));
  ASSERT_EQ(Img.getFunctionNameAt(Callee), "_setargv");
  const std::string Source = body(liftEntries(Img, {Caller}), "caller");
  EXPECT_NE(Source.find("_setargv("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("text("), std::string::npos) << Source;
}

TEST(Win64CallContract, ADataImportReadsAsItsSlot) {
  // MinGW reads msvcrt's _commode through `.refptr.__imp__commode`, a
  // pointer to the import's slot in read-only data; MSVC reads the slot
  // itself.  Both read the address the loader binds to the slot.
  constexpr va_t Refptr = 0x140004000;
  constexpr va_t ViaRefptr = Text;
  constexpr va_t Direct = Text + 0x20;
  std::vector<uint8_t> Code(0x40, 0xCC);
  std::vector<uint8_t> Indirect = {0x48, 0x8B, 0x05}; // mov rax, [rip + Refptr]
  for (uint8_t B : rel32(ViaRefptr + 7, Refptr))
    Indirect.push_back(B);
  for (uint8_t B : {0x48, 0x8B, 0x00, 0xC3}) // mov rax, [rax]; ret
    Indirect.push_back(B);
  put(Code, ViaRefptr, Indirect);
  std::vector<uint8_t> Slot = {0x48, 0x8B, 0x05}; // mov rax, [rip + slot]
  for (uint8_t B : rel32(Direct + 7, slot(0)))
    Slot.push_back(B);
  Slot.push_back(0xC3); // ret
  put(Code, Direct, Slot);
  BinaryImage Img = makeImage(
      Code, {{ViaRefptr, "p_commode"}, {Direct, "read_commode"}}, {"_commode"});
  Segment Rdata;
  Rdata.Name = ".rdata";
  Rdata.VA = Refptr;
  Rdata.Size = Rdata.FileSz = 8;
  Rdata.Flags = SegmentFlags::Readable;
  const va_t SlotVA = slot(0);
  Rdata.Data.resize(8);
  std::memcpy(Rdata.Data.data(), &SlotVA, sizeof(SlotVA));
  Img.Segments.push_back(std::move(Rdata));
  const std::string Source = liftEntries(Img, {ViaRefptr, Direct});
  EXPECT_NE(Source.find("extern void *__imp__commode;"), std::string::npos)
      << Source;
  for (const char *Name : {"p_commode", "read_commode"}) {
    SCOPED_TRACE(Name);
    const std::string Body = body(Source, Name);
    EXPECT_NE(Body.find("__imp__commode;"), std::string::npos) << Source;
    EXPECT_EQ(Body.find("0x140003000"), std::string::npos) << Source;
  }
  EXPECT_EQ(Source.find("refptr"), std::string::npos) << Source;
}

TEST(Win64CallContract, PreparedImageNamesNameEveryDataSlotAsTheImageDoes) {
  // Three data imports read through their slots: one with a label and two
  // `__imp_` symbols at its slot (the first names it), one whose `__imp_`
  // name a symbol elsewhere holds (it keeps no slot identifier), and one the
  // format's prefix and its name alone name.  An emitter that prepared the
  // image's names writes what one reading the image writes.
  constexpr va_t First = Text, Second = Text + 0x20, Third = Text + 0x40;
  std::vector<uint8_t> Code(0x60, 0xCC);
  for (auto [At, Index] :
       {std::pair{First, size_t{0}}, std::pair{Second, size_t{1}},
        std::pair{Third, size_t{2}}}) {
    std::vector<uint8_t> Read = {0x48, 0x8B, 0x05}; // mov rax, [rip + slot]
    for (uint8_t B : rel32(At + 7, slot(Index)))
      Read.push_back(B);
    Read.push_back(0xC3); // ret
    put(Code, At, Read);
  }
  BinaryImage Img = makeImage(Code,
                              {{First, "read_commode"},
                               {Second, "read_fmode"},
                               {Third, "read_environ"}},
                              {"_commode", "_fmode", "_environ"});
  for (auto [Name, Address] : {std::pair{"commode_cell", slot(0)},
                               std::pair{"__imp_commode_first", slot(0)},
                               std::pair{"__imp_commode_second", slot(0)},
                               std::pair{"__imp__fmode", Text + 0x58}}) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Address;
    Img.Symbols.push_back(std::move(Sym));
  }
  llvm::LLVMContext Ctx;
  const PipelineResult Result = run(Img, Ctx, {First, Second, Third});
  const auto Emit = [&](HighCEmitter &Emitter) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Img.Arch;
    Options.Format = Img.Format;
    Options.Image = &Img;
    EXPECT_TRUE(Emitter.emit(Result.HighFuncs, OS, Options));
    return Source;
  };
  HighCEmitter Plain;
  HighCEmitter Prepared;
  Prepared.prepareImageFunctionNames(Img);
  const std::string Source = Emit(Prepared);
  EXPECT_EQ(Source, Emit(Plain));
  EXPECT_NE(body(Source, "read_commode").find("__imp_commode_first"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("__imp_commode_second"), std::string::npos) << Source;
  EXPECT_EQ(body(Source, "read_fmode").find("__imp__fmode"), std::string::npos)
      << Source;
  EXPECT_NE(body(Source, "read_environ").find("__imp__environ"),
            std::string::npos)
      << Source;
}

TEST(Win64CallContract, AFloatArgumentTakesItsSlotsVectorRegister) {
  // scale(x, n) = x * n reads x in xmm0, the first slot's vector register,
  // and n in edx, the second slot's integer one. twice(x) = x + x;
  // quadruple(x) doubles twice(x), passing x on in xmm0.
  constexpr va_t Scale = Text, Twice = Text + 0x10, Quadruple = Text + 0x20;
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, Scale,
      {0xF3, 0x0F, 0x2A, 0xCA, // cvtsi2ss xmm1, edx
       0xF3, 0x0F, 0x59, 0xC1, // mulss xmm0, xmm1
       0xC3});                 // ret
  put(Code, Twice,
      {0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
       0xC3});                 // ret
  std::vector<uint8_t> QuadrupleCode = {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
                                        0xE8};                  // call twice
  for (uint8_t B : rel32(Quadruple + 9, Twice))
    QuadrupleCode.push_back(B);
  for (uint8_t B : {0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
                    0x48, 0x83, 0xC4, 0x28, // add rsp, 28h
                    0xC3})                  // ret
    QuadrupleCode.push_back(B);
  put(Code, Quadruple, QuadrupleCode);
  const BinaryImage Img = makeImage(
      Code, {{Scale, "scale"}, {Twice, "twice"}, {Quadruple, "quadruple"}}, {});
  const std::string Source = liftEntries(Img, {Scale, Twice, Quadruple});
  EXPECT_NE(Source.find("float scale(float arg0, int32_t arg1)"),
            std::string::npos)
      << Source;
  const std::string Body = body(Source, "quadruple");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("double quadruple(double arg0)"), std::string::npos)
      << Body;
  EXPECT_NE(Body.find("twice(arg0)"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
}

TEST(Win64CallContract, AFloatArgumentReachesItsImportsSlot) {
  // sin_twice(x) = sin(x + x) through the import's slot: sin's double
  // parameter takes the first slot's vector register.
  constexpr va_t SinTwice = Text;
  std::vector<uint8_t> Code(0x20, 0xCC);
  std::vector<uint8_t> SinTwiceCode = {0x48, 0x83, 0xEC, 0x28,  // sub rsp, 28h
                                       0xF2, 0x0F, 0x58, 0xC0}; // addsd
  for (uint8_t B : throughSlot(SinTwice + 8, slot(0)))
    SinTwiceCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x28, // add rsp, 28h
                    0xC3})                  // ret
    SinTwiceCode.push_back(B);
  put(Code, SinTwice, SinTwiceCode);
  const BinaryImage Img = makeImage(Code, {{SinTwice, "sin_twice"}}, {"sin"});
  const std::string Body = body(liftEntries(Img, {SinTwice}), "sin_twice");
  ASSERT_FALSE(Body.empty());
  EXPECT_NE(Body.find("double sin_twice(double arg0)"), std::string::npos)
      << Body;
  // sin_twice neither reads nor sets the floating environment, and sin is
  // not one of its routines, so the source view reads ADD as C's addition.
  EXPECT_NE(Body.find("return sin(arg0 + arg0);"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("neverd_x86_fp_"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
}

void checkPointerQualifiers(bool Local) {
  auto Image = makeImage(throughSlot(Text, Iat, true),
                         {{Text, "forward_qualified"}}, {"fixture_qualified"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "fixture_qualified", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool Nested : {false, true})
    for (unsigned Record : {0u, 1u, 2u})
      for (bool VoidResult : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(Nested);
          SCOPED_TRACE(Record);
          SCOPED_TRACE(VoidResult);
          SCOPED_TRACE(LLVM);
          windows_qualified_test::Header Debug;
          Debug.Local = Local;
          Debug.Slot = Iat;
          Debug.Nested = Nested;
          Debug.Record = Record;
          Debug.Union = Record == 2;
          Debug.VoidResult = VoidResult;
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.LiftMode = LLVM;
          Options.SourceProjection = LLVM;
          Options.OnlyFunctionEntries = {Text};
          auto Result = Pipeline().run(Image, Context, Options, &Debug);
          ASSERT_TRUE(Result.Success) << Result.Error;
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          COptions.RecordDefinitions = [&](const std::vector<TypeRef> &Types) {
            CRecordDefinitions Definitions;
            for (const TypeRef &Requested : Types) {
              const bool Pointer = Requested->Kind == NdTypeKind::Ptr;
              const auto &Type = Pointer ? Requested->Pointee : Requested;
              if (!Type || Type->SourceName != "fixture_record")
                continue;
              Definitions.Tags["fixture_record"] = Debug.Union;
              // Pointer-only declarations need the tag, not a record body.
              // The independent provider below owns the complete definition.
            }
            return Definitions;
          };
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                            &Debug, &Image));
          } else {
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
          }
          // Independent C definitions require the same qualifiers, including
          // those behind a pointer and on an opaque record's returned pointer.
          const std::string Element = Debug.element();
          const std::string Value =
              Record ? (Nested ? "(*input)->value" : "input->value")
                     : (Nested ? "**input" : "*input");
          const std::string Definition =
              std::string("\n") + (Debug.Union ? "union" : "struct") +
              " fixture_record { uint16_t value; };\n" +
              (VoidResult ? "void " : "const " + Element + " *") +
              "fixture_qualified(const " + Element +
              (Nested ? " *const *input" : " *input") +
              ", volatile uint32_t *output) {\n"
              "  if (*output != 41) __builtin_trap();\n"
              "  if (" +
              Value +
              " != 0x1234) __builtin_trap();\n"
              "  *output = 42;" +
              (VoidResult ? ""
                          : std::string(" return ") +
                                (Nested ? "*input" : "input") + ";") +
              "\n}\nint main(void) {\n  " + Element +
              " value = {0x1234};\n  const " + Element +
              " *input = &value;\n  uint32_t output = 41;\n"
              "  " +
              (VoidResult ? "" : "uintptr_t result = ") +
              "forward_qualified((void*)" + (Nested ? "&input" : "input") +
              ", &output);\n"
              "  return " +
              (VoidResult ? "" : "result != (uintptr_t)&value || ") +
              "output != 42;\n}\n";
          source_call_execution_test::compileAndRun(Source + Definition);
          if (::testing::Test::HasFailure())
            return;
        }
}

TEST(Win64CallContract,
     HeaderPointerQualifiersAgreeWithIndependentDefinitions) {
  checkPointerQualifiers(false);
}

TEST(Win64CallContract, LocalPointerQualifiersAgreeWithIndependentDefinitions) {
  checkPointerQualifiers(true);
}

TEST(Win64CallContract, MixedHeaderScalarsKeepRegistersAndStackArguments) {
  windows_mixed_scalar_test::Header Debug(Iat);
  std::vector<uint8_t> Code = {
      0x48, 0x83, 0xec, 0x38, // sub rsp, 38h
      0xb9, 7,    0,    0,    0,    0xba, 9, 0, 0,    0,
      0x48, 0xb8, 0,    0,    0,    0,    0, 0, 4,    0x40, // 2.5
      0x66, 0x48, 0x0f, 0x6e, 0xd0,                         // movq xmm2, rax
      0x48, 0xb8, 0,    0,    0,    0,    0, 0, 0x1a, 0xc0, // -6.5
      0x66, 0x48, 0x0f, 0x6e, 0xd8,                         // movq xmm3, rax
      0xc7, 0x44, 0x24, 0x20, 11,   0,    0, 0, 0x48, 0xc7,
      0x44, 0x24, 0x28, 0x34, 0x12, 0,    0};
  const auto Call = throughSlot(Text + Code.size(), Iat);
  Code.insert(Code.end(), Call.begin(), Call.end());
  Code.insert(Code.end(), {0x48, 0x83, 0xc4, 0x38, 0xc3});
  auto Image = makeImage(Code, {{Text, "mixed_wrapper"}}, {"fixture_mixed"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "fixture_mixed", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    for (const auto &Function : Result.MedFuncs)
      for (const auto &Block : Function.Blocks)
        for (const auto &Op : Block.Ops) {
          if (!Op.ScalarCallSignature)
            continue;
          ASSERT_TRUE(boundFloatingCallArguments(Op, Image.Arch, Image.Format));
          MedOp Broken = Op;
          auto Wrong =
              std::make_shared<FloatingCallArguments>(*Op.ScalarCallSignature);
          Wrong->Scalars.back().StackOffset += 8;
          Broken.ScalarCallSignature = Wrong;
          EXPECT_FALSE(
              boundFloatingCallArguments(Broken, Image.Arch, Image.Format));
          Broken = Op;
          Broken.Output.RegOff = x86reg::RAX;
          EXPECT_FALSE(
              boundFloatingCallArguments(Broken, Image.Arch, Image.Format));
          Broken = Op;
          Broken.CalleeVariadicFrom = 1;
          EXPECT_FALSE(
              boundFloatingCallArguments(Broken, Image.Arch, Image.Format));
          Broken = Op;
          Broken.Inputs[3].Size = 4;
          EXPECT_FALSE(
              boundFloatingCallArguments(Broken, Image.Arch, Image.Format));
        }
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(
        LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                   &Image)
             : HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
    source_call_execution_test::compileAndRun(
        Source + windows_mixed_scalar_test::Provider + R"(
int main(void) {
  __auto_type output = mixed_wrapper();
  double result;
  __builtin_memcpy(&result, &output, sizeof(result));
  return result != 42.25;
}
)");
  }
}

TEST(Win64CallContract, AVoidSourceReturnDoesNotEraseAnObservedCallResult) {
  windows_qualified_test::Header Debug;
  Debug.VoidResult = true;
  llvm::LLVMContext Context;
  llvm::Module Module("observed-void-result", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> Builder(Context);
  auto *Type = llvm::FunctionType::get(
      Builder.getInt64Ty(), {Builder.getInt64Ty(), Builder.getInt64Ty()},
      false);
  auto *Callee = llvm::Function::Create(
      Type, llvm::GlobalValue::ExternalLinkage, "fixture_qualified", Module);
  auto *Wrapper = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt64Ty(), false),
      llvm::GlobalValue::ExternalLinkage, "observe_result", Module);
  llvm_value_provenance::markReturnsNoValue(*Wrapper);
  auto *Observed = new llvm::GlobalVariable(Module, Builder.getInt64Ty(), false,
                                            llvm::GlobalValue::ExternalLinkage,
                                            Builder.getInt64(0), "observed");
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Wrapper));
  auto *Call =
      Builder.CreateCall(Callee, {Builder.getInt64(17), Builder.getInt64(25)});
  Builder.CreateStore(Call, Observed)->setVolatile(true);
  Builder.CreateRet(Call);
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, Options, &Debug));
  // This machine code observes the call result despite the proposed void
  // prototype. Keep the machine declaration and the store; only the wrapper's
  // own return is unobserved. An independent provider makes that visible.
  source_call_execution_test::compileAndRun(Source + R"(
uint64_t fixture_qualified(uint64_t input, uint64_t output) { return input + output; }
int main(void) { observe_result(); return observed != 42; }
)");
}

TEST(CallExitRegisters, DiscardedReturnsDoNotKeepUnknownDefinitionsAlive) {
  for (unsigned ReturnKind = 0; ReturnKind != 3; ++ReturnKind)
    for (bool ObserveUnknown : {false, true})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(ReturnKind);
        SCOPED_TRACE(ObserveUnknown);
        SCOPED_TRACE(LLVM);
        const bool Void = ReturnKind != 2;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        if (LLVM) {
          llvm::LLVMContext Context;
          llvm::Module Module("discarded-phi-return", Context);
          Module.setDataLayout("e-p:64:64");
          llvm::IRBuilder<> B(Context);
          auto *Result = ReturnKind == 1 ? B.getVoidTy() : B.getInt32Ty();
          auto *F = llvm::Function::Create(
              llvm::FunctionType::get(Result, {B.getInt32Ty(), B.getPtrTy()},
                                      false),
              llvm::GlobalValue::ExternalLinkage, "discarded_phi", Module);
          if (ReturnKind == 0)
            llvm_value_provenance::markReturnsNoValue(*F);
          auto *Entry = llvm::BasicBlock::Create(Context, "entry", F);
          auto *Known = llvm::BasicBlock::Create(Context, "known", F);
          auto *Missing = llvm::BasicBlock::Create(Context, "missing", F);
          auto *Join = llvm::BasicBlock::Create(Context, "join", F);
          B.SetInsertPoint(Entry);
          B.CreateCondBr(B.CreateICmpNE(F->getArg(0), B.getInt32(0)), Known,
                         Missing);
          B.SetInsertPoint(Known);
          B.CreateStore(B.getInt32(37), F->getArg(1));
          B.CreateBr(Join);
          B.SetInsertPoint(Missing);
          auto *Unknown = llvm_source_unknown::create(B, B.getInt32Ty());
          B.CreateBr(Join);
          B.SetInsertPoint(Join);
          auto *Value = B.CreatePHI(B.getInt32Ty(), 2, "value");
          Value->addIncoming(B.getInt32(37), Known);
          Value->addIncoming(Unknown, Missing);
          if (ObserveUnknown)
            B.CreateStore(Value, F->getArg(1));
          if (ReturnKind == 1)
            B.CreateRetVoid();
          else
            B.CreateRet(Value);
          ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
          ASSERT_TRUE(LLVMCEmitter().emit(Module, Output));
        } else {
          const auto Integer = NdType::makeInt(4, false);
          const auto Pointer = NdType::makePtr(Integer);
          HighFunc F;
          F.Name = "discarded_phi";
          F.Entry = Text;
          F.ReturnType = ReturnKind == 1 ? NdType::makeVoid() : Integer;
          F.ReturnsNoValue = ReturnKind == 0;
          F.Params = {{"arg0", Integer}, {"arg1", Pointer}};
          MedVar Value;
          Value.Kind = MedVar::Temp;
          Value.Id = 1;
          Value.Size = 4;
          Value.TheArch = Arch::X64;
          MedVar Mode = Value;
          Mode.Kind = MedVar::Param;
          Mode.Id = 0;
          MedVar Address = Mode;
          Address.Id = 1;
          Address.Size = 8;
          auto Assign = [&](ExprPtr Expression) {
            HighStmt S;
            S.Kind = StmtKind::Assign;
            S.Dst = HighExpr::makeVar(Value, Integer);
            S.Val = std::move(Expression);
            S.IsPhiCopy = true;
            return S;
          };
          HighStmt Store;
          Store.Kind = StmtKind::Store;
          Store.StoreAddr = HighExpr::makeVar(Address, Pointer);
          Store.StoreVal = HighExpr::makeVar(Value, Integer);
          HighStmt Go;
          Go.Kind = StmtKind::Goto;
          Go.GotoTarget = Text + 0x40;
          HighStmt Branch;
          Branch.Kind = StmtKind::IfElse;
          Branch.Cond = HighExpr::makeVar(Mode, Integer);
          Branch.Body = {Assign(HighExpr::makeConst(37, 4)), Store, Go};
          Branch.ElseBody = {Assign(HighExpr::makeUndef(4)), Go};
          F.Body.push_back(Branch);
          if (ObserveUnknown) {
            Store.Addr = Go.GotoTarget;
            F.Body.push_back(Store);
          }
          HighStmt Return;
          Return.Kind = StmtKind::Return;
          Return.Addr = ObserveUnknown ? Go.GotoTarget + 1 : Go.GotoTarget;
          Return.RetVal = HighExpr::makeVar(Value, Integer);
          F.Body.push_back(Return);
          ASSERT_TRUE(HighCEmitter().emit({F}, Output));
        }
        EXPECT_EQ(Source.find("__builtin_trap") == std::string::npos,
                  Void && !ObserveUnknown)
            << Source;
        const std::string Guard = R"(
static unsigned unavailable_count;
static void observe_unavailable(void) { ++unavailable_count; }
#define __builtin_trap() observe_unavailable()
)";
        const std::string Oracle =
            "int main(void) {\n"
            "  uint32_t output = 99;\n"
            "  discarded_phi(1, &output);\n"
            "  if (output != 37 || unavailable_count) return 1;\n"
            "  output = 99;\n"
            "  discarded_phi(0, &output);\n"
            "  return output != " +
            std::to_string(ObserveUnknown ? 0 : 99) +
            " || unavailable_count != " +
            std::to_string(unsigned(ObserveUnknown) + unsigned(!Void)) +
            ";\n}\n";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Guard + Source + Oracle,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
}

TEST(Win64CallContract, UnobservedVoidCallResultsDoNotKeepLoopCopiesAlive) {
  constexpr va_t Release = Text + 0x80;
  std::vector<uint8_t> Code(0xA0, 0xCC);
  // Save RBX/RDI and visit two pointers. A null pointer skips the void
  // call, joining its unused result register with the previous iteration.
  std::vector<uint8_t> Caller = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xBF, 0x02, 0,
                                 0,    0,    0x48, 0x8B, 0x0B, 0x48, 0x85, 0xC9,
                                 0x74, 0x09, 0x48, 0x83, 0xC1, 0x20, 0xE8};
  const auto Displacement = rel32(Text + Caller.size() + 4, Release);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  Caller.insert(Caller.end(), {0x48, 0x83, 0xC3, 0x08, 0x48, 0x83, 0xEF,
                               0x01, 0x75, 0xE5, 0x48, 0x8B, 0x5C, 0x24,
                               0x30, 0x48, 0x83, 0xC4, 0x20, 0x5F, 0xC3});
  put(Code, Text, Caller);
  // A void routine can leave a computed scratch value in RAX.
  put(Code, Release, {0x48, 0x89, 0xC8, 0x48, 0xFF, 0x09, 0xC3});
  BinaryImage Image = makeImage(Code, {{Text, "release_pair"}}, {});
  Image.Exports.push_back({"release_item", 1, Release});
  class Prototypes : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Release)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "release_item";
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"object", NdType::makePtr(NdType::makeVoid())}};
      Function.PrototypeLibrary = "windows-kernel-x64";
      Function.PrototypeFromHeader = true;
      return Function;
    }
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      return Name == "release_item" ? resolveFunction(Release) : std::nullopt;
    }
  } Debug;
  for (bool LLVM : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(NoOpt);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.NoOpt = NoOpt;
      auto Result = Pipeline().run(Image, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                        &Debug, &Image));
      } else
        ASSERT_TRUE(
            HighCEmitter().emit(Result.HighFuncs, Output, COptions, &Debug));
      EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
      const std::string Oracle = R"(
static unsigned released;
void release_item(void *object) { --*(uint64_t *)object; ++released; }
int main(void) {
  for (unsigned mask = 0; mask != 4; ++mask) {
    struct { uint8_t padding[32]; uint64_t count; } a = {{0}, 3}, b = {{0}, 5};
    uintptr_t pair[2] = {mask & 1 ? (uintptr_t)&a : 0,
                         mask & 2 ? (uintptr_t)&b : 0};
    released = 0;
    release_pair((uintptr_t)pair);
    if (a.count != 3 - (mask & 1) || b.count != 5 - ((mask >> 1) & 1) ||
        released != (mask & 1) + ((mask >> 1) & 1))
      return 1;
  }
  return 0;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(Win64CallContract, HeaderVoidReturnFactsAreSourceOnly) {
  auto Image = makeImage(throughSlot(Text, Iat, true),
                         {{Text, "forward_qualified"}}, {"fixture_qualified"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "fixture_qualified", 0,
                                            ImportStorageEvidence::LoaderBind));
  windows_qualified_test::Header Debug;
  Debug.Slot = Iat;
  Debug.VoidResult = true;
  for (bool Source : {false, true}) {
    SCOPED_TRACE(Source);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = true;
    Options.SourceProjection = Source;
    Options.OnlyFunctionEntries = {Text};
    auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, Source);
    ASSERT_TRUE(Result.LlvmModule);
    auto *Function = Result.LlvmModule->getFunction("forward_qualified");
    ASSERT_NE(Function, nullptr);
    EXPECT_TRUE(Function->getReturnType()->isIntegerTy());
  }
}

TEST(Win64CallContract, HeaderVariadicPrefixKeepsEveryProvenTailArgument) {
  windows_variadic_test::Header Debug;
  Debug.Slot = Iat;
  for (unsigned Tail : {0u, 1u, 3u}) {
    // RCX passes through untouched; only the count and variadic values are set.
    std::vector<uint8_t> Setup = {0xBA, static_cast<uint8_t>(Tail), 0, 0, 0};
    if (Tail >= 1)
      Setup.insert(Setup.end(), {0x41, 0xB8, 11, 0, 0, 0});
    if (Tail >= 3) {
      Setup.insert(Setup.end(), {0x41, 0xB9, 22, 0, 0, 0});
      Setup.insert(Setup.end(), {0xC7, 0x44, 0x24, 0x20, 33, 0, 0, 0});
    }
    for (bool Writable : {false, true}) {
      for (bool RegisterTarget : {false, true}) {
        const va_t At = Text + 4 + Setup.size();
        auto Call = throughSlot(At, Iat);
        if (RegisterTarget) {
          Call = {0x48, 0x8B, 0x05};
          const auto Displacement = rel32(At + 7, Iat);
          Call.insert(Call.end(), Displacement.begin(), Displacement.end());
          Call.insert(Call.end(), {0xFF, 0xD0});
        }
        BinaryImage Image =
            makeImage(framed({Setup, Call}), {{Text, "forward_variadic"}},
                      {"fixture_variadic"});
        ASSERT_TRUE(Image.recordImportStorageSlot(
            Iat, "fixture_variadic", 0, ImportStorageEvidence::LoaderBind));
        if (Writable)
          Image.Segments.back().Flags =
              SegmentFlags::Readable | SegmentFlags::Writable;
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(Tail);
          SCOPED_TRACE(RegisterTarget);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(Writable);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.LiftMode = LLVM;
          Options.SourceProjection = LLVM;
          Options.OnlyFunctionEntries.insert(Text);
          auto Result = Pipeline().run(Image, Context, Options, &Debug);
          ASSERT_TRUE(Result.Success) << Result.Error;
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            const auto *Callee =
                Result.LlvmModule->getFunction("fixture_variadic");
            ASSERT_NE(Callee, nullptr);
            EXPECT_TRUE(Callee->isVarArg());
            ASSERT_EQ(Callee->arg_size(), 2u);
            EXPECT_TRUE(Callee->getReturnType()->isIntegerTy(32));
            EXPECT_TRUE(
                Callee->getFunctionType()->getParamType(0)->isIntegerTy(32));
            EXPECT_TRUE(
                Callee->getFunctionType()->getParamType(1)->isIntegerTy(32));
            if (Writable && RegisterTarget) {
              const auto *Forward =
                  Result.LlvmModule->getFunction("forward_variadic");
              ASSERT_NE(Forward, nullptr);
              bool Indirect = false;
              for (const auto &Block : *Forward)
                for (const auto &Instruction : Block)
                  if (const auto *Call =
                          llvm::dyn_cast<llvm::CallBase>(&Instruction);
                      Call && Call->isIndirectCall()) {
                    Indirect = true;
                    EXPECT_EQ(Call->getFunctionType(),
                              Callee->getFunctionType());
                    EXPECT_EQ(Call->arg_size(), 2u + Tail);
                  }
              EXPECT_TRUE(Indirect);
            }
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                            &Debug, &Image));
          } else {
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
          }
          source_call_execution_test::compileAndRun(
              Source + windows_variadic_test::oracle(Tail, "forward_variadic"));
        }
      }
    }
  }
}

TEST(Win64CallContract, HeaderVariadicFixedPrefixCanOverflowToTheStack) {
  windows_variadic_test::Header Debug;
  Debug.Slot = Iat;
  Debug.Fixed = 5;
  auto Image = makeImage(throughSlot(Text, Iat, true), {{Text, "forward_many"}},
                         {"fixture_variadic"});
  ASSERT_TRUE(Image.recordImportStorageSlot(Iat, "fixture_variadic", 0,
                                            ImportStorageEvidence::LoaderBind));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    Options.OnlyFunctionEntries = {Text};
    auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs.front().Params.size(), 5u);
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions, &Debug,
                                      &Image));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
    }
    ASSERT_NE(Source.find("fixture_variadic("), std::string::npos) << Source;
    source_call_execution_test::compileAndRun(Source + R"(
int32_t fixture_variadic(int32_t first, int32_t count, int32_t fixed2,
                        int32_t fixed3, int32_t fixed4, ...) {
  if (first != -7 || count != 8 || fixed2 != 9 || fixed3 != 10 || fixed4 != 11)
    __builtin_trap();
  return -19;
}
int main(void) { return (int32_t)forward_many(-7, 8, 9, 10, 11) != -19; }
)");
  }
}

TEST(Win64CallContract, HeaderOnlyFloatingImportRetainsItsTypedABI) {
  class Header : public NullDebugContext {
  public:
    unsigned Bytes = 8;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_fp")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeFloat(Bytes);
      Function.Params = {{"x", NdType::makeFloat(Bytes)},
                         {"y", NdType::makeFloat(Bytes)}};
      Function.PrototypeFromHeader = true;
      Function.PrototypeLibrary = "test-windows-header";
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Result =
          Address == Iat ? resolvePrototype("fixture_fp") : std::nullopt;
      if (Result)
        Result->Addr = Address;
      return Result;
    }
  } Debug;
  for (bool RegisterTarget : {false, true}) {
    for (bool Writable : {false, true}) {
      std::vector<uint8_t> Call = throughSlot(Text + 4, Iat);
      if (RegisterTarget) {
        Call = {0x48, 0x8B, 0x05}; // mov rax, [rip + Iat]; call rax
        const auto Displacement = rel32(Text + 4 + 7, Iat);
        Call.insert(Call.end(), Displacement.begin(), Displacement.end());
        Call.insert(Call.end(), {0xFF, 0xD0});
      }
      BinaryImage Image =
          makeImage(framed({Call}), {{Text, "forward_fp"}}, {"fixture_fp"});
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, "fixture_fp", 0, ImportStorageEvidence::LoaderBind));
      if (Writable)
        Image.Segments.back().Flags =
            SegmentFlags::Readable | SegmentFlags::Writable;
      for (unsigned Bytes : {4u, 8u}) {
        Debug.Bytes = Bytes;
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(Bytes);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(RegisterTarget);
          SCOPED_TRACE(Writable);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.LiftMode = LLVM;
          Options.SourceProjection = LLVM;
          Options.OnlyFunctionEntries.insert(Text);
          auto Result = Pipeline().run(Image, Context, Options, &Debug);
          ASSERT_TRUE(Result.Success) << Result.Error;
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            const auto *Callee = Result.LlvmModule->getFunction("fixture_fp");
            std::string IR;
            llvm::raw_string_ostream IROut(IR);
            Result.LlvmModule->print(IROut, nullptr);
            ASSERT_NE(Callee, nullptr) << IR;
            ASSERT_EQ(Callee->arg_size(), 2u);
            const auto *Type = Bytes == 4 ? llvm::Type::getFloatTy(Context)
                                          : llvm::Type::getDoubleTy(Context);
            EXPECT_EQ(Callee->getReturnType(), Type);
            EXPECT_EQ(Callee->getFunctionType()->getParamType(0), Type);
            EXPECT_EQ(Callee->getFunctionType()->getParamType(1), Type);
            EXPECT_EQ(Callee->getCallingConv(), llvm::CallingConv::Win64);
            if (Writable && RegisterTarget) {
              const auto *Forward =
                  Result.LlvmModule->getFunction("forward_fp");
              ASSERT_NE(Forward, nullptr);
              bool Indirect = false;
              for (const auto &Block : *Forward)
                for (const auto &Instruction : Block)
                  if (const auto *Call =
                          llvm::dyn_cast<llvm::CallBase>(&Instruction);
                      Call && Call->isIndirectCall()) {
                    Indirect = true;
                    EXPECT_EQ(Call->getFunctionType(),
                              Callee->getFunctionType());
                  }
              EXPECT_TRUE(Indirect) << IR;
            }
            ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                            &Debug, &Image));
          } else {
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
          }
          const std::string Type = Bytes == 4 ? "float" : "double";
          std::string Oracle =
              "\n" + Type + " fixture_fp(" + Type + " x, " + Type +
              " y) {\n"
              "  if (x != 1.25 || y != -2.5) __builtin_trap();\n"
              "  return 7.75;\n}\n";
          if (LLVM) {
            // The machine LLVM entry retains complete vector register carriers.
            // Its external import must still consume/produce scalar FP values.
            Oracle +=
                "typedef uint64_t carrier __attribute__((vector_size(16)));\n"
                "int main(void) {\n"
                "  carrier x = {0, 0}, y = {0, 0};\n  " +
                Type +
                " a = 1.25, b = -2.5, result;\n"
                "  __builtin_memcpy(&x, &a, sizeof(a));\n"
                "  __builtin_memcpy(&y, &b, sizeof(b));\n"
                "  carrier out = forward_fp(x, y);\n"
                "  __builtin_memcpy(&result, &out, sizeof(result));\n"
                "  return result != 7.75;\n}\n";
          } else {
            // A register-target call can retain its typed import-slot load.
            // Supply the loader binding as well as the imported function.
            Oracle += Type + " (*__imp_fixture_fp)(" + Type + ", " + Type +
                      ") = fixture_fp;\n";
            Oracle +=
                "int main(void) { return forward_fp(1.25, -2.5) != 7.75; }\n";
          }
          source_call_execution_test::compileAndRun(Source + Oracle);
        }
      }
    }
  }
}

class FixedStackHeader : public NullDebugContext {
public:
  std::string Callee = "fixture_stack";
  uint16_t ReturnBytes = 8;
  unsigned Registers = 4;
  bool Local = false;
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    if (Name != Callee)
      return std::nullopt;
    FunctionSym Function;
    Function.Name = Name.str();
    Function.PrototypeFromHeader = !Local;
    Function.PrototypeLibrary = Local ? UserPrototypeLibrary : "test-header";
    Function.CallConv = DebugCallConv::Cdecl;
    Function.ReturnType =
        ReturnBytes ? NdType::makeInt(ReturnBytes, true) : NdType::makeVoid();
    Function.Params = {{"a", NdType::makeInt(1, false)},
                       {"b", NdType::makeInt(2, false)},
                       {"c", NdType::makeInt(4, false)},
                       {"d", NdType::makeInt(8, false)},
                       {"value", NdType::makePtr(NdType::makeInt(8, true))}};
    if (Registers == 6) {
      Function.Params.insert(
          Function.Params.end() - 1,
          {{"e", NdType::makeInt(8, false)}, {"f", NdType::makeInt(8, false)}});
    }
    Function.PortablePrototypeDeclaration =
        std::string(ReturnBytes == 0   ? "void"
                    : ReturnBytes == 4 ? "int32_t"
                                       : "int64_t") +
        " " + Callee + "(uint8_t a, uint16_t b, uint32_t c, uint64_t d, " +
        (Registers == 6 ? "uint64_t e, uint64_t f, " : "") + "int64_t *value)";
    return Function;
  }
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    auto Function = Address == Iat ? resolvePrototype(Callee) : std::nullopt;
    if (Function)
      Function->Addr = Address;
    return Function;
  }
};

TEST(Win64CallContract, DeclaredImportWithWDKNameKeepsItsStackOperand) {
  FixedStackHeader Debug;
  Debug.Callee = "RtlInitUnicodeString";
  Debug.Local = true;
  // R8, R9 and the fifth argument are live only for the private import.
  const std::vector<uint8_t> Setup = {
      0xB9, 11,   0,    0,    0,       // mov ecx,11
      0xBA, 22,   0,    0,    0,       // mov edx,22
      0x41, 0xB8, 33,   0,    0,    0, // mov r8d,33
      0x41, 0xB9, 44,   0,    0,    0, // mov r9d,44
      0x48, 0xC7, 0x44, 0x24, 0x20, 55, 0, 0, 0};
  const auto Code = framed({Setup, throughSlot(Text + 4 + Setup.size(), Iat)});
  for (bool Local : {false, true}) {
    SCOPED_TRACE(Local);
    auto Image = makeImage(Code, {{Text, "probe"}}, {Debug.Callee.c_str()});
    Image.Imports.front().Module = Local ? "fixture.dll" : "ntoskrnl.exe";
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    const auto Result =
        Pipeline().run(Image, Context, Options, Local ? &Debug : nullptr);
    ASSERT_TRUE(Result.Success) << Result.Error;
    EXPECT_EQ(Result.CallUserPrototypes.count(Iat), Local ? 1u : 0u);
    const size_t Count = Local ? 5 : 2;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
    const auto &Args = Result.MedFuncs.front().CallInfos.front().Args;
    ASSERT_EQ(Args.size(), Count);
    for (size_t I = 0; I < Args.size(); ++I) {
      ASSERT_TRUE(Args[I].isConst()) << I;
      EXPECT_EQ(Args[I].ConstVal, 11 * (I + 1));
    }
  }
}

TEST(Win64CallContract,
     LocalFloatingAndVariadicImportsReplaceWDKIntegerLayout) {
  class Declarations final : public NullDebugContext {
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      FunctionSym Function;
      Function.Name = Name.str();
      Function.PrototypeLibrary = UserPrototypeLibrary.str();
      Function.ReturnType = NdType::makeInt(8);
      Function.CallConv = DebugCallConv::Cdecl;
      if (Name == "KeClearEvent") {
        Function.Params = {{"a", NdType::makeFloat(8)},
                           {"b", NdType::makeInt(4)},
                           {"c", NdType::makeFloat(8)}};
      } else if (Name == "KeGetCurrentThread") {
        Function.Params = {{"first", NdType::makeInt(4)}};
        Function.IsVariadic = true;
      } else {
        return std::nullopt;
      }
      return Function;
    }
  } Debug;
  const std::vector<uint8_t> Setup = {0x66, 0x0f, 0x57, 0xc0, // xorpd xmm0,xmm0
                                      0x66, 0x0f, 0x57, 0xd2, // xorpd xmm2,xmm2
                                      0xb9, 11,   0,    0,    0, // mov ecx,11
                                      0xba, 22,   0,    0,    0, // mov edx,22
                                      0x41, 0xb8, 33,   0,    0,
                                      0}; // mov r8d,33
  const auto Code = framed({Setup, throughSlot(Text + 4 + Setup.size(), Iat)});
  for (const bool Variadic : {false, true}) {
    auto Image = makeImage(Code, {{Text, "probe"}},
                           {Variadic ? "KeGetCurrentThread" : "KeClearEvent"});
    Image.Imports.front().Module = "fixture.dll";
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Text};
    Options.EmitDumpOutput = false;
    const auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    EXPECT_TRUE(Result.CallUserPrototypes.count(Iat));
    EXPECT_FALSE(Result.CallEntryIntegerArguments.count(Iat));
    if (Variadic) {
      ASSERT_TRUE(Result.CallEntryVariadicArguments.count(Iat));
      EXPECT_EQ(Result.CallEntryVariadicArguments.at(Iat),
                std::vector<uint16_t>({4}));
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
      const auto &Args = Result.MedFuncs.front().CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 3u);
      ASSERT_TRUE(Args.back().isConst());
      EXPECT_EQ(Args.back().ConstVal, 33u);
    } else {
      EXPECT_TRUE(Result.CallEntryFloatingArguments.count(Iat));
    }
  }
}

TEST(Win64CallContract, HeaderStackOperandSurvivesRecoveredBlockBoundaries) {
  FixedStackHeader Debug;
  for (uint16_t ReturnBytes : {0, 4, 8})
    for (unsigned Split : {0, 1, 2}) {
      SCOPED_TRACE(ReturnBytes);
      SCOPED_TRACE(Split);
      Debug.ReturnBytes = ReturnBytes;
      std::vector<uint8_t> Code = {
          0x56,                                     // push rsi
          0x48, 0x83, 0xEC, 0x40,                   // sub rsp,40h
          0x48, 0x8D, 0x44, 0x24, 0x30,             // lea rax,[rsp+30h]
          0x48, 0xC7, 0x00, 0x2A, 0x00, 0x00, 0x00, // mov [rax],42
          0x48, 0x89, 0x44, 0x24, 0x20};            // mov [rsp+20h],rax
      if (Split == 1)
        Code.insert(Code.end(), {0xEB, 0x00}); // jmp next block
      if (Split == 2)
        Code.insert(Code.end(), {0x45, 0x31, 0xC9, // initialize saved scratch
                                 0x41, 0x51,       // push r9
                                 0x4C, 0x8D, 0x0D, 4, 0, 0, 0, // lea r9,[rip+4]
                                 0x41, 0xFF, 0xE1, 0xE9, // jmp r9; junk byte
                                 0x41, 0x59});           // pop r9
      Code.insert(Code.end(), {0xB9, 7, 0, 0, 0,         // mov ecx,7
                               0x31, 0xD2,               // xor edx,edx
                               0x45, 0x31, 0xC0,         // xor r8d,r8d
                               0x45, 0x31, 0xC9});       // xor r9d,r9d
      const auto Call = throughSlot(Text + Code.size(), Iat);
      Code.insert(Code.end(), Call.begin(), Call.end());
      if (!ReturnBytes)
        Code.insert(Code.end(), {0x48, 0x8B, 0x44, 0x24, 0x30});
      if (ReturnBytes == 4)
        Code.insert(Code.end(), {0x48, 0x63, 0xC0}); // movsxd rax,eax
      Code.insert(Code.end(), {0x48, 0x83, 0xC4, 0x40, 0x5E, 0xC3});
      auto Image =
          makeImage(Code, {{Text, "stack_wrapper"}}, {"fixture_stack"});
      Image.Imports.front().Module = "fixture.dll";
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Iat, "fixture_stack", 0, ImportStorageEvidence::LoaderBind));
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options, &Debug);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Image.Format;
          COptions.Image = &Image;
          ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                                 COptions, &Debug, &Image)
                           : HighCEmitter().emit(Result.HighFuncs, Output,
                                                 COptions, &Debug));
          const std::string Provider =
              Debug.resolvePrototype("fixture_stack")
                  ->PortablePrototypeDeclaration +
              R"( {
  if (a != 7 || b || c || d || !value || *value != 42) __builtin_trap();
 )" + std::string(ReturnBytes ? "return -27;" : "*value = -27;") +
              "\n}\nint main(void) { return stack_wrapper() != -27; }\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Provider,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
}

TEST(Win64CallContract, UnwrittenFixedStackArgumentRemainsUnavailable) {
  for (bool Partial : {false, true}) {
    SCOPED_TRACE(Partial);
    FixedStackHeader Debug;
    std::vector<uint8_t> Code{0x48, 0x83, 0xEC, 0x28,    // sub rsp,40
                              0xB9, 7,    0,    0,    0, // mov ecx,7
                              0x31, 0xD2,                // xor edx,edx
                              0x45, 0x31, 0xC0,          // xor r8d,r8d
                              0x45, 0x31, 0xC9};         // xor r9d,r9d
    if (Partial)
      Code.insert(Code.end(), {0xC7, 0x44, 0x24, 0x20, 0, 0, 0, 0});
    const auto Call = throughSlot(Text + Code.size(), Iat);
    Code.insert(Code.end(), Call.begin(), Call.end());
    Code.insert(Code.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    auto Image = makeImage(Code, {{Text, "stack_wrapper"}}, {"fixture_stack"});
    ASSERT_TRUE(Image.recordImportStorageSlot(
        Iat, "fixture_stack", 0, ImportStorageEvidence::LoaderBind));
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(NoOpt);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                               COptions, &Debug, &Image)
                         : HighCEmitter().emit(Result.HighFuncs, Output,
                                               COptions, &Debug));
        EXPECT_NE(Source.find("__builtin_trap"), std::string::npos) << Source;
        // Observe the unavailable-value path without invoking host trap signal
        // handling. Returning normally (including an invented zero) fails.
        const std::string Provider =
            Debug.resolvePrototype("fixture_stack")
                ->PortablePrototypeDeclaration +
            " { return 0; }\nint main(void) { stack_wrapper(); return 1; }\n";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              "#include <stdlib.h>\n#define __builtin_trap() _Exit(0)\n" +
                  Source + Provider,
              {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
  }
}
TEST(FixedIntegerStackCalls, SysVAndTailOperandsUseTheirDeclaredLocations) {
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Tail : {false, true})
      for (bool Local : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(Tail);
        SCOPED_TRACE(Local);
        const bool Windows = Format == BinaryFormat::COFF;
        FixedStackHeader Debug;
        Debug.Local = Local;
        Debug.Registers = Windows ? 4 : 6;
        const uint8_t Frame = Windows ? 56 : 24;
        const uint8_t Slot = Windows ? 32 : 0;
        std::vector<uint8_t> Code;
        if (Tail) {
          // The first incoming pointer becomes the callee's stack argument.
          // A tail jump's SP already includes its caller's return address.
          Code = {0x48, 0x89, uint8_t(Windows ? 0x4C : 0x7C), 0x24,
                  uint8_t(Slot + 8)};
        } else {
          Code = {0x48,  0x83, 0xEC,
                  Frame, 0x48, 0x8D,
                  0x44,  0x24, uint8_t(Slot + 16),
                  0x48,  0xC7, 0x00,
                  42,    0,    0,
                  0,     0x48, 0x89,
                  0x44,  0x24, Slot,
                  0xEB,  0x00}; // A real predecessor owns the complete store.
        }
        if (Windows)
          Code.insert(Code.end(), {0xB9, 7, 0, 0, 0, 0x31, 0xD2});
        else
          Code.insert(Code.end(),
                      {0xBF, 7, 0, 0, 0, 0x31, 0xF6, 0x31, 0xD2, 0x31, 0xC9});
        Code.insert(Code.end(), {0x45, 0x31, 0xC0, 0x45, 0x31, 0xC9});
        auto Call = throughSlot(Text + Code.size(), Iat);
        if (Tail)
          Call[1] = 0x25; // jmp [rip+slot], not call [rip+slot]
        Code.insert(Code.end(), Call.begin(), Call.end());
        if (!Tail)
          Code.insert(Code.end(), {0x48, 0x83, 0xC4, Frame, 0xC3});
        auto Image =
            makeImage(Code, {{Text, "stack_wrapper"}}, {"fixture_stack"});
        Image.Format = Format;
        Image.Imports.front().Module = "fixture";
        ASSERT_TRUE(Image.recordImportStorageSlot(
            Iat, "fixture_stack", 0, ImportStorageEvidence::LoaderBind));
        for (bool LLVM : {false, true})
          for (bool NoOpt : {false, true}) {
            SCOPED_TRACE(LLVM);
            SCOPED_TRACE(NoOpt);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.OnlyFunctionEntries = {Text};
            Options.LiftMode = LLVM;
            Options.SourceProjection = true;
            Options.NoOpt = NoOpt;
            auto Result = Pipeline().run(Image, Context, Options, &Debug);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source;
            llvm::raw_string_ostream Output(Source);
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output,
                                                   COptions, &Debug, &Image)
                             : HighCEmitter().emit(Result.HighFuncs, Output,
                                                   COptions, &Debug));
            std::string Actuals;
            if (Tail) {
              // This test checks the callee's physical stack location. The
              // source wrapper may retain unused incoming stack-home inputs.
              const auto Begin = Source.find("stack_wrapper(");
              ASSERT_NE(Begin, std::string::npos);
              const auto End = Source.find(')', Begin);
              ASSERT_NE(End, std::string::npos);
              const auto Parameters =
                  Source.substr(Begin + 14, End - Begin - 14);
              ASSERT_FALSE(Parameters.empty());
              Actuals = "(uintptr_t)&value";
              for (char C : Parameters)
                if (C == ',')
                  Actuals += ", 0xBAD";
            }
            const std::string Provider =
                Debug.resolvePrototype("fixture_stack")
                    ->PortablePrototypeDeclaration +
                " { if (a != 7 || b || c || d || " +
                (Windows ? std::string() : "e || f || ") +
                "!value || *value != 42) __builtin_trap(); return -27; }\n" +
                "int main(void) { int64_t value = 42; return stack_wrapper(" +
                Actuals + ") != -27; }\n";
            for (llvm::StringRef Level : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  Source + Provider,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
          }
      }
}

BinaryImage registerQueryImage(unsigned Mutation = 0) {
  constexpr va_t Producer = Text + 0x80;
  std::vector<uint8_t> Code(0xC0, 0xCC);
  std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x28, 0xE8};
  const auto Displacement = rel32(Text + 9, Producer);
  Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
  Caller.insert(Caller.end(), {0x4C, 0x31, 0xC0, // xor rax,r8
                               0x48, 0x31, 0xC8, // xor rax,rcx
                               0x48, 0x83, 0xC4, 0x28, 0xC3});
  if (Mutation == 9) {
    Caller.erase(Caller.begin() + 12, Caller.begin() + 15);
    Caller.insert(Caller.begin() + 12, {0x0F, 0xB6, 0xD5,   // movzx edx,ch
                                        0x48, 0x31, 0xD0}); // xor rax,rdx
  } else if (Mutation == 10) {
    std::vector<uint8_t> Again{0xE8};
    const auto Next = rel32(Text + 14, Producer);
    Again.insert(Again.end(), Next.begin(), Next.end());
    Caller.insert(Caller.begin() + 9, Again.begin(), Again.end());
  }
  if (Mutation == 7)
    Caller.insert(Caller.end() - 5, {0x48, 0x8B, 0x44, 0x24, 0xF8});
  put(Code, Text, Caller);
  std::vector<uint8_t> Leaf = {
      0x31, 0xC0,                               // xor eax,eax
      0x45, 0x31, 0xC0,                         // xor r8d,r8d
      0x31, 0xC9,                               // xor ecx,ecx
      0x49, 0x87, 0xD8,                         // xchg rbx,r8
      0x0F, 0xA2,                               // cpuid
      0x49, 0x87, 0xD8,                         // xchg rbx,r8
      0x41, 0x81, 0xF0, 0x67, 0x45, 0x23, 0x01, // xor r8d,1234567h
      0x81, 0xF1, 0x98, 0xBA, 0xDC, 0xFE,       // xor ecx,0FEDCBA98h
      0xB8, 1,    0,    0,    0,    0xC3};      // mov eax,1; ret
  if (Mutation == 1)
    Leaf.insert(Leaf.begin(), {0x48, 0x8B, 0x04, 0x24}); // original return PC
  else if (Mutation == 2)
    Leaf.erase(Leaf.begin() + 5, Leaf.begin() + 7); // runtime CPUID subleaf
  else if (Mutation == 3)
    Leaf.insert(Leaf.end() - 1, {0x0F, 0x31}); // ordered RDTSC also matters
  else if (Mutation == 4) {
    Leaf.back() = 0xC2;
    Leaf.insert(Leaf.end(), {0, 0});
  } else if (Mutation == 5)
    Leaf.insert(Leaf.begin(), {0x85, 0xC9, 0x74, 2, 0x31, 0xC0});
  else if (Mutation == 6)
    Leaf.insert(Leaf.end() - 1, {0x49, 0xB8, 0, 0x10, 0, 0x40, 1, 0, 0, 0});
  else if (Mutation == 8)
    Leaf.erase(Leaf.begin() + 12, Leaf.begin() + 15); // RBX is not restored
  else if (Mutation == 14 || Mutation == 15)
    Leaf.insert(Leaf.begin(), Mutation == 14 ? 0xFD : 0xFC); // std / cld
  else if (Mutation == 16)
    Leaf.insert(Leaf.begin() + 7, {0x44, 0x89, 0xD1}); // mov ecx,r10d
  // The sub-leaf these two take from an incoming register is one leaf 7
  // reads; leaf 0 ignores it (x86CpuidLeafIgnoresSubleaf).
  if (Mutation == 2 || Mutation == 16) {
    Leaf.erase(Leaf.begin(), Leaf.begin() + 2);    // xor eax,eax
    Leaf.insert(Leaf.begin(), {0xB8, 7, 0, 0, 0}); // mov eax,7
  }
  put(Code, Producer, Leaf);
  auto Image = makeImage(
      Code, {{Text, "observe_cpu_words"}, {Producer, "cpu_words"}}, {});
  if (Mutation == 12 || Mutation == 13) {
    ExceptionFunction Exception;
    Exception.CodeRange = {Producer, Producer + Leaf.size()};
    Exception.Personality = Mutation == 12 ? ExceptionPersonality::Unknown
                                           : ExceptionPersonality::None;
    Exception.ParseStatus = ExceptionParseStatus::Partial;
    Image.ExceptionMetadata.Functions.push_back(std::move(Exception));
    Image.ExceptionMetadata.rebuildIndex();
  }
  return Image;
}

BinaryImage scalarRegisterImage(BinaryFormat Format, unsigned Shape = 0) {
  constexpr va_t Producer = Text + 0x80;
  auto Image = registerQueryImage();
  Image.Format = Format;
  Image.Symbols.front().Name = "observe_scalar_words";
  const bool Windows = Format == BinaryFormat::COFF;
  std::vector<uint8_t> Leaf{
      0x48, 0x89, static_cast<uint8_t>(Windows ? 0xD0 : 0xF0), // rax = arg1
      0x49, 0x89, static_cast<uint8_t>(Windows ? 0xC8 : 0xF8), // r8 = arg0
      0x49, 0x01, 0xC0,                                        // add r8,rax
      0x49, 0x81, 0xF0,
      0x67, 0x45, 0x23,
      0x01,              // xor r8,1234567h
      0x48, 0x89, 0xC1}; // mov rcx,rax
  if (Shape == 1)
    Leaf.insert(Leaf.end(), {0x48, 0x85, 0xC0,           // test rax,rax
                             0x4C, 0x0F, 0x44, 0xC1});   // cmovz r8,rcx
  Leaf.insert(Leaf.end(), {0x48, 0xC1, 0xE0, 13, 0xC3}); // shl rax,13; ret
  std::fill(Image.Segments.front().Data.begin() + 0x80,
            Image.Segments.front().Data.end(), 0xCC);
  put(Image.Segments.front().Data, Producer, Leaf);
  if (Shape == 2) {
    const auto &Code = Image.Segments.front().Data;
    std::vector<uint8_t> Caller(Code.begin(), Code.begin() + 15);
    Caller.insert(Caller.end(),
                  {0x49, 0x89, 0xC1, // save first observation in r9
                   static_cast<uint8_t>(Windows ? 0xB9 : 0xBF), 19, 0, 0, 0,
                   static_cast<uint8_t>(Windows ? 0xBA : 0xBE), 23, 0, 0, 0,
                   0xE8});
    const auto Displacement = rel32(Text + Caller.size() + 4, Producer);
    Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
    Caller.insert(Caller.end(), {0x4C, 0x31, 0xC0, // xor rax,r8
                                 0x48, 0x31, 0xC8, // xor rax,rcx
                                 0x4C, 0x31, 0xC8, // xor rax,r9
                                 0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Image.Segments.front().Data, Text, Caller);
  }
  return Image;
}

TEST(CallExitRegisters, ScalarLeavesRetainDynamicExtraResults) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Shape = 0; Shape != 3; ++Shape) {
      auto Image = scalarRegisterImage(Format, Shape);
      PipelineAnalysisCache Cache;
      for (bool LLVM : {true, false})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Shape);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.AnalysisCache = &Cache;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Format;
          COptions.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          for (const auto &Function : Result.MedFuncs)
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops)
                EXPECT_NE(Op.Opcode, NdOp::CALL);
          std::string Oracle;
          llvm::raw_string_ostream Check(Oracle);
          Check << "\n#include <string.h>\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "#include <sys/mman.h>\n#endif\nint main(void) {\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "  const uint8_t original[] = {";
          for (uint8_t Byte : Image.Segments.front().Data)
            Check << unsigned(Byte) << ',';
          Check << "};\n  void *native = mmap(0, sizeof(original), "
                   "PROT_READ | PROT_WRITE | PROT_EXEC, "
                   "MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);\n"
                   "  if (native == MAP_FAILED) return 10;\n"
                   "  memcpy(native, original, sizeof(original));\n"
                   "  typedef uint64_t ("
                << (Format == BinaryFormat::COFF ? "__attribute__((ms_abi)) "
                                                 : "")
                << "*fn)(uint64_t, uint64_t);\n#endif\n"
                   "  const uint64_t inputs[][2] = {{0,0}, {1,0}, {0,7}, "
                   "{19,23}, {255,7}, {256,7}, {UINT64_MAX,1}, "
                   "{1,UINT64_MAX}, {0x8000000000000000ull,7}};\n"
                   "  for (unsigned i = 0; i != 9; ++i) {\n"
                   "    uint64_t a = inputs[i][0], b = inputs[i][1];\n"
                   "    uint64_t extra = (a + b) ^ UINT64_C(0x1234567);\n";
          if (Shape == 1)
            Check << "    if (!b) extra = b;\n";
          Check << "    uint64_t expected = (b << 13) ^ extra ^ b;\n";
          if (Shape == 2)
            Check << "    expected ^= (UINT64_C(23) << 13) ^ "
                     "(UINT64_C(42) ^ UINT64_C(0x1234567)) ^ UINT64_C(23);\n";
          Check << "    if ((uint64_t)observe_scalar_words(a, b) != expected) "
                   "return 11;\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "    if (((fn)native)(a, b) != expected) return 12;\n"
                   "#endif\n  }\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "  return munmap(native, sizeof(original)) != 0;\n"
                   "#else\n  return 0;\n#endif\n}\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define _GNU_SOURCE\n" + Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
}

TEST(CallExitRegisters, ScalarLeavesKeepUnprovedEffectsAndNativeCalls) {
  constexpr va_t Producer = Text + 0x80;
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Mutation = 0; Mutation != 9; ++Mutation)
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Mutation);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          auto Image = scalarRegisterImage(Format);
          auto &Bytes = Image.Segments.front().Data;
          const auto Begin = Bytes.begin() + 0x80;
          std::vector<uint8_t> Leaf(Begin,
                                    std::find(Begin, Bytes.end(), 0xC3) + 1);
          switch (Mutation) {
          case 0: // Native LLVM must keep the physical call.
            break;
          case 1:
            Leaf.insert(Leaf.begin(), {0x48, 0x8B, 0x01}); // memory may fault
            break;
          case 2:
            Leaf.insert(Leaf.begin(), {0x48, 0xF7, 0xF1}); // DIV may fault
            break;
          case 3:
            Leaf.insert(Leaf.begin(), 0xFD); // control state: STD
            break;
          case 4:
            Leaf[0] = 0x4C; // mov rax,r10: not an ordinary incoming argument
            Leaf[2] = 0xD0;
            break;
          case 5:
            Leaf.insert(Leaf.end() - 1, {0x31, 0xDB}); // unpreserved RBX
            break;
          case 6:
            Leaf.insert(Leaf.end() - 1,
                        {0x49, 0xB8, 0, 0x10, 0, 0x40, 1, 0, 0, 0});
            break; // an image address needs its relocation identity
          case 7:
            Leaf.insert(Leaf.begin(), {0x85, 0xD2, 0x74, 2, 0x31, 0xC0});
            break; // a branch is outside the straight-line proof
          case 8: {
            // A caller observing CF needs an additional flag-state contract.
            std::vector<uint8_t> Caller(Bytes.begin(), Bytes.begin() + 20);
            Caller.insert(Caller.begin() + 9, {0x48, 0x83, 0xD0, 0});
            put(Bytes, Text, Caller); // adc rax,0 after CALL
            break;
          }
          }
          put(Bytes, Producer, Leaf);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.SourceProjection = Mutation != 0;
          Options.LiftMode = LLVM || Mutation == 0;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          bool CallsOriginal = false;
          for (const auto &Function : Result.MedFuncs)
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops)
                CallsOriginal |= Op.Opcode == NdOp::CALL && Op.NumInputs &&
                                 Op.Inputs[0].isConst() &&
                                 Op.Inputs[0].ConstVal == Producer;
          EXPECT_TRUE(CallsOriginal);
        }
}

TEST(CallExitRegisters, CallStatusFlagsCannotReuseTheCallersOldValue) {
  constexpr va_t Producer = Text + 0x80;
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Overwrite : {false, true}) {
      std::vector<uint8_t> Bytes(0xA0, 0xCC);
      std::vector<uint8_t> Caller{0x48, 0x83, 0xEC, 0x28, 0xF8, 0xE8};
      const auto Displacement = rel32(Text + Caller.size() + 4, Producer);
      Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
      if (Overwrite)
        Caller.push_back(0xF8); // clc after the call supplies a new known flag
      Caller.insert(Caller.end(), {0x48, 0x83, 0xD0, 0, // adc rax,0
                                   0x48, 0x83, 0xC4, 0x28, 0xC3});
      put(Bytes, Text, Caller);
      put(Bytes, Producer, {0xB8, 7, 0, 0, 0, 0xF9, 0xC3}); // mov eax,7; stc
      auto Image = makeImage(
          Bytes, {{Text, "observe_flags"}, {Producer, "produce_flags"}}, {});
      Image.Format = Format;
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Overwrite);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = Format;
          COptions.Image = &Image;
          ASSERT_TRUE(
              LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions)
                   : HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          ASSERT_EQ(Source.find("__builtin_trap") == std::string::npos,
                    Overwrite)
              << Source;
          std::string Oracle;
          llvm::raw_string_ostream Check(Oracle);
          Check << "\n__typeof__(produce_flags()) produce_flags(void) { "
                   "++calls; return 7; }\n"
                   "int main(void) {\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "  const uint8_t bytes[] = {";
          for (auto Byte : Bytes)
            Check << unsigned(Byte) << ',';
          Check << "};\n  void *native = mmap(0, sizeof(bytes), "
                   "PROT_READ | PROT_WRITE | PROT_EXEC, "
                   "MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);\n"
                   "  if (native == MAP_FAILED) return 10;\n"
                   "  memcpy(native, bytes, sizeof(bytes));\n"
                   "  typedef uint64_t ("
                << (Format == BinaryFormat::COFF ? "__attribute__((ms_abi)) "
                                                 : "")
                << "*fn)(void);\n  uint64_t expected = ((fn)native)();\n"
                   "  if (munmap(native, sizeof(bytes)) || expected != "
                << (Overwrite ? 7 : 8) << ") return 11;\n#endif\n";
          if (Overwrite)
            Check << "  return observe_flags() != 7 || calls != 1;\n}\n";
          else
            Check << "  (void)observe_flags(); return 12;\n}\n";
          const std::string Guard =
              "#define _GNU_SOURCE\n#include <stdint.h>\n#include <stdlib.h>\n"
              "#include <string.h>\n"
              "#if defined(__linux__) && defined(__x86_64__)\n"
              "#include <sys/mman.h>\n#endif\nstatic unsigned calls;\n"
              "static void missing_state(void) { _Exit(calls == 1 ? 0 : 13); "
              "}\n"
              "#define __builtin_trap() missing_state()\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Guard + Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
}

TEST(CallExitRegisters, RegisterQueryBindsTheCallsActualArgumentBytes) {
#if !defined(__x86_64__) && !defined(_M_X64)
  GTEST_SKIP() << "native CPUID execution requires an x64 host";
#endif
  constexpr va_t Producer = Text + 0x80;
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Shape = 0; Shape != 4; ++Shape) {
      const bool Windows = Format == BinaryFormat::COFF;
      auto Image = registerQueryImage();
      Image.Format = Format;
      // Both query inputs come from this call's ABI arguments. Only the
      // bytes actually consumed by the leaf may become its incoming state.
      std::vector<uint8_t> Leaf{0x89,
                                static_cast<uint8_t>(Windows ? 0xD0 : 0xF0)};
      if (Shape == 1) {
        if (!Windows)
          Leaf.push_back(0x40); // movzx ecx,cl / dil
        Leaf.insert(Leaf.end(),
                    {0x0F, 0xB6, static_cast<uint8_t>(Windows ? 0xC9 : 0xCF)});
      } else if (Shape == 2) {
        if (!Windows)
          Leaf.insert(Leaf.end(), {0x66, 0x89, 0xF9}); // mov cx,di
        Leaf.insert(Leaf.end(), {0x0F, 0xB6, 0xCD});   // movzx ecx,ch
      } else if (!Windows)
        Leaf.insert(Leaf.end(), {0x89, 0xF9}); // mov ecx,edi
      Leaf.insert(Leaf.end(),
                  {0x45, 0x31, 0xC0,                         // xor r8d,r8d
                   0x49, 0x87, 0xD8,                         // xchg rbx,r8
                   0x0F, 0xA2,                               // cpuid
                   0x49, 0x87, 0xD8,                         // xchg rbx,r8
                   0x41, 0x81, 0xF0, 0x67, 0x45, 0x23, 0x01, // xor r8d,1234567h
                   0x81, 0xF1, 0x98, 0xBA, 0xDC, 0xFE,   // xor ecx,0FEDCBA98h
                   0xB8, 1,    0,    0,    0,    0xC3}); // mov eax,1; ret
      put(Image.Segments.front().Data, Producer, Leaf);
      if (Shape == 3) {
        // A second occurrence supplies different actual arguments. It must
        // retain a distinct query even with a prepared callee/source cache.
        const auto &Code = Image.Segments.front().Data;
        std::vector<uint8_t> Caller(Code.begin(), Code.begin() + 15);
        Caller.insert(Caller.end(),
                      {0x49, 0x89, 0xC1, // mov r9,rax
                       static_cast<uint8_t>(Windows ? 0xB9 : 0xBF), 1, 0, 0, 0,
                       static_cast<uint8_t>(Windows ? 0xBA : 0xBE), 7, 0, 0, 0,
                       0xE8});
        const auto Displacement = rel32(Text + Caller.size() + 4, Producer);
        Caller.insert(Caller.end(), Displacement.begin(), Displacement.end());
        Caller.insert(Caller.end(), {0x4C, 0x31, 0xC0, // xor rax,r8
                                     0x48, 0x31, 0xC8, // xor rax,rcx
                                     0x4C, 0x31, 0xC8, // xor rax,r9
                                     0x48, 0x83, 0xC4, 0x28, 0xC3});
        put(Image.Segments.front().Data, Text, Caller);
      }
      PipelineAnalysisCache Cache;
      for (bool LLVM : {true, false})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Shape);
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.AnalysisCache = &Cache;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          COptions.Format = BinaryFormat::ELF;
          COptions.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          unsigned Queries = 0, Calls = 0;
          for (const auto &Function : Result.MedFuncs)
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops) {
                Calls += Op.Opcode == NdOp::CALL;
                Queries += Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                           Op.Inputs[0].isConst() &&
                           Op.Inputs[0].ConstVal == unsigned(Intrinsic::Cpuid);
              }
          EXPECT_EQ(Calls, 0u);
          EXPECT_EQ(Queries, Shape == 3 ? 2u : 1u);
          std::string Oracle;
          llvm::raw_string_ostream Check(Oracle);
          Check << "\n#include <string.h>\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "#include <sys/mman.h>\n#endif\nint main(void) {\n"
                   "#if defined(__linux__) && defined(__x86_64__)\n"
                   "  const uint8_t original[] = {";
          for (uint8_t Byte : Image.Segments.front().Data)
            Check << unsigned(Byte) << ',';
          Check << "};\n  void *native = mmap(0, sizeof(original), "
                   "PROT_READ | PROT_WRITE | PROT_EXEC, "
                   "MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);\n"
                   "  if (native == MAP_FAILED) return 10;\n"
                   "  memcpy(native, original, sizeof(original));\n"
                   "  typedef uint64_t ("
                << (Windows ? "__attribute__((ms_abi)) " : "")
                << "*fn)(uint64_t, uint64_t);\n#endif\n"
                   "  const uint64_t inputs[][2] = {{0,0}, {1,0}, {0,7}, "
                   "{1,7}, {255,7}, {256,7}, {0x123401,7}, "
                   "{0,0x80000000}, {0xFFFF000000000001ull,7}};\n"
                   "  for (unsigned i = 0; i != 9; ++i) {\n"
                   "    uint64_t subleaf = inputs[i][0], leaf = inputs[i][1];\n"
                   "    unsigned a = leaf, b, c = "
                << (Shape == 1   ? "(uint8_t)subleaf"
                    : Shape == 2 ? "(uint8_t)(subleaf >> 8)"
                                 : "subleaf")
                << ", d;\n"
                   "    __asm__ volatile(\"cpuid\" : \"+a\"(a), \"=b\"(b), "
                   "\"+c\"(c), \"=d\"(d));\n"
                   "    uint64_t expected = UINT64_C(1) ^ "
                   "(b ^ UINT32_C(0x01234567)) ^ (c ^ UINT32_C(0xFEDCBA98));\n";
          if (Shape == 3)
            Check << "    a = 7; c = 1;\n"
                     "    __asm__ volatile(\"cpuid\" : \"+a\"(a), \"=b\"(b), "
                     "\"+c\"(c), \"=d\"(d));\n"
                     "    expected ^= UINT64_C(1) ^ "
                     "(b ^ UINT32_C(0x01234567)) ^ "
                     "(c ^ UINT32_C(0xFEDCBA98));\n";
          Check
              << "    if ((uint64_t)observe_cpu_words(subleaf, leaf) != "
                 "expected) return 11;\n"
                 "#if defined(__linux__) && defined(__x86_64__)\n"
                 "    if (((fn)native)(subleaf, leaf) != expected) return 12;\n"
                 "#endif\n  }\n"
                 "#if defined(__linux__) && defined(__x86_64__)\n"
                 "  return munmap(native, sizeof(original)) != 0;\n"
                 "#else\n  return 0;\n#endif\n}\n";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                "#define _GNU_SOURCE\n" + Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
}

TEST(CallExitRegisters, RegisterQueryRequiresEveryIncomingByteAtTheCall) {
  constexpr va_t Producer = Text + 0x80;
  auto Image = registerQueryImage(2);
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {Producer};
  auto Result = Pipeline().run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.CallRegisterLeaves.count(Producer));
  for (unsigned Variant = 0; Variant != 10; ++Variant) {
    SCOPED_TRACE(Variant);
    MedFunc Function;
    Function.Entry = Text;
    Function.Name = "bound_query";
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Text;
    MedVar Output;
    Output.Kind = MedVar::Reg;
    Output.Id = 1;
    Output.SSAVer = 1;
    Output.RegOff = x86reg::RAX;
    Output.Size = 8;
    Output.TheArch = Arch::X64;
    auto Clobber = Output;
    Clobber.Id = 2;
    Clobber.RegOff = x86reg::RCX;
    Function.CallClobbers.push_back({Clobber, 1});
    MedVar Actual;
    Actual.Kind = MedVar::Temp;
    Actual.Id = 3;
    Actual.Size = Variant == 1 ? 8 : Variant == 2 ? 2 : Variant == 8 ? 16 : 4;
    Actual.TheArch = Arch::X64;
    Function.Params.push_back(Actual);
    if (Variant == 9)
      Actual = MedVar::makeConst(UINT64_C(0x100000001), 8,
                                 ConstantAddressProvenance::Scalar);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Text;
    Call.CallSiteId = 1;
    Call.Output = Output;
    Call.CalleeRegisterArgs = Variant == 3 ? -1 : Variant == 4 ? 0 : 1;
    Call.CalleeVectorSlots = Variant == 5 ? 1 : 0;
    Call.addInput(MedVar::makeConst(Producer, 8));
    if (Variant != 6)
      Call.addInput(Actual);
    if (Variant == 7)
      Call.SourceCallHint = std::make_shared<SourceCallTypeHint>();
    Block.Ops.push_back(Call);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Text + 5;
    Return.addInput(Output);
    Block.Ops.push_back(Return);
    expandSourceRegisterCalls(Function, Image, Result.CallRegisterLeaves);
    unsigned Calls = 0, Queries = 0;
    for (const auto &Op : Block.Ops) {
      Calls += Op.Opcode == NdOp::CALL;
      Queries += Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                 Op.Inputs[0].isConst() &&
                 Op.Inputs[0].ConstVal == unsigned(Intrinsic::Cpuid);
    }
    const bool Bound = Variant == 0 || Variant == 1 || Variant == 9;
    EXPECT_EQ(Calls, Bound ? 0u : 1u);
    EXPECT_EQ(Queries, Bound ? 1u : 0u);
    EXPECT_EQ(Function.CallClobbers.empty(), Bound);
  }
}

TEST(CallExitRegisters, PureRegisterLeafKeepsDynamicExtraResults) {
#if !defined(__x86_64__) && !defined(_M_X64)
  GTEST_SKIP() << "native CPUID execution requires an x64 host";
#endif
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Mutation : {0u, 7u, 9u, 10u}) {
      auto Image = registerQueryImage(Mutation);
      Image.Format = Format;
      PipelineAnalysisCache Cache;
      for (bool LLVM : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(LLVM);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(Mutation);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OnlyFunctionEntries = {Text};
          Options.LiftMode = LLVM;
          Options.SourceProjection = true;
          Options.AnalysisCache = &Cache;
          Options.NoOpt = NoOpt;
          auto Result = Pipeline().run(Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          CEmitterOptions COptions;
          COptions.TheArch = Image.Arch;
          // Recover the original format's ABI, then emit GNU intrinsics for
          // this host execution oracle. The image and recovered IR stay intact.
          COptions.Format = BinaryFormat::ELF;
          COptions.Image = &Image;
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            ASSERT_TRUE(
                LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
          } else
            ASSERT_TRUE(
                HighCEmitter().emit(Result.HighFuncs, Output, COptions));
          ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          unsigned Queries = 0, Calls = 0;
          for (const auto &Function : Result.MedFuncs)
            for (const auto &Block : Function.Blocks)
              for (const auto &Op : Block.Ops) {
                Calls += Op.Opcode == NdOp::CALL;
                Queries += Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                           Op.Inputs[0].isConst() &&
                           Op.Inputs[0].ConstVal == unsigned(Intrinsic::Cpuid);
              }
          EXPECT_EQ(Calls, 0u);
          EXPECT_EQ(Queries, Mutation == 10 ? 2u : 1u);
          std::string Oracle = R"(
int main(void) {
  unsigned a = 0, b, c = 0, d;
  __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
  const uint64_t expected = UINT64_C(1) ^ (b ^ UINT32_C(0x01234567)) ^
                            (c ^ UINT32_C(0xFEDCBA98));
  return (uint64_t)observe_cpu_words() != expected;
}
)";
          if (Mutation == 9) {
            const std::string Whole = "(c ^ UINT32_C(0xFEDCBA98))";
            Oracle.replace(Oracle.find(Whole), Whole.size(),
                           "(((c ^ UINT32_C(0xFEDCBA98)) >> 8) & 255)");
          }
          if (Mutation == 7)
            Oracle = nativeReturnPCOracle(Image.Segments.front().Data, Text + 9,
                                          Format == BinaryFormat::COFF, false) +
                     "int main(void) { return check_native_return_pc() || "
                     "(uint64_t)observe_cpu_words() != UINT64_C(" +
                     std::to_string(Text + 9) + "); }";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source + Oracle,
                {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
        }
    }
}

TEST(CallExitRegisters, RegisterQueryKeepsUnprovedBoundaries) {
  constexpr va_t Producer = Text + 0x80;
  for (unsigned Mutation : {1u, 3u, 4u, 5u, 6u, 8u, 12u, 13u, 14u, 15u, 16u})
    for (bool LLVM : {false, true})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(Mutation);
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(NoOpt);
        auto Image = registerQueryImage(Mutation);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.SourceProjection = true;
        Options.LiftMode = LLVM;
        Options.NoOpt = NoOpt;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        bool CallsOriginal = false;
        for (const auto &Function : Result.MedFuncs)
          for (const auto &Block : Function.Blocks)
            for (const auto &Op : Block.Ops)
              CallsOriginal |= Op.Opcode == NdOp::CALL && Op.NumInputs &&
                               Op.Inputs[0].isConst() &&
                               Op.Inputs[0].ConstVal == Producer;
        EXPECT_TRUE(CallsOriginal);
      }
}

TEST(CallExitRegisters, RegisterQueryDoesNotRewriteMachineCalls) {
  auto Image = registerQueryImage();
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {Text};
  Options.LiftMode = true;
  Options.NoOpt = true;
  auto Result = Pipeline().run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  unsigned Calls = 0;
  for (const auto &Function : Result.MedFuncs)
    for (const auto &Block : Function.Blocks)
      for (const auto &Op : Block.Ops)
        Calls += Op.Opcode == NdOp::CALL;
  EXPECT_EQ(Calls, 1u);
}

TEST(Win64CallContract, RegisterQueryWindowsSourceCompilesWithItsHeaders) {
  auto Image = registerQueryImage();
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
    } else
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
    source_call_execution_test::checkSyntax(
        Source, {"--target=x86_64-pc-windows-msvc", "-ffreestanding"});
  }
}

TEST(Win64CallContract, ASelectedCallerUsesTheOmittedRoutinesWin64WordPair) {
  constexpr va_t Pair = Text + 0x30;
  std::vector<uint8_t> Code(0x50, 0xCC);
  // Save the input pointer across an observable call, then return its two
  // words in RAX:RDX. The retained caller passes it in RCX and adds both.
  std::vector<uint8_t> Producer = {0x56,                   // push rsi
                                   0x48, 0x83, 0xEC, 0x20, // sub rsp, 32
                                   0x48, 0x89, 0xCE};      // mov rsi, rcx
  const auto Observe = throughSlot(Pair + Producer.size(), slot(0));
  Producer.insert(Producer.end(), Observe.begin(), Observe.end());
  Producer.insert(Producer.end(), {0x48, 0x8B, 0x06,       // mov rax,[rsi]
                                   0x48, 0x8B, 0x56, 0x08, // mov rdx,[rsi+8]
                                   0x48, 0x83, 0xC4, 0x20, 0x5E, 0xC3});
  put(Code, Pair, Producer);
  std::vector<uint8_t> Use = {0x48, 0x83, 0xEC, 0x28, 0xE8};
  const auto Displacement = rel32(Text + Use.size() + 4, Pair);
  Use.insert(Use.end(), Displacement.begin(), Displacement.end());
  Use.insert(Use.end(), {0x48, 0x01, 0xD0, // add rax, rdx
                         0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Text, Use);
  const auto Image =
      makeImage(std::move(Code), {{Text, "use_pair"}, {Pair, "pair"}},
                {"neverd_test_observe"});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    Options.SourceProjection = true;
    Options.LiftMode = LLVM;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const MedOp *Call = nullptr;
    for (const MedBlock &Block : Result.MedFuncs[0].Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
            Op.Inputs[0].ConstVal == Pair)
          Call = &Op;
    ASSERT_NE(Call, nullptr);
    ASSERT_TRUE(isWin64WordPairCall(*Call, Image.Arch, Image.Format));
    EXPECT_FALSE(isWin64WordPairCall(*Call, Arch::X64, BinaryFormat::ELF));
    EXPECT_FALSE(isWin64WordPairCall(*Call, Arch::AArch64, BinaryFormat::COFF));
    MedOp Other = *Call;
    Other.CalleeVectorArgs = 1;
    EXPECT_FALSE(isWin64WordPairCall(Other, Image.Arch, Image.Format));
    Other = *Call;
    Other.CalleeStackArgs = 1;
    EXPECT_FALSE(isWin64WordPairCall(Other, Image.Arch, Image.Format));
    Other = *Call;
    Other.CalleeRegisterArgs = -1;
    EXPECT_FALSE(isWin64WordPairCall(Other, Image.Arch, Image.Format));
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, OS, COptions));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COptions));
    }
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    EXPECT_NE(Source.find("__attribute__((swiftcall))"), std::string::npos)
        << Source;
    source_call_execution_test::checkSyntax(
        Source, {"--target=x86_64-pc-windows-msvc", "-ffreestanding"});
  }
}

TEST(Win64CallContract, ADeclaredRoutineReturnsWhatItsPrototypeSays) {
  // The routine writes RDX on every way out, as IoGetRelatedDeviceObject does
  // with the device it looks at last, and use() reads RDX behind a call of it.
  // Two words are its result only where no prototype says it returns a
  // pointer.
  constexpr va_t Next = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> Use = {0x48, 0x83, 0xEC, 0x28, 0xE8}; // call next
  for (uint8_t B : rel32(Text + 9, Next))
    Use.push_back(B);
  Use.insert(Use.end(), {0x48, 0x01, 0xD0, // add rax, rdx
                         0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Text, Use);
  put(Code, Next,
      {0x48, 0x8B, 0x01,       // mov rax, [rcx]
       0x48, 0x8B, 0x50, 0x08, // mov rdx, [rax+8]
       0xC3});
  for (const char *Name : {"next", "IoGetRelatedDeviceObject"}) {
    SCOPED_TRACE(Name);
    const BinaryImage Img = makeImage(Code, {{Text, "use"}, {Next, Name}}, {});
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Body = llvm::find_if(
        Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Next; });
    ASSERT_NE(Body, Result.MedFuncs.end());
    EXPECT_EQ(Body->MultiReturn.size(),
              llvm::StringRef(Name) == "next" ? 2u : 0u);
  }
}

TEST(Win64CallContract, AnArgumentSetInItsLowByteIsThatByte) {
  // `mov dl, 1` before a call leaves the rest of RDX as the last call left
  // it.  The compiler passes a BOOLEAN there, so the callback behind the
  // control-flow-guard dispatcher takes one byte, not a word whose upper
  // bytes nothing set.  pick() writes the whole register on one of the two
  // ways to its call, and the callback reads no more there.  matches() passes
  // a comparison's result, which LowIR merges into the register.  marks()
  // merges one into its own second parameter and passes all of that.
  constexpr va_t Pick = Text + 0x40, Dispatch = Text + 0x80,
                 Matches = Text + 0x90, Marks = Text + 0xC0;
  std::vector<uint8_t> Code(0xF0, 0xCC);
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup) {
    std::vector<uint8_t> F = {0x53,                   // push rbx
                              0x48, 0x83, 0xEC, 0x20, // sub rsp, 20h
                              0x48, 0x89, 0xCB};      // mov rbx, rcx
    const auto Value = throughSlot(At + F.size(), slot(0));
    F.insert(F.end(), Value.begin(), Value.end()); // call [value_of]
    F.insert(F.end(), Setup.begin(), Setup.end());
    F.insert(F.end(), {0x48, 0x89, 0xC1, // mov rcx, rax
                       0x48, 0x8B, 0x03, // mov rax, [rbx]
                       0xE8});           // call _guard_dispatch_icall
    for (uint8_t B : rel32(At + F.size() + 4, Dispatch))
      F.push_back(B);
    F.insert(F.end(), {0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
    put(Code, At, F);
  };
  Calls(Text, {0xB2, 0x01});                 // mov dl, 1
  Calls(Pick, {0x83, 0xF8, 0x29,             // cmp eax, 41
               0x74, 0x07,                   // je past the next two
               0xBA, 0x02, 0x00, 0x00, 0x00, // mov edx, 2
               0xEB, 0x02,                   // jmp past the next
               0xB2, 0x01});                 // mov dl, 1
  Calls(Matches, {0x83, 0xF8, 0x29,          // cmp eax, 41
                  0x0F, 0x94, 0xC2});        // sete dl
  put(Code, Dispatch, {0xFF, 0xE0});         // jmp rax

  std::vector<uint8_t> Sets = {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
                               0x48, 0x89, 0x51, 0x08, // mov [rcx+8], rdx
                               0x85, 0xD2,             // test edx, edx
                               0x0F, 0x94, 0xC2,       // sete dl
                               0x48, 0x8B, 0x01,       // mov rax, [rcx]
                               0xE8};                  // call the dispatcher
  for (uint8_t B : rel32(Marks + Sets.size() + 4, Dispatch))
    Sets.push_back(B);
  Sets.insert(Sets.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Marks, Sets);
  const BinaryImage Img = makeImage(std::move(Code),
                                    {{Text, "notify"},
                                     {Pick, "pick"},
                                     {Dispatch, "_guard_dispatch_icall"},
                                     {Matches, "matches"},
                                     {Marks, "marks"}},
                                    {"value_of"});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text, Pick, Matches, Marks};
    Options.SourceProjection = true;
    Options.LiftMode = LLVM;
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, OS, COptions,
                                           nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, OS, COptions));
    OS.flush();
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    // The LLVM C view declares no import it has no prototype for.
    source_call_execution_test::compileAndRun(
        (LLVM ? "#include <stdint.h>\nuint64_t value_of(uint64_t);\n" : "") +
        Source + R"C(
#define SYMBOL_PREFIX_(prefix) #prefix
#define SYMBOL_PREFIX(prefix) SYMBOL_PREFIX_(prefix)
static uint64_t value;
uint64_t value_provider(uint64_t object)
    __asm__(SYMBOL_PREFIX(__USER_LABEL_PREFIX__) "value_of");
uint64_t value_provider(uint64_t object) { (void)object; return value; }
static uint64_t callback(uint64_t first, uint8_t flag) { return first + flag; }
static uint64_t second(uint64_t first, uint64_t flags) {
  (void)first;
  return flags;
}
int main(void) {
  uintptr_t marked[2] = {(uintptr_t)&second, 0};
  if (((uint64_t (*)(void *, uint64_t))marks)(marked, 0x1200000000ull) !=
          0x1200000001ull ||
      marked[1] != 0x1200000000ull)
    return 2;
  uintptr_t object = (uintptr_t)&callback;
  value = 41;
  if ((uint32_t)((uint64_t (*)(void *))notify)(&object) != 42 ||
      (uint32_t)((uint64_t (*)(void *))pick)(&object) != 42 ||
      (uint32_t)((uint64_t (*)(void *))matches)(&object) != 42)
    return 1;
  value = 40;
  return (uint32_t)((uint64_t (*)(void *))pick)(&object) != 42 ||
         (uint32_t)((uint64_t (*)(void *))matches)(&object) != 40;
}
)C");
  }
}

TEST(Win64CallContract, ALocalInAnArgumentsHomeSlotIsNoParameter) {
  // MSVC gives wait()'s counter the home slot of R8, which the function does
  // not take, and stores the register there first:
  //   wait(cell): mov [rsp+18h], r8; ...; and dword [rsp+40h], 0
  //               lea rcx, [rsp+40h]; call spin; return *cell + counter
  // spin() counts in the four bytes, so nothing reads what R8 held.  use()
  // calls an import before it, which leaves nothing in R8 to pass.  In both()
  // a structure of two ints comes by value and has its second member set to
  // 0, one its routine reads: that one is a parameter.
  constexpr va_t Wait = Text + 0x40, Spin = Text + 0x80;
  constexpr va_t Both = Text + 0x90, Sum = Text + 0xC0;
  std::vector<uint8_t> Code(0xD0, 0xCC);
  std::vector<uint8_t> Use = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
  const auto Cell = throughSlot(Text + 4, slot(0));    // call [cell_of]
  Use.insert(Use.end(), Cell.begin(), Cell.end());
  Use.insert(Use.end(), {0x48, 0x89, 0xC1, 0xE8}); // mov rcx, rax; call wait
  for (uint8_t B : rel32(Text + Use.size() + 4, Wait))
    Use.push_back(B);
  Use.insert(Use.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Text, Use);
  std::vector<uint8_t> W = {0x4C, 0x89, 0x44, 0x24, 0x18, // mov [rsp+18h], r8
                            0x53,                         // push rbx
                            0x48, 0x83, 0xEC, 0x20,       // sub rsp, 20h
                            0x48, 0x89, 0xCB,             // mov rbx, rcx
                            0x83, 0x64, 0x24, 0x40,       // and dword
                            0x00,                         //   [rsp+40h], 0
                            0x48, 0x8D, 0x4C, 0x24, 0x40, // lea rcx, [rsp+40h]
                            0xE8};                        // call spin
  for (uint8_t B : rel32(Wait + W.size() + 4, Spin))
    W.push_back(B);
  W.insert(W.end(), {0x8B, 0x03,             // mov eax, [rbx]
                     0x03, 0x44, 0x24, 0x40, // add eax, [rsp+40h]
                     0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
  put(Code, Wait, W);
  put(Code, Spin, {0xFF, 0x01, 0xC3}); // inc dword [rcx]; ret
  std::vector<uint8_t> S = {0x48, 0x89, 0x4C, 0x24, 0x08, // mov [rsp+8], rcx
                            0x48, 0x83, 0xEC, 0x28,       // sub rsp, 28h
                            0x83, 0x64, 0x24, 0x34, 0x00, // and dword [rsp+34h]
                            0x48, 0x8D, 0x4C, 0x24, 0x30, // lea rcx, [rsp+30h]
                            0xE8};                        // call sum
  for (uint8_t B : rel32(Both + S.size() + 4, Sum))
    S.push_back(B);
  S.insert(S.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Both, S);
  // mov eax, [rcx]; add eax, [rcx+4]; ret
  put(Code, Sum, {0x8B, 0x01, 0x03, 0x41, 0x04, 0xC3});
  const BinaryImage Img = makeImage(std::move(Code),
                                    {{Text, "use"},
                                     {Wait, "wait_for"},
                                     {Spin, "spin"},
                                     {Both, "both"},
                                     {Sum, "sum"}},
                                    {"cell_of"});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.LiftMode = LLVM;
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, OS, COptions,
                                           nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, OS, COptions));
    OS.flush();
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    const auto Parameters = [&](const char *Name) {
      const std::string Text = body(Source, Name);
      const std::string Head = Text.substr(0, Text.find('\n'));
      return Head.find("(void)") != std::string::npos
                 ? 0
                 : 1 + llvm::count(Head.substr(Head.find('(')), ',');
    };
    EXPECT_EQ(Parameters("wait_for"), 1) << Source;
    EXPECT_EQ(Parameters("both"), 1) << Source;
    // The LLVM C view declares no import it has no prototype for.
    source_call_execution_test::compileAndRun(
        (LLVM ? "#include <stdint.h>\nuint64_t cell_of(void);\n" : "") +
        Source + R"C(
#define SYMBOL_PREFIX_(prefix) #prefix
#define SYMBOL_PREFIX(prefix) SYMBOL_PREFIX_(prefix)
static int32_t cell = 41;
uint64_t cell_provider(void)
    __asm__(SYMBOL_PREFIX(__USER_LABEL_PREFIX__) "cell_of");
uint64_t cell_provider(void) { return (uintptr_t)&cell; }
int main(void) {
  return (uint32_t)use() != 42 ||
         (uint32_t)both(UINT64_C(0x2A00000007)) != 7;
}
)C");
  }
}

TEST(Win64CallContract, ALocalInAHomeSlotMakesNoVariadicRoutine) {
  // reuse() is done with R9 and keeps a local in its home slot, whose address
  // it passes on; its fifth and sixth arguments lie right behind.  A caller
  // that leaves R9 unset still passes both.
  //   caller(n):  sub rsp, 38h; mov qword [rsp+28h], 70
  //               mov qword [rsp+20h], 5; mov r8d, 3; mov edx, 2; call reuse
  //               add rsp, 38h; ret
  //   reuse:      mov [rsp+20h], r9; sub rsp, 28h; (the local is zero)
  //               lea r9, [rsp+48h]; mov r8, [rsp+50h]; call sum
  //               mov eax, [rsp+48h]; add rax, [rsp+58h]; add rsp, 28h; ret
  //   sum:        lea rax, [rcx+rdx*2]; add rax, r8; add [r9], eax; ret
  constexpr va_t Reuse = Text + 0x40, Sum = Text + 0x80;
  const std::vector<uint8_t> Zeroes[] = {
      {0x48, 0x83, 0x64, 0x24, 0x48, 0x00},  // and qword ptr [rsp+48h], 0
      {0x31, 0xC0, 0x89, 0x44, 0x24, 0x48}}; // xor eax, eax; mov [rsp+48h], eax
  for (const std::vector<uint8_t> &Zero : Zeroes) {
    SCOPED_TRACE(Zero.front() == 0x31 ? "the low half" : "the whole slot");
    std::vector<uint8_t> Code(0xA0, 0xCC);
    const auto Calls = [&](va_t At, std::vector<uint8_t> F, va_t To,
                           std::vector<uint8_t> Rest) {
      F.push_back(0xE8);
      for (uint8_t B : rel32(At + F.size() + 4, To))
        F.push_back(B);
      F.insert(F.end(), Rest.begin(), Rest.end());
      put(Code, At, F);
    };
    Calls(Text, {0x48, 0x83, 0xEC, 0x38,                    // sub rsp, 38h
                 0x48, 0xC7, 0x44, 0x24, 0x28, 70, 0, 0, 0, // mov [rsp+28h], 70
                 0x48, 0xC7, 0x44, 0x24, 0x20, 5,  0, 0, 0, // mov [rsp+20h], 5
                 0x41, 0xB8, 3,    0,    0,    0,           // mov r8d, 3
                 0xBA, 2,    0,    0,    0},                // mov edx, 2
          Reuse, {0x48, 0x83, 0xC4, 0x38, 0xC3});
    std::vector<uint8_t> Body = {0x4C, 0x89, 0x4C, 0x24,
                                 0x20,                    // mov [rsp+20h], r9
                                 0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
    Body.insert(Body.end(), Zero.begin(), Zero.end());
    Body.insert(Body.end(),
                {0x4C, 0x8D, 0x4C, 0x24, 0x48,   // lea r9, [rsp+48h]
                 0x4C, 0x8B, 0x44, 0x24, 0x50}); // mov r8, [rsp+50h]
    Calls(Reuse, Body, Sum,
          {0x8B, 0x44, 0x24, 0x48,         // mov eax, [rsp+48h]
           0x48, 0x03, 0x44, 0x24, 0x58,   // add rax, [rsp+58h]
           0x48, 0x83, 0xC4, 0x28, 0xC3}); // add rsp, 28h; ret
    put(Code, Sum,
        {0x48, 0x8D, 0x04, 0x51, 0x4C, 0x01, 0xC0, 0x41, 0x01, 0x01, 0xC3});
    const BinaryImage Img =
        makeImage(std::move(Code),
                  {{Text, "caller"}, {Reuse, "reuse"}, {Sum, "sum"}}, {});
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.SourceProjection = true;
      Options.LiftMode = LLVM;
      const PipelineResult Result = Pipeline().run(Img, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      CEmitterOptions COptions;
      COptions.TheArch = Img.Arch;
      COptions.Format = Img.Format;
      COptions.Image = &Img;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, OS, COptions,
                                             nullptr, &Img)
                       : HighCEmitter().emit(Result.HighFuncs, OS, COptions));
      OS.flush();
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      source_call_execution_test::compileAndRun(
          Source + "\nint main(void) { return (uint32_t)caller(1) != 80 || "
                   "(uint32_t)caller(100) != 179; }\n",
          {"-O2", "-fno-strict-aliasing"});
    }
  }
}

TEST(Win64CallContract, ALocalBehindAnUnsetRegisterIsNoVariadicArgument) {
  // kept() has its counter in the first stack slot, and calls add() on either
  // way out with RCX and EDX alone, long after an import changed R8 and R9:
  //   kept(n):  sub rsp, 38h; mov [rsp+20h], ecx; call [rand]
  //             mov edx, [rsp+20h]; inc edx; mov [rsp+20h], edx
  //             cmp edx, 4; je at; mov ecx, 1; call add; jmp out
  //        at:  mov ecx, 1; call add; add eax, 100
  //       out:  add rsp, 38h; ret
  // The slot follows R8's and R9's positions, so it is no argument of those
  // calls.  all() passes one there, behind the four registers.  add() homes
  // the registers of its `...` and sums the count's many words behind them.
  constexpr va_t All = Text + 0x40, Add = Text + 0x80, Sum = Text + 0xB0;
  constexpr va_t Jump = Text + 0xD0, Tail = Text + 0x100;
  constexpr va_t Short = Text + 0x140, One = Text + 0x160;
  constexpr va_t Changed = Text + 0x190, Stored = Text + 0x1B0;
  constexpr va_t Pass = Text + 0x1D0, Through = Text + 0x200;
  constexpr va_t Across = Text + 0x240, Partial = Text + 0x260;
  constexpr va_t HighByte = Text + 0x270, Spill = Text + 0x280;
  constexpr va_t Outer = Text + 0x2A0, Middle = Text + 0x2C0;
  constexpr va_t ToPartial = Text + 0x2E0, ToSpill = Text + 0x300;
  std::vector<uint8_t> Code(0x320, 0xCC);
  const auto Calls = [&](va_t At, std::vector<uint8_t> F, va_t To,
                         std::vector<uint8_t> Rest) {
    F.push_back(0xE8);
    for (uint8_t B : rel32(At + F.size() + 4, To))
      F.push_back(B);
    F.insert(F.end(), Rest.begin(), Rest.end());
    put(Code, At, F);
  };
  std::vector<uint8_t> Kept = {0x48, 0x83, 0xEC, 0x38,  // sub rsp, 38h
                               0x89, 0x4C, 0x24, 0x20}; // mov [rsp+20h], ecx
  const auto Rand = throughSlot(Text + Kept.size(), slot(0)); // call [rand]
  Kept.insert(Kept.end(), Rand.begin(), Rand.end());
  Kept.insert(Kept.end(), {0x8B, 0x54, 0x24, 0x20,      // mov edx, [rsp+20h]
                           0xFF, 0xC2,                  // inc edx
                           0x89, 0x54, 0x24, 0x20,      // mov [rsp+20h], edx
                           0x83, 0xFA, 0x04,            // cmp edx, 4
                           0x74, 0x0C,                  // je at
                           0xB9, 1,    0,    0,    0}); // mov ecx, 1
  Calls(Text, Kept, Add, {0xEB, 0x0D});                 // jmp out
  Calls(Text + 0x29, {0xB9, 1, 0, 0, 0}, Add,
        {0x83, 0xC0, 0x64,                     // add eax, 100
         0x48, 0x83, 0xC4, 0x38, 0xC3});       // add rsp, 38h; ret
  Calls(All, {0x48, 0x83, 0xEC, 0x38,          // sub rsp, 38h
              0x48, 0x8D, 0x04, 0x09,          // lea rax, [rcx+rcx]
              0x48, 0x89, 0x44, 0x24, 0x20,    // mov [rsp+20h], rax
              0x49, 0x89, 0xC9,                // mov r9, rcx
              0x41, 0xB8, 7,    0,    0,    0, // mov r8d, 7
              0xBA, 5,    0,    0,    0,       // mov edx, 5
              0xB9, 4,    0,    0,    0},      // mov ecx, 4
        Add, {0x48, 0x83, 0xC4, 0x38, 0xC3});
  Calls(Add, {0x48, 0x89, 0x54, 0x24, 0x10,  // mov [rsp+10h], rdx
              0x4C, 0x89, 0x44, 0x24, 0x18,  // mov [rsp+18h], r8
              0x4C, 0x89, 0x4C, 0x24, 0x20,  // mov [rsp+20h], r9
              0x48, 0x83, 0xEC, 0x28,        // sub rsp, 28h
              0x48, 0x8D, 0x54, 0x24, 0x38}, // lea rdx, [rsp+38h]
        Sum, {0x48, 0x83, 0xC4, 0x28, 0xC3});
  // xor eax, eax; add rax, [rdx]; add rdx, 8; dec ecx; jnz to the add; ret
  put(Code, Sum,
      {0x31, 0xC0, 0x48, 0x03, 0x02, 0x48, 0x83, 0xC2, 0x08, 0xFF, 0xC9, 0x75,
       0xF5, 0xC3});
  // pass5 hands on the three register words and adjusts the last word.
  Calls(Pass, {0x48, 0x83, 0xEC, 0x28,       // sub rsp, 28h
               0x48, 0x8B, 0x44, 0x24, 0x50, // mov rax, [rsp+50h]
               0x48, 0xFF, 0xC0,             // inc rax
               0x48, 0x89, 0x44, 0x24, 0x20, // mov [rsp+20h], rax
               0xB9, 4,    0,    0,    0},   // mov ecx, 4
        Add, {0x48, 0x83, 0xC4, 0x28, 0xC3});
  Calls(Through, {0x48, 0x83, 0xEC, 0x38,          // sub rsp, 38h
                  0x48, 0x8D, 0x04, 0x09,          // lea rax, [rcx+rcx]
                  0x48, 0x89, 0x44, 0x24, 0x20,    // mov [rsp+20h], rax
                  0x49, 0x89, 0xC9,                // mov r9, rcx
                  0x41, 0xB8, 7,    0,    0,    0, // mov r8d, 7
                  0xBA, 5,    0,    0,    0,       // mov edx, 5
                  0xB9, 4,    0,    0,    0},      // mov ecx, 4
        Pass, {0x48, 0x83, 0xC4, 0x38, 0xC3});
  // Change the named word and jump. The jump has no parameter stores.
  // The callers alone tell how many words lie behind the home slots.
  const auto JumpTo = [&](va_t At, va_t To, std::vector<uint8_t> CodeBytes) {
    CodeBytes.push_back(0xE9);
    for (uint8_t B : rel32(At + CodeBytes.size() + 4, To))
      CodeBytes.push_back(B);
    put(Code, At, CodeBytes);
  };
  JumpTo(Jump, Add, {0xB9, 5, 0, 0, 0});
  JumpTo(Short, Add, {0xB9, 1, 0, 0, 0});
  JumpTo(Changed, Add, {0xBA, 7, 0, 0, 0, 0xB9, 1, 0, 0, 0});
  JumpTo(Stored, Add, {0x48, 0x89, 0x44, 0x24, 0x28, 0xB9, 1, 0, 0, 0});
  // Jump over padding to the last block. A write to DL or to a stack
  // word before that jump still breaks the forwarding contract.
  JumpTo(Across, Add, {0xB9, 1, 0, 0, 0, 0xEB, 1, 0xCC, 0x89, 0xC9});
  JumpTo(Partial, Add, {0xB2, 7, 0xEB, 1, 0xCC, 0xB9, 1, 0, 0, 0});
  // A write of DH is neither a low-byte write nor a kill of RDX.
  JumpTo(HighByte, Add, {0xB6, 7, 0xEB, 1, 0xCC, 0xB9, 1, 0, 0, 0});
  JumpTo(Spill, Add,
         {0x48, 0x89, 0x44, 0x24, 0x28, 0xEB, 1, 0xCC, 0xB9, 1, 0, 0, 0});
  // The middle jump is last in address order. A clobber at an
  // intermediate entry rules out forwarding through it.
  JumpTo(Outer, Middle, {0xB9, 1, 0, 0, 0});
  JumpTo(Middle, Across, {0x89, 0xC9});
  JumpTo(ToPartial, Partial, {0x89, 0xC9});
  JumpTo(ToSpill, Spill, {0x89, 0xC9});
  Calls(Tail,
        {0x48, 0x83, 0xEC, 0x38,                   // sub rsp, 38h
         0x48, 0x8D, 0x04, 0x09,                   // lea rax, [rcx+rcx]
         0x48, 0x89, 0x44, 0x24, 0x20,             // mov [rsp+20h], rax
         0x48, 0xC7, 0x44, 0x24, 0x28, 9, 0, 0, 0, // mov qword [rsp+28h], 9
         0x49, 0x89, 0xC9,                         // mov r9, rcx
         0x41, 0xB8, 7,    0,    0,    0,          // mov r8d, 7
         0xBA, 5,    0,    0,    0,                // mov edx, 5
         0xB9, 5,    0,    0,    0},               // mov ecx, 5
        Jump, {0x48, 0x83, 0xC4, 0x38, 0xC3});
  Calls(One,
        {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
         0x48, 0x89, 0xCA,       // mov rdx, rcx
         0xB9, 1, 0, 0, 0},      // mov ecx, 1
        Short, {0x48, 0x83, 0xC4, 0x28, 0xC3});
  const BinaryImage Img = makeImage(std::move(Code),
                                    {{Text, "kept"},
                                     {All, "all"},
                                     {Add, "add"},
                                     {Sum, "sum"},
                                     {Pass, "pass5"},
                                     {Through, "through"},
                                     {Jump, "jump6"},
                                     {Tail, "tail6"},
                                     {Short, "jump2"},
                                     {One, "tail2"},
                                     {Changed, "changed_word"},
                                     {Stored, "store_word"},
                                     {Across, "across"},
                                     {Partial, "partial"},
                                     {HighByte, "high_byte"},
                                     {Spill, "spill"},
                                     {Outer, "outer"},
                                     {Middle, "middle"},
                                     {ToPartial, "to_partial"},
                                     {ToSpill, "to_spill"}},
                                    {"rand"});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.LiftMode = LLVM;
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_TRUE(Result.CallEntryReadGPRs.count(Pass));
    const auto &Reads = Result.CallEntryReadGPRs.at(Pass);
    for (const auto Reg : {x86reg::RDX, x86reg::R8, x86reg::R9})
      EXPECT_EQ(Reads[Reg / 8], 8);
    EXPECT_EQ(Reads[x86reg::RCX / 8], 0);
    for (va_t Entry : {Add, Jump, Short, Across, Middle, Outer}) {
      EXPECT_TRUE(Result.CallVariadicFrom.count(Entry)) << Entry;
      if (Result.CallVariadicFrom.count(Entry))
        EXPECT_EQ(Result.CallVariadicFrom.at(Entry), 1);
    }
    for (va_t Entry :
         {Changed, Stored, Partial, HighByte, Spill, ToPartial, ToSpill})
      EXPECT_FALSE(Result.CallVariadicFrom.count(Entry)) << Entry;
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, OS, COptions,
                                           nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, OS, COptions));
    OS.flush();
    const std::string Caller = body(Source, "kept");
    size_t Sites = 0;
    for (size_t At = Caller.find("add(1, "); At != std::string::npos;
         At = Caller.find("add(1, ", At + 1), ++Sites)
      EXPECT_TRUE(llvm::StringRef(Caller).substr(At).split('\n').first.contains(
          ", 0, 0, 0)"))
          << Source;
    EXPECT_GT(Sites, 0u) << Source;
    source_call_execution_test::compileAndRun(Source + R"C(
int main(void) {
  return (uint32_t)kept(7) != 8 || (uint32_t)kept(3) != 104 ||
         all(100) != 312 || through(100) != 313 || through(1) != 16 ||
         tail6(100) != 321 || tail6(1) != 24 || tail2(77) != 77;
}
)C",
                                              {"-O2", "-fno-strict-aliasing"});
  }
}

TEST(Win64CallContract, ARegisterPairAnImageRoutineReturnsIsItsCallsResult) {
  // pair() returns what an import gives in RAX and that plus 2 in RDX on
  // every path, as rustc's internal ABI returns a scalar pair on Windows
  // too, and use_pair() adds the two; a call before them keeps either word
  // from being something a summary of the routine could leave.  half() sets
  // RDX on one path only, so what use_half() reads in RDX after calling it
  // is no result, nor is what use_import() reads after an import; neither
  // leaves a trace: use_half() passes the import it calls next its one
  // argument.  fwd() returns what its call of pair2(), pair()'s copy, does,
  // which it is proven to only once that call returns the pair, and
  // use_fwd() adds both words: no caller reads pair2()'s RDX itself.  A run
  // of the whole image proves them.
  constexpr va_t Pair = Text, UsePair = Text + 0x20, Half = Text + 0x40;
  constexpr va_t UseHalf = Text + 0x60, UseImport = Text + 0xA0;
  constexpr va_t Fwd = Text + 0xC0, UseFwd = Text + 0xE0, Pair2 = Text + 0x100;
  std::vector<uint8_t> Code(0x120, 0xCC);
  std::vector<uint8_t> P = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
  const auto PairSource = throughSlot(Pair + 4, slot(1));
  P.insert(P.end(), PairSource.begin(), PairSource.end());
  P.insert(P.end(), {0x48, 0x8D, 0x50, 0x02,         // lea rdx, [rax+2]
                     0x48, 0x83, 0xC4, 0x28, 0xC3}); // add rsp, 28h; ret
  put(Code, Pair, P);
  std::vector<uint8_t> P2 = {0x48, 0x83, 0xEC, 0x28};
  const auto Pair2Source = throughSlot(Pair2 + 4, slot(1));
  P2.insert(P2.end(), Pair2Source.begin(), Pair2Source.end());
  P2.insert(P2.end(), {0x48, 0x8D, 0x50, 0x02, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Pair2, P2);
  std::vector<uint8_t> U = {0x48, 0x83, 0xEC, 0x28, 0xE8}; // call pair
  for (uint8_t B : rel32(UsePair + 9, Pair))
    U.push_back(B);
  U.insert(U.end(), {0x48, 0x01, 0xD0, // add rax, rdx
                     0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, UsePair, U);
  std::vector<uint8_t> HalfBody = {0x48, 0x83, 0xEC, 0x28};
  const auto HalfSource = throughSlot(Half + 4, slot(1));
  HalfBody.insert(HalfBody.end(), HalfSource.begin(), HalfSource.end());
  HalfBody.insert(HalfBody.end(),
                  {0x85, 0xC0,                     // test eax, eax
                   0x74, 0x04,                     // je done
                   0x48, 0x8D, 0x50, 0x02,         // lea rdx, [rax+2]
                   0x48, 0x83, 0xC4, 0x28, 0xC3}); // done: add rsp; ret
  put(Code, Half, HalfBody);
  std::vector<uint8_t> H = {0x48, 0x83, 0xEC, 0x28, 0xE8}; // call half
  for (uint8_t B : rel32(UseHalf + 9, Half))
    H.push_back(B);
  H.insert(H.end(), {0x48, 0x01, 0xD0, // add rax, rdx
                     0x89, 0xC1});     // mov ecx, eax
  const auto Sink = throughSlot(UseHalf + H.size(), slot(0));
  H.insert(H.end(), Sink.begin(), Sink.end());
  H.insert(H.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, UseHalf, H);
  std::vector<uint8_t> I = {0x48, 0x83, 0xEC, 0x28};
  const auto Source = throughSlot(UseImport + 4, slot(1));
  I.insert(I.end(), Source.begin(), Source.end());
  I.insert(I.end(), {0x48, 0x01, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, UseImport, I);
  std::vector<uint8_t> F = {0x48, 0x83, 0xEC, 0x28, 0xE8}; // call pair2
  for (uint8_t B : rel32(Fwd + 9, Pair2))
    F.push_back(B);
  F.insert(F.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Fwd, F);
  std::vector<uint8_t> UF = {0x48, 0x83, 0xEC, 0x28, 0xE8}; // call fwd
  for (uint8_t B : rel32(UseFwd + 9, Fwd))
    UF.push_back(B);
  UF.insert(UF.end(), {0x48, 0x01, 0xD0, // add rax, rdx
                       0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, UseFwd, UF);
  const BinaryImage Img = makeImage(std::move(Code),
                                    {{Pair, "pair"},
                                     {UsePair, "use_pair"},
                                     {Half, "half"},
                                     {UseHalf, "use_half"},
                                     {UseImport, "use_import"},
                                     {Fwd, "fwd"},
                                     {UseFwd, "use_fwd"},
                                     {Pair2, "pair2"}},
                                    {"neverd_test_sink", "neverd_test_source"});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Output;
  llvm::raw_string_ostream OS(Output);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  for (const char *Name : {"use_pair", "use_fwd"}) {
    const std::string Used = body(Output, Name);
    ASSERT_FALSE(Used.empty()) << Output;
    EXPECT_EQ(Used.find("__builtin_trap"), std::string::npos) << Output;
  }
  for (const char *Name : {"use_half", "use_import"}) {
    const std::string Body = body(Output, Name);
    ASSERT_FALSE(Body.empty()) << Output;
    EXPECT_NE(Body.find("__builtin_trap"), std::string::npos) << Output;
  }
  // The arguments of use_half's import call, counted at its own depth.
  const std::string Halved = body(Output, "use_half");
  const size_t Call = Halved.find("neverd_test_sink(");
  ASSERT_NE(Call, std::string::npos) << Output;
  size_t Arguments = 1;
  int Depth = 0;
  for (size_t At = Call + std::strlen("neverd_test_sink("); At < Halved.size();
       ++At) {
    if (Halved[At] == '(')
      ++Depth;
    else if (Halved[At] == ')' && Depth-- == 0)
      break;
    else if (Halved[At] == ',' && Depth == 0)
      ++Arguments;
  }
  EXPECT_EQ(Arguments, 1u) << Output;
}

} // namespace

TEST(SummarizedCallArguments,
     CopiedCallClobbersNeedActualSetupOrARequiredSlot) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  const std::array<unsigned, 7> ExpectedArgs{1, 2, 1, 2, 2, 3, 1};
  for (unsigned Variant = 0; Variant < ExpectedArgs.size(); ++Variant) {
    SCOPED_TRACE(Variant);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "transport_wrap";
    Function.CC = CallingConv::Win64;
    Function.ReturnType = NdType::makeInt(8, false);
    Function.DefinedReturnBytes = 8;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    auto Register = [](int Id, int Version, uint64_t Offset) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = Id;
      V.SSAVer = Version;
      V.RegOff = Offset;
      V.Size = 8;
      V.TheArch = Arch::X64;
      return V;
    };
    auto Temp = [&](int Id) {
      auto V = Register(Id, 1, 0);
      V.Kind = MedVar::Temp;
      return V;
    };
    auto Add = [&](NdOp Opcode, MedVar Out,
                   std::initializer_list<MedVar> Inputs) -> MedOp & {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = Function.Entry + Block.Ops.size();
      for (const auto &In : Inputs)
        Op.addInput(In);
      Block.Ops.push_back(Op);
      return Block.Ops.back();
    };
    auto &First = Add(NdOp::CALL, Register(10, 1, x86reg::RAX),
                      {MedVar::makeConst(0x2000, 8)});
    First.CallSiteId = 1;
    First.CalleeRegisterArgs = 0;
    First.CalleeStackArgs = 0;
    const auto Clobber = Register(20, 1, x86reg::RDX);
    Function.CallClobbers.push_back({Clobber, 1});
    Add(NdOp::COPY, Temp(100), {Clobber});
    auto Transport = Temp(100);
    if (Variant == 3) {
      Transport = Temp(101);
      Add(NdOp::INT_ADD, Transport, {Temp(100), MedVar::makeConst(1, 8)});
    }
    const auto RCX = Register(30, 1, x86reg::RCX),
               RDX = Register(20, 2, x86reg::RDX),
               Result = Register(10, 2, x86reg::RAX);
    Add(NdOp::COPY, RCX, {Variant == 2 ? Transport : MedVar::makeConst(17, 8)});
    if (Variant != 2)
      Add(NdOp::COPY, RDX, {Transport});
    if (Variant == 5)
      Add(NdOp::COPY, Register(40, 1, x86reg::R8), {MedVar::makeConst(29, 8)});
    auto &Call = Add(Variant == 6 ? NdOp::INDIR_CALL : NdOp::CALL, Result,
                     {MedVar::makeConst(0x3000, 8)});
    Call.CallSiteId = 2;
    std::map<va_t, int> Arity;
    if (Variant == 1) {
      Arity.emplace(0x3000, 2);
      Call.CalleeRegisterArgs = 2;
    }
    if (Variant == 4) {
      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->TargetAddress = 0x3000;
      auto &Signature = Hint->Signature;
      Signature.Architecture = Arch::X64;
      Signature.HasExplicitABI = true;
      Signature.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
      Signature.ReturnType = Function.ReturnType;
      Signature.ReturnLocation = {SourceABICarrierKind::IntegerRegister,
                                  x86reg::RAX, 0, 8};
      for (auto Reg : {x86reg::RCX, x86reg::RDX}) {
        SourceParameterTypeHint Parameter;
        Parameter.Type = NdType::makeInt(8, false);
        Parameter.Location = {SourceABICarrierKind::IntegerRegister, Reg, 0, 8};
        Signature.Parameters.push_back(Parameter);
      }
      Call.SourceCallHint = std::move(Hint);
      Call.addInput(RCX);
      Call.addInput(RDX);
    }
    Add(NdOp::RETURN, {}, {Result});
    // Repeating recovery cannot grow the discarded register tail back.
    for (unsigned Repeat = 0; Repeat < 2; ++Repeat) {
      recoverCallAbi(Function, Arch::X64, {}, &Image, &Arity, &Arity);
      ASSERT_EQ(Function.CallInfos.size(), 2u);
      ASSERT_EQ(Function.CallInfos.back().Args.size(), ExpectedArgs[Variant]);
    }
    auto SourceFunction = Function;
    if (Variant == 0 || Variant == 6) {
      // A saved heuristic list can predate the SSA transport analysis. HighIR
      // reuses the same origin proof instead of reviving that trailing value.
      SourceFunction.CallInfos.back().Args.push_back(Temp(100));
    }
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto High = Converter.convert(SourceFunction, Arch::X64);
    unsigned ConsumerCalls = 0;
    walkStmts(High.Body, [&](const HighStmt &Statement) {
      forEachExpr(Statement, [&](const ExprPtr &Expression) {
        if (Expression && Expression->Kind == ExprKind::Call &&
            (Expression->CallTarget == "sub_3000" ||
             Expression->IsIndirectCall)) {
          ++ConsumerCalls;
          EXPECT_EQ(Expression->Operands.size(), ExpectedArgs[Variant]);
        }
      });
    });
    EXPECT_EQ(ConsumerCalls, 1u);
    if (Variant != 0)
      continue;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
    OS.flush();
    EXPECT_EQ(Source.find("unknown value"), std::string::npos);
    EXPECT_EQ(Source.find("__neverd_call_register"), std::string::npos);
    Source += R"(
static unsigned effects;
int64_t sub_2000(void) {
  if (effects != 0) __builtin_trap();
  effects = 1;
  return 91;
}
int64_t sub_3000(int64_t value) {
  if (effects != 1) __builtin_trap();
  effects = 2;
  return value ^ 0x55;
}
int main(void) {
  return transport_wrap() != 0x44 || effects != 2;
}
)";
    for (auto Optimization : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source, {Optimization, "-fsanitize=undefined"});
  }
}

TEST(FloatingCallArgumentFlow, CallsDoNotResurrectEntryPhis) {
  const std::array Targets{std::pair{Arch::X64, BinaryFormat::COFF},
                           std::pair{Arch::X64, BinaryFormat::ELF},
                           std::pair{Arch::X64, BinaryFormat::MachO},
                           std::pair{Arch::AArch64, BinaryFormat::ELF},
                           std::pair{Arch::AArch64, BinaryFormat::MachO}};
  for (const auto &[Architecture, Format] : Targets)
    for (uint16_t Bytes : {4, 8, 16})
      for (bool Indirect : {false, true})
        for (unsigned Variant = 0; Variant != 11; ++Variant) {
          const bool RequiredFP = Variant >= 5 && Variant <= 7;
          const bool InPredecessor = Variant == 6 || Variant == 7;
          // Mixed Win64 positions have a separate ABI regression.
          if (Architecture == Arch::X64 && Format == BinaryFormat::COFF &&
              !RequiredFP && Variant != 0)
            continue;
          if ((Indirect && RequiredFP) ||
              (Architecture != Arch::X64 && Variant == 2) ||
              (Variant == 10 && Bytes == 16))
            continue;
          SCOPED_TRACE(testing::Message()
                       << unsigned(Architecture) << ':' << unsigned(Format)
                       << ':' << Bytes << ':' << Indirect << ':' << Variant);
          BinaryImage Image;
          Image.Arch = Architecture;
          Image.Format = Format;
          Image.Bits = Bitness::Bits64;
          const auto &TRI = getTargetRegInfo(Image.Arch);
          const auto Integers = TRI.integerParamRegs(Format);
          const uint64_t FP = TRI.floatingParamRegs(Format).front();
          auto Register = [&](uint64_t Offset, uint16_t Size, int Id,
                              int Version) {
            MedVar V;
            V.Kind = MedVar::Reg;
            V.TheArch = Image.Arch;
            V.RegOff = Offset;
            V.Size = Size;
            V.Id = Id;
            V.SSAVer = Version;
            return V;
          };
          MedFunc Function;
          Function.Entry = 0x1000;
          Function.Name = "fp_call_flow";
          Function.ReturnType = NdType::makeVoid();
          Function.ReturnsNoValue = true;
          Function.Blocks.resize(InPredecessor ? 3 : 2);
          auto &Entry = Function.Blocks.front();
          auto &Block = Function.Blocks[1];
          Entry.Id = 0;
          Entry.StartAddr = Function.Entry;
          Entry.Succs = {1};
          Block.Id = 1;
          Block.StartAddr = Function.Entry + 0x10;
          Block.Preds = {0};
          auto &CallBlock = Function.Blocks.back();
          if (InPredecessor) {
            Block.Succs = {2};
            CallBlock.Id = 2;
            CallBlock.StartAddr = Function.Entry + 0x20;
            CallBlock.Preds = {1};
          }
          const auto Old = Register(FP, Bytes, 20, 1);
          MedVar Incoming;
          Incoming.Kind = MedVar::Param;
          Incoming.TheArch = Image.Arch;
          Incoming.Id = 60;
          Incoming.RegOff = FP;
          Incoming.Size = Bytes;
          if (Variant == 8 || Variant == 9) {
            MedOp Seed;
            Seed.Opcode = NdOp::CALL;
            Seed.Addr = Entry.StartAddr;
            Seed.CallSiteId = 42;
            Seed.CalleeRegisterArgs = Seed.CalleeVectorArgs =
                Seed.CalleeStackArgs = 0;
            Seed.Output = Register(TRI.IntReturnReg, 8, 10, 0);
            Seed.addInput(MedVar::makeConst(0x4000, 8));
            Entry.Ops.push_back(Seed);
            Incoming = Register(FP, Bytes, 20, 9);
            Function.CallClobbers.push_back({Incoming, Seed.CallSiteId});
          } else {
            Function.Params.push_back(Incoming);
          }
          PhiNode Phi;
          Phi.Output = Old;
          Phi.Args = {{0, Incoming}};
          Block.Phis.push_back(Phi);
          if (Variant == 10) {
            // This unprototyped consumer builds the origin cache before the
            // next call's implicit FP clobber becomes its proven result.
            MedOp Earlier;
            Earlier.Opcode = NdOp::CALL;
            Earlier.Addr = Block.StartAddr;
            Earlier.CallSiteId = 50;
            Earlier.Output = Register(TRI.IntReturnReg, 8, 10, 0);
            Earlier.addInput(MedVar::makeConst(0x5000, 8));
            Block.Ops.push_back(Earlier);
          }
          MedOp Before;
          Before.Opcode = NdOp::CALL;
          Before.Addr = Block.StartAddr + 4;
          Before.CallSiteId = 1;
          Before.addInput(MedVar::makeConst(0x2000, 8));
          Before.CalleeRegisterArgs = Before.CalleeVectorArgs =
              Before.CalleeStackArgs = 0;
          Before.Output = Register(TRI.IntReturnReg, 8, 10, 1);
          if (Variant == 1 || (Variant >= 7 && Variant <= 9))
            Before.PreservesCallerSaved = true;
          if (Variant == 2)
            Before.CallPreservedGPRs = kFPReturnWriteBit;
          const auto PostCall = Register(FP, Bytes, 20, 2);
          if (Variant == 4)
            Before.Output = PostCall;
          else if (!Before.PreservesCallerSaved && !Before.CallPreservedGPRs)
            Function.CallClobbers.push_back({PostCall, Before.CallSiteId});
          Block.Ops.push_back(Before);
          const auto Prepared = Register(FP, Bytes, 20, 3);
          if (Variant == 3) {
            MedOp Copy;
            Copy.Opcode = NdOp::COPY;
            Copy.Addr = Block.StartAddr + 5;
            Copy.Output = Prepared;
            Copy.addInput(MedVar::makeConst(17, Bytes));
            Block.Ops.push_back(Copy);
          }
          if (!RequiredFP)
            for (unsigned K = 0; K != 2; ++K) {
              MedOp Copy;
              Copy.Opcode = NdOp::COPY;
              Copy.Addr = Block.StartAddr + 6 + K;
              Copy.Output = Register(Integers[K], 8, 30 + K, 1);
              Copy.addInput(MedVar::makeConst(19 + K, 8));
              Block.Ops.push_back(Copy);
            }
          MedOp Call;
          Call.Opcode = Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
          Call.Addr = CallBlock.StartAddr + 0x10;
          Call.CallSiteId = 2;
          Call.addInput(MedVar::makeConst(0x3000, 8));
          if (Variant == 9) {
            Call.CalleeRegisterArgs = 2;
            Call.CalleeStackArgs = 0;
            Call.addInput(MedVar::makeConst(19, 8));
            Call.addInput(MedVar::makeConst(20, 8));
          }
          CallBlock.Ops.push_back(Call);
          MedOp Return;
          Return.Opcode = NdOp::RETURN;
          Return.Addr = Call.Addr + 5;
          CallBlock.Ops.push_back(Return);
          std::map<va_t, int> IntegerArity{{0x3000, 0}};
          std::map<va_t, int> FloatingArity{{0x3000, 1}};
          const std::map<va_t, uint16_t> FloatReturns{{0x2000, Bytes}};
          recoverCallAbi(Function, Image.Arch, {}, &Image,
                         RequiredFP ? &IntegerArity : nullptr, nullptr,
                         RequiredFP ? &FloatingArity : nullptr,
                         Variant == 10 ? &FloatReturns : nullptr);
          ASSERT_EQ(Function.CallInfos.size(), Variant >= 8 ? 3u : 2u);
          const auto &Args = Function.CallInfos.back().Args;
          const size_t Expected = Variant == 0 || Variant == 8 || Variant == 9
                                      ? 2u
                                  : RequiredFP ? 1u
                                               : 3u;
          ASSERT_EQ(Args.size(), Expected);
          if (Variant && Variant != 8 && Variant != 9) {
            const auto &Wanted = Variant == 1 || Variant == 2 || Variant == 7
                                     ? Old
                                 : Variant == 3 ? Prepared
                                                : PostCall;
            EXPECT_EQ(Args.back(), Wanted);
          }
        }
}

TEST(SummarizedCallArguments, ConsecutiveIntegerBanksEndAtTheFirstLeftover) {
  // Win64 positions are shared with floating arguments, so a later setup
  // keeps an earlier leftover position (CopiedCallClobbers... variant 5).
  // System V's integer bank is consecutive: after a leftover in RSI, a later
  // RCX write such as clang's alignment `pop rcx` before a tail call passes
  // nothing to this call, direct or indirect.
  for (bool Indirect : {false, true}) {
    SCOPED_TRACE(Indirect);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "sysv_tail";
    Function.CC = CallingConv::SysV_AMD64;
    Function.ReturnType = NdType::makeInt(8, false);
    Function.DefinedReturnBytes = 8;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    auto Register = [](int Id, int Version, uint64_t Offset) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = Id;
      V.SSAVer = Version;
      V.RegOff = Offset;
      V.Size = 8;
      V.TheArch = Arch::X64;
      return V;
    };
    auto Add = [&](NdOp Opcode, MedVar Out,
                   std::initializer_list<MedVar> Inputs) -> MedOp & {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = Function.Entry + Block.Ops.size();
      for (const auto &In : Inputs)
        Op.addInput(In);
      Block.Ops.push_back(Op);
      return Block.Ops.back();
    };
    auto &First = Add(NdOp::CALL, Register(10, 1, x86reg::RAX),
                      {MedVar::makeConst(0x2000, 8)});
    First.CallSiteId = 1;
    First.CalleeRegisterArgs = 0;
    First.CalleeStackArgs = 0;
    const auto Clobber = Register(20, 1, x86reg::RSI);
    Function.CallClobbers.push_back({Clobber, 1});
    auto Temp = Register(100, 1, 0);
    Temp.Kind = MedVar::Temp;
    Add(NdOp::COPY, Temp, {Clobber});
    Add(NdOp::COPY, Register(30, 1, x86reg::RDI), {MedVar::makeConst(17, 8)});
    Add(NdOp::COPY, Register(20, 2, x86reg::RSI), {Temp});
    Add(NdOp::COPY, Register(40, 1, x86reg::RCX), {MedVar::makeConst(29, 8)});
    const auto Returned = Register(10, 2, x86reg::RAX);
    auto &Call = Add(Indirect ? NdOp::INDIR_CALL : NdOp::CALL, Returned,
                     {MedVar::makeConst(0x3000, 8)});
    Call.CallSiteId = 2;
    Add(NdOp::RETURN, {}, {Returned});
    recoverCallAbi(Function, Arch::X64, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 2u);
    EXPECT_EQ(Function.CallInfos.back().Args.size(), 1u);
  }
}

TEST(SummarizedCallArguments, LiveRegistersAfterALeftoverSetNoWin64Position) {
  // capstone's custom-mnemonic loop calls `handle->insn_name(handle, id)`
  // while R9 still holds the list node and R8 what an earlier call left. A
  // later position is set up only where the call's block writes it;
  // otherwise the first leftover ends the register arguments.
  // A value in R8 on only one edge cannot establish position three.
  // A scalar written to XMM2 at the call does establish that position.
  // Keep the integer when both incoming edges provide it.
  enum FloatSetup { None, AtCall, Copied, OneEdge, BothEdges, Wide };
  struct Case {
    unsigned IntegerEdges;
    FloatSetup Float;
    bool WriteFourth;
    size_t Expected;
  };
  const Case Cases[] = {
      {0, None, false, 2},  {0, None, true, 4},     {1, None, false, 2},
      {1, None, true, 4},   {1, AtCall, true, 4},   {2, AtCall, true, 4},
      {1, Wide, false, 2},  {0, OneEdge, false, 2}, {0, BothEdges, true, 4},
      {1, Copied, true, 4},
  };
  for (auto [Edges, Float, WrittenForCall, Expected] : Cases) {
    SCOPED_TRACE(Edges);
    SCOPED_TRACE(Float);
    SCOPED_TRACE(WrittenForCall);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "mnemonic_lookup";
    Function.CC = CallingConv::Win64;
    Function.ReturnType = NdType::makeInt(8, false);
    Function.DefinedReturnBytes = 8;
    Function.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      Function.Blocks[I].Id = I;
      Function.Blocks[I].StartAddr = Function.Entry + 0x20 * I;
    }
    Function.Blocks[0].Succs = Function.Blocks[1].Succs = {2};
    Function.Blocks[2].Preds = {0, 1};
    auto Register = [](int Id, int Version, uint64_t Offset) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = Id;
      V.SSAVer = Version;
      V.RegOff = Offset;
      V.Size = 8;
      V.TheArch = Arch::X64;
      return V;
    };
    auto Add = [&](int BlockIndex, NdOp Opcode, MedVar Out,
                   std::initializer_list<MedVar> Inputs) -> MedOp & {
      auto &Block = Function.Blocks[BlockIndex];
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = Block.StartAddr + Block.Ops.size();
      for (const auto &In : Inputs)
        Op.addInput(In);
      Block.Ops.push_back(Op);
      return Block.Ops.back();
    };
    const auto Xmm = [&](int Version) {
      MedVar V = Register(70, Version, x86reg::XMM2);
      V.Size = 16;
      return V;
    };
    // Each predecessor calls, then holds a real value in R9.
    for (int Pred : {0, 1}) {
      auto &Call = Add(Pred, NdOp::CALL, Register(10, 1 + Pred, x86reg::RAX),
                       {MedVar::makeConst(0x2000 + Pred, 8)});
      Call.CallSiteId = 1 + Pred;
      Call.CalleeRegisterArgs = Call.CalleeStackArgs = 0;
      Function.CallClobbers.push_back(
          {Register(30, 1 + Pred, x86reg::R8), Call.CallSiteId});
      Function.CallClobbers.push_back(
          {Register(40, 1 + Pred, x86reg::R9), Call.CallSiteId});
      if (Float == OneEdge || Float == BothEdges) {
        Function.CallClobbers.push_back({Xmm(1 + Pred), Call.CallSiteId});
        if (Pred == 0 || Float == BothEdges)
          Add(Pred, NdOp::INT_ZEXT, Xmm(3 + Pred),
              {MedVar::makeConst(0x40000000 + Pred, 4)});
      }
      if (static_cast<unsigned>(Pred) < Edges)
        Add(Pred, NdOp::COPY, Register(30, 4 + Pred, x86reg::R8),
            {MedVar::makeConst(23 + Pred, 8)});
      Add(Pred, NdOp::COPY, Register(40, 3 + Pred, x86reg::R9),
          {MedVar::makeConst(0x5000 + Pred, 8)});
    }
    auto &Join = Function.Blocks[2];
    PhiNode Leftover;
    Leftover.Output = Register(30, 3, x86reg::R8);
    Leftover.Args = {{0, Register(30, Edges > 0 ? 4 : 1, x86reg::R8)},
                     {1, Register(30, Edges > 1 ? 5 : 2, x86reg::R8)}};
    PhiNode Node;
    Node.Output = Register(40, 5, x86reg::R9);
    Node.Args = {{0, Register(40, 3, x86reg::R9)},
                 {1, Register(40, 4, x86reg::R9)}};
    Join.Phis = {Leftover, Node};
    if (Float == OneEdge || Float == BothEdges) {
      PhiNode Scalar;
      Scalar.Output = Xmm(5);
      Scalar.Args = {{0, Xmm(3)}, {1, Xmm(Float == BothEdges ? 4 : 2)}};
      Join.Phis.push_back(Scalar);
    }
    Add(2, NdOp::COPY, Register(50, 1, x86reg::RCX),
        {MedVar::makeConst(17, 8)});
    Add(2, NdOp::COPY, Register(60, 1, x86reg::RDX),
        {MedVar::makeConst(29, 8)});
    if (Float == AtCall)
      Add(2, NdOp::INT_ZEXT, Xmm(1), {MedVar::makeConst(0x40000000, 4)});
    if (Float == Copied || Float == Wide) {
      MedVar Temp;
      Temp.Kind = MedVar::Temp;
      Temp.Id = 80;
      Temp.Size = 16;
      Temp.TheArch = Arch::X64;
      if (Float == Copied)
        Add(2, NdOp::INT_ZEXT, Temp, {MedVar::makeConst(0x40000000, 4)});
      else
        Add(2, NdOp::LOAD, Temp, {MedVar::makeConst(0x6000, 8)});
      Add(2, NdOp::COPY, Xmm(1), {Temp});
    }
    if (WrittenForCall)
      Add(2, NdOp::COPY, Register(40, 6, x86reg::R9),
          {MedVar::makeConst(31, 8)});
    const auto Returned = Register(10, 3, x86reg::RAX);
    auto &Call =
        Add(2, NdOp::INDIR_CALL, Returned, {MedVar::makeConst(0x3000, 8)});
    Call.CallSiteId = 3;
    Add(2, NdOp::RETURN, {}, {Returned});
    recoverCallAbi(Function, Arch::X64, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 3u);
    ASSERT_EQ(Function.CallInfos.back().Args.size(), Expected);
    if (Float == AtCall || Float == BothEdges || Float == Copied)
      EXPECT_EQ(Function.CallInfos.back().Args[2].RegOff,
                Edges == 2 ? x86reg::R8 : x86reg::XMM2);
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto High = Converter.convert(Function, Arch::X64);
    unsigned IndirectCalls = 0;
    walkStmts(High.Body, [&](const HighStmt &Statement) {
      forEachExpr(Statement, [&](const ExprPtr &Expression) {
        if (Expression && Expression->Kind == ExprKind::Call &&
            Expression->IsIndirectCall) {
          ++IndirectCalls;
          EXPECT_EQ(Expression->Operands.size(), Expected);
        }
      });
    });
    EXPECT_EQ(IndirectCalls, 1u);
  }
}

TEST(SummarizedCallArguments, ALoopsLastCallPassesItsNextCallbackNothing) {
  // `for (...) { fn_t f = handler; f(17); log(); }` with `f` in the frame at
  // [rsp+0x28], where a sixth argument would lie. RDX comes to the loop's head
  // from the caller on the first turn and from `log` on every other, and
  // nothing sets it for the handler: neither does a write before the loop,
  // which `log` undoes. Only one on each way does.
  for (unsigned Writes : {0, 1, 2}) {
    SCOPED_TRACE(Writes);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "callback_loop";
    Function.CC = CallingConv::Win64;
    Function.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      Function.Blocks[I].Id = I;
      Function.Blocks[I].StartAddr = Function.Entry + 0x20 * I;
    }
    Function.Blocks[0].Succs = {1};
    Function.Blocks[1].Preds = {0, 2};
    Function.Blocks[1].Succs = {2};
    Function.Blocks[2].Preds = {1};
    Function.Blocks[2].Succs = {1, 3};
    Function.Blocks[3].Preds = {2};
    auto Register = [](int Id, int Version, uint64_t Offset) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = Id;
      V.SSAVer = Version;
      V.RegOff = Offset;
      V.Size = 8;
      V.TheArch = Arch::X64;
      return V;
    };
    auto Add = [&](int BlockIndex, NdOp Opcode, MedVar Out,
                   std::initializer_list<MedVar> Inputs) -> MedOp & {
      auto &Block = Function.Blocks[BlockIndex];
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = Block.StartAddr + Block.Ops.size();
      for (const auto &In : Inputs)
        Op.addInput(In);
      Block.Ops.push_back(Op);
      return Block.Ops.back();
    };
    const auto Temporary = [&](int Id) {
      MedVar V = Register(Id, 1, 0);
      V.Kind = MedVar::Temp;
      return V;
    };
    const MedVar Frame = Register(70, 1, x86reg::RSP);
    Add(0, NdOp::INT_SUB, Frame,
        {Register(70, 0, x86reg::RSP), MedVar::makeConst(0x38, 8)});
    // Version -1 is the register as the function was entered.
    const MedVar Before = Register(60, Writes ? 3 : -1, x86reg::RDX);
    if (Writes)
      Add(0, NdOp::COPY, Before, {MedVar::makeConst(29, 8)});
    PhiNode Head;
    Head.Output = Register(60, 4, x86reg::RDX);
    Head.Args = {{0, Before},
                 {2, Register(60, Writes > 1 ? 5 : 2, x86reg::RDX)}};
    Function.Blocks[1].Phis = {Head};
    Add(1, NdOp::INT_ADD, Temporary(80), {Frame, MedVar::makeConst(0x28, 8)});
    Add(1, NdOp::STORE, {}, {Temporary(80), MedVar::makeConst(0x3000, 8)});
    Add(2, NdOp::COPY, Register(50, 1, x86reg::RCX),
        {MedVar::makeConst(17, 8)});
    Add(2, NdOp::LOAD, Temporary(81), {Temporary(80)});
    auto &Handler =
        Add(2, NdOp::INDIR_CALL, Register(10, 1, x86reg::RAX), {Temporary(81)});
    Handler.CallSiteId = 1;
    Function.CallClobbers.push_back({Register(60, 1, x86reg::RDX), 1});
    auto &Log = Add(2, NdOp::CALL, Register(10, 2, x86reg::RAX),
                    {MedVar::makeConst(0x2000, 8)});
    Log.CallSiteId = 2;
    Log.CalleeRegisterArgs = Log.CalleeStackArgs = 0;
    Function.CallClobbers.push_back({Register(60, 2, x86reg::RDX), 2});
    if (Writes > 1)
      Add(2, NdOp::COPY, Register(60, 5, x86reg::RDX),
          {MedVar::makeConst(31, 8)});
    Add(2, NdOp::COND_BR, {},
        {MedVar::makeConst(0x1020, 8), Register(10, 2, x86reg::RAX)});
    Add(3, NdOp::RETURN, {}, {});
    recoverCallAbi(Function, Arch::X64, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 2u);
    EXPECT_EQ(Function.CallInfos.front().Args.size(), Writes > 1 ? 2u : 1u);
  }
}

TEST(SummarizedCallArguments, Win64SetupSurvivesACallBlockSplit) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  for (bool Split : {false, true}) {
    SCOPED_TRACE(Split);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "split_setup";
    Function.CC = CallingConv::Win64;
    Function.Blocks.resize(Split ? 2 : 1);
    MedBlock &Setup = Function.Blocks.front();
    Setup.Id = 0;
    Setup.StartAddr = Function.Entry;
    for (auto Reg : {x86reg::RCX, x86reg::RDX, x86reg::R8, x86reg::R9}) {
      MedOp Move;
      Move.Opcode = NdOp::COPY;
      Move.Addr = Setup.StartAddr + Setup.Ops.size();
      Move.Output.Kind = MedVar::Reg;
      Move.Output.RegOff = Reg;
      Move.Output.Id = static_cast<int>(Setup.Ops.size()) + 1;
      Move.Output.SSAVer = 1;
      Move.Output.Size = 8;
      Move.Output.TheArch = Arch::X64;
      Move.addInput(MedVar::makeConst(10 * Move.Output.Id, 8));
      Setup.Ops.push_back(Move);
    }
    MedBlock &Body = Function.Blocks.back();
    if (Split) {
      Body.Id = 1;
      Body.StartAddr = Function.Entry + 4;
      Body.Preds = {Setup.Id};
      Setup.Succs = {Body.Id};
    }
    // HighIR may extend this recovered prefix with actual setup writes.
    MedCallInfo Info;
    Info.IsIndirect = true;
    Info.BlockId = Body.Id;
    Info.OpIdx = static_cast<int>(Body.Ops.size());
    Info.Args = {MedVar::makeConst(10, 8), MedVar::makeConst(20, 8)};
    Function.CallInfos.push_back(Info);
    MedOp Call;
    Call.Addr = Function.Entry + 4;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.addInput(MedVar::makeConst(0x3000, 8));
    Body.Ops.push_back(Call);
    MedOp Return;
    Return.Addr = Call.Addr + 1;
    Return.Opcode = NdOp::RETURN;
    Body.Ops.push_back(Return);
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto High = Converter.convert(Function, Arch::X64);
    unsigned Calls = 0;
    walkStmts(High.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        if (E && E->Kind == ExprKind::Call && E->IsIndirectCall) {
          ++Calls;
          ASSERT_EQ(E->Operands.size(), 4u);
          for (size_t I = 0; I < E->Operands.size(); ++I) {
            ASSERT_EQ(E->Operands[I]->Kind, ExprKind::Const);
            EXPECT_EQ(E->Operands[I]->ConstVal, 10 * (I + 1));
          }
        }
      });
    });
    EXPECT_EQ(Calls, 1u);
  }
}

TEST(SummarizedCallArguments, IndirectSetupCannotRegrowAClobberedTail) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  const std::array<unsigned, 5> ExpectedArgs{1, 0, 3, 2, 2};
  for (unsigned Variant = 0; Variant < ExpectedArgs.size(); ++Variant) {
    SCOPED_TRACE(Variant);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "trimmed_indirect";
    Function.CC = CallingConv::Win64;
    Function.ReturnType = NdType::makeInt(8, false);
    Function.DefinedReturnBytes = 8;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    auto Register = [](int Id, int Version, uint64_t Offset) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = Id;
      V.SSAVer = Version;
      V.RegOff = Offset;
      V.Size = 8;
      V.TheArch = Arch::X64;
      return V;
    };
    auto Add = [&](NdOp Opcode, MedVar Out,
                   std::initializer_list<MedVar> Inputs) -> MedOp & {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Out;
      Op.Addr = Function.Entry + Block.Ops.size();
      for (const auto &In : Inputs)
        Op.addInput(In);
      Block.Ops.push_back(Op);
      return Block.Ops.back();
    };
    const auto Result = Register(10, 1, x86reg::RAX);
    auto &First = Add(NdOp::CALL, Result, {MedVar::makeConst(0x2000, 8)});
    First.CallSiteId = 1;
    First.CalleeRegisterArgs = 0;
    First.CalleeStackArgs = 0;
    First.CalleeVectorArgs = 0;
    const auto Clobber = Register(20, 1, x86reg::RDX);
    Function.CallClobbers.push_back({Clobber, 1});
    auto Temp = Register(100, 1, 0);
    Temp.Kind = MedVar::Temp;
    Add(NdOp::COPY, Temp, {Clobber});
    // Retain a captured temporary with more than one use. Its source can be
    // unavailable even when the expression builder keeps the local itself.
    Add(NdOp::STORE, {}, {MedVar::makeConst(0x5000, 8), Temp});
    const auto RCXClobber = Register(30, 1, x86reg::RCX);
    Function.CallClobbers.push_back({RCXClobber, 1});
    Add(NdOp::COPY, Register(30, 2, x86reg::RCX),
        {Variant == 1 || Variant == 3 ? RCXClobber : MedVar::makeConst(17, 8)});
    Add(NdOp::COPY, Register(20, 2, x86reg::RDX),
        {Variant == 3 ? MedVar::makeConst(29, 8) : Temp});
    if (Variant == 2)
      Add(NdOp::COPY, Register(40, 1, x86reg::R8), {MedVar::makeConst(29, 8)});
    const auto Returned = Register(10, 2, x86reg::RAX);
    auto &Call =
        Add(NdOp::INDIR_CALL, Returned, {MedVar::makeConst(0x3000, 8)});
    Call.CallSiteId = 2;
    if (Variant == 4)
      Call.CalleeRegisterArgs = 2;
    Add(NdOp::RETURN, {}, {Returned});
    recoverCallAbi(Function, Arch::X64, {}, &Image);
    ASSERT_EQ(Function.CallInfos.size(), 2u);
    ASSERT_EQ(Function.CallInfos.back().Args.size(), ExpectedArgs[Variant]);
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto High = Converter.convert(Function, Arch::X64);
    unsigned ConsumerCalls = 0;
    walkStmts(High.Body, [&](const HighStmt &Statement) {
      forEachExpr(Statement, [&](const ExprPtr &Expression) {
        if (Expression && Expression->Kind == ExprKind::Call &&
            Expression->IsIndirectCall) {
          ++ConsumerCalls;
          EXPECT_EQ(Expression->Operands.size(), ExpectedArgs[Variant]);
        }
      });
    });
    EXPECT_EQ(ConsumerCalls, 1u);
  }
}

TEST(Win64CallContract, ADeclaredRecordResultIsNoFloatTheBodyLeaves) {
  // get(this, result, value) is an MSVC method that returns a four-byte
  // class through the pointer in RDX: it scales value by this->scale,
  // stores the float through the pointer and returns that pointer, the
  // float still in XMM0.  The body alone reads as returning the float; the
  // declaration says the result is a record, which the Microsoft x64
  // convention never returns in XMM0.
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0xD0,             // mov rax, rdx
      0xF3, 0x41, 0x0F, 0x2A, 0xC0, // cvtsi2ss xmm0, r8d
      0xF3, 0x0F, 0x59, 0x01,       // mulss xmm0, [rcx]
      0xF3, 0x0F, 0x11, 0x02,       // movss [rdx], xmm0
      0xC3};                        // ret
  const BinaryImage Img = makeImage(Code, {{Text, "get"}}, {});
  class Declaring : public NullDebugContext {
  public:
    TypeRef Return;
    DebugCallConv Convention = DebugCallConv::Cdecl;
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Text || !Return)
        return std::nullopt;
      auto Scaler = NdType::makeNamedRecord("Scaler", 4);
      Scaler->Passing = NdRecordPassing::Microsoft;
      FunctionSym Function;
      Function.Addr = Text;
      Function.Name = "get";
      Function.CallConv = Convention;
      Function.ReturnType = Return;
      Function.Params = {{"this", NdType::makePtr(Scaler)},
                         {"value", NdType::makeInt(4)}};
      return Function;
    }
  };
  auto Result = NdType::makeNamedRecord("Result", 4);
  Result->Passing = NdRecordPassing::Microsoft;
  auto Vector = NdType::makeNamedRecord("__m128", 16);
  Vector->IsUnion = true;
  Vector->Passing = NdRecordPassing::Microsoft;
  struct Case {
    const char *Name;
    TypeRef Return;
    DebugCallConv Convention;
    bool Float;
  };
  for (const Case &C :
       {Case{"no declaration", nullptr, DebugCallConv::Cdecl, true},
        Case{"record", Result, DebugCallConv::Cdecl, false},
        Case{"integer", NdType::makeInt(4), DebugCallConv::Cdecl, false},
        Case{"float", NdType::makeFloat(4), DebugCallConv::Cdecl, true},
        // The compiler's vector unions come back in XMM0.
        Case{"vector union", Vector, DebugCallConv::Cdecl, true},
        // A convention the debug information does not name, as PDB's
        // vectorcall reads, may return a record of floats in XMM0.
        Case{"unnamed convention", Result, DebugCallConv::Unknown, true}}) {
    SCOPED_TRACE(C.Name);
    Declaring Debug;
    Debug.Return = C.Return;
    Debug.Convention = C.Convention;
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVM" : "HighC");
      llvm::LLVMContext Ctx;
      PipelineOptions Opts;
      Opts.EmitDumpOutput = false;
      Opts.OnlyFunctionEntries = {Text};
      Opts.LiftMode = LLVM;
      Opts.SourceProjection = LLVM;
      const PipelineResult Lifted = Pipeline().run(Img, Ctx, Opts, &Debug);
      ASSERT_TRUE(Lifted.Success) << Lifted.Error;
      ASSERT_EQ(Lifted.MedFuncs.size(), 1u);
      const TypeRef &Returned = Lifted.MedFuncs.front().ReturnType;
      ASSERT_TRUE(Returned);
      EXPECT_EQ(Returned->Kind == NdTypeKind::Float, C.Float)
          << static_cast<int>(Returned->Kind) << " " << Returned->Size;
      if (LLVM || C.Return != Result || C.Convention != DebugCallConv::Cdecl)
        continue;
      // The pointer the method came with is what it hands back.
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      CEmitterOptions COptions;
      COptions.TheArch = Img.Arch;
      COptions.Format = Img.Format;
      COptions.Image = &Img;
      ASSERT_TRUE(HighCEmitter().emit(Lifted.HighFuncs, Out, COptions, &Debug));
      Out.flush();
      EXPECT_NE(Source.find("return result;"), std::string::npos) << Source;
      EXPECT_NE(Source.find("Result* get(Scaler* this, Result* result, "
                            "int32_t value) {"),
                std::string::npos)
          << Source;
    }
  }
}

TEST(Win64CallContract, AMemberWithAnUndeclaredInputBindsItsResultPointer) {
  // get(this, result, value, bias, offset) returns a four-byte class
  // through the pointer in RDX, as an MSVC method does, and also reads XMM3,
  // which its declaration does not give it.  The recovered parameters are
  // one more than the declaration's and its result pointer, the vector
  // register before the stack argument: each still takes the name of the
  // declared parameter that arrives where it does.
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0xD0,             // mov rax, rdx
      0xF3, 0x41, 0x0F, 0x2A, 0xC0, // cvtsi2ss xmm0, r8d
      0xF3, 0x0F, 0x58, 0xC3,       // addss xmm0, xmm3
      0x44, 0x8B, 0x54, 0x24, 0x28, // mov r10d, [rsp+0x28]
      0x45, 0x01, 0xCA,             // add r10d, r9d
      0xF3, 0x41, 0x0F, 0x2A, 0xCA, // cvtsi2ss xmm1, r10d
      0xF3, 0x0F, 0x58, 0xC1,       // addss xmm0, xmm1
      0xF3, 0x0F, 0x59, 0x01,       // mulss xmm0, [rcx]
      0xF3, 0x0F, 0x11, 0x02,       // movss [rdx], xmm0
      0xC3};                        // ret
  const BinaryImage Img = makeImage(Code, {{Text, "get"}}, {});
  class Declaring : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Text)
        return std::nullopt;
      auto Scaler = NdType::makeNamedRecord("Scaler", 4);
      Scaler->Passing = NdRecordPassing::Microsoft;
      auto Result = NdType::makeNamedRecord("Result", 4);
      Result->Passing = NdRecordPassing::Microsoft;
      FunctionSym Function;
      Function.Addr = Text;
      Function.Name = "get";
      Function.CallConv = DebugCallConv::Cdecl;
      Function.ReturnType = Result;
      Function.Params = {{"this", NdType::makePtr(Scaler)},
                         {"value", NdType::makeInt(4)},
                         {"bias", NdType::makeInt(4)},
                         {"offset", NdType::makeInt(4)}};
      return Function;
    }
  } Debug;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Text};
    Opts.LiftMode = LLVM;
    Opts.SourceProjection = LLVM;
    const PipelineResult Lifted = Pipeline().run(Img, Ctx, Opts, &Debug);
    ASSERT_TRUE(Lifted.Success) << Lifted.Error;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    if (LLVM)
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Lifted.LlvmModule, Out, COptions, &Debug, &Img));
    else
      ASSERT_TRUE(HighCEmitter().emit(Lifted.HighFuncs, Out, COptions, &Debug));
    Out.flush();
    // LLVM-C keeps the machine width of an integer it converts.
    const std::string Int = LLVM ? "uint32_t " : "int32_t ";
    EXPECT_NE(Source.find("Scaler* this, Result* result, " + Int + "value, " +
                          Int + "bias, "),
              std::string::npos)
        << Source;
    EXPECT_NE(Source.find(" offset)"), std::string::npos) << Source;
    EXPECT_NE(Source.find("return result;"), std::string::npos) << Source;
    EXPECT_NE(Source.find(" *)result = "), std::string::npos) << Source;
  }
}

TEST(Win64CallContract, ASmallRecordByReferenceBindsItsResultPointer) {
  // get(result, value, bias, flag, offset) is no method. It returns a
  // four-byte class through the pointer in RCX, as its debug information says
  // of the class, and also reads XMM3, which its declaration does not give
  // it. The vector register comes before the stack argument, which keeps the
  // name of the parameter that arrives there.
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0xC8,             // mov rax, rcx
      0xF3, 0x0F, 0x2A, 0xC2,       // cvtsi2ss xmm0, edx
      0xF3, 0x0F, 0x58, 0xC3,       // addss xmm0, xmm3
      0x44, 0x8B, 0x54, 0x24, 0x28, // mov r10d, [rsp+0x28]
      0x45, 0x01, 0xC2,             // add r10d, r8d
      0x45, 0x01, 0xCA,             // add r10d, r9d
      0xF3, 0x41, 0x0F, 0x2A, 0xCA, // cvtsi2ss xmm1, r10d
      0xF3, 0x0F, 0x58, 0xC1,       // addss xmm0, xmm1
      0xF3, 0x0F, 0x11, 0x01,       // movss [rcx], xmm0
      0xC3};                        // ret
  const BinaryImage Img = makeImage(Code, {{Text, "get"}}, {});
  class Declaring : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != Text)
        return std::nullopt;
      auto Result = NdType::makeNamedRecord("Result", 4);
      Result->Passing = NdRecordPassing::ByReference;
      FunctionSym Function;
      Function.Addr = Text;
      Function.Name = "get";
      Function.CallConv = DebugCallConv::Cdecl;
      Function.ReturnType = Result;
      Function.Params = {{"value", NdType::makeInt(4)},
                         {"bias", NdType::makeInt(4)},
                         {"flag", NdType::makeInt(4)},
                         {"offset", NdType::makeInt(4)}};
      return Function;
    }
  } Debug;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Text};
    Opts.LiftMode = LLVM;
    Opts.SourceProjection = LLVM;
    const PipelineResult Lifted = Pipeline().run(Img, Ctx, Opts, &Debug);
    ASSERT_TRUE(Lifted.Success) << Lifted.Error;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    if (LLVM)
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Lifted.LlvmModule, Out, COptions, &Debug, &Img));
    else
      ASSERT_TRUE(HighCEmitter().emit(Lifted.HighFuncs, Out, COptions, &Debug));
    Out.flush();
    // LLVM-C keeps the machine width of an integer it converts.
    const std::string Int = LLVM ? "uint32_t " : "int32_t ";
    EXPECT_NE(Source.find("get(Result* result, " + Int + "value, " + Int +
                          "bias, " + Int + "flag, "),
              std::string::npos)
        << Source;
    EXPECT_NE(Source.find(" offset)"), std::string::npos) << Source;
    EXPECT_NE(Source.find("return result;"), std::string::npos) << Source;
  }
}

/// The C source of both views of the functions at \p Entries of \p Img.
/// Check the caller's objects before a view chooses names or forwards loads.
std::vector<std::pair<const char *, std::string>>
bothViews(const BinaryImage &Img, const std::set<va_t> &Entries,
          const std::vector<FrameRegion> &Objects = {}) {
  std::vector<std::pair<const char *, std::string>> Views;
  for (const bool LLVM : {false, true}) {
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = Entries;
    Opts.LiftMode = LLVM;
    Opts.SourceProjection = LLVM;
    const PipelineResult Lifted = Pipeline().run(Img, Ctx, Opts);
    EXPECT_TRUE(Lifted.Success) << Lifted.Error;
    if (!Objects.empty()) {
      SCOPED_TRACE(LLVM);
      const auto Caller = llvm::find_if(
          Lifted.MedFuncs, [](const MedFunc &F) { return F.Entry == Text; });
      if (Caller == Lifted.MedFuncs.end() || !Caller->ObjectRegions)
        ADD_FAILURE() << "Expected caller frame objects";
      else
        EXPECT_EQ(Caller->ObjectRegions->Regions, Objects);
    }
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions COptions;
    COptions.TheArch = Img.Arch;
    COptions.Format = Img.Format;
    COptions.Image = &Img;
    if (!LLVM)
      EXPECT_TRUE(HighCEmitter().emit(Lifted.HighFuncs, Out, COptions));
    else if (Lifted.LlvmModule)
      EXPECT_TRUE(LLVMCEmitter().emit(*Lifted.LlvmModule, Out, COptions,
                                      nullptr, &Img));
    Out.flush();
    Views.emplace_back(LLVM ? "LLVM-C" : "HighC", std::move(Source));
  }
  return Views;
}

/// A pushed nonvolatile, then a fixed allocation. The save bounds the
/// locals only if both the unwind information and the hidden store agree.
void describeSavedFrame(BinaryImage &Image, va_t Limit, unsigned Bytes) {
  ExceptionFunction EH;
  EH.CodeRange = {Text, Limit};
  EH.Encoding = ExceptionEncoding::X64UnwindV1;
  EH.UnwindVersion = 1;
  EH.PrologueSize = 5;
  UnwindOperation Allocation, Save;
  Allocation.Kind = UnwindOperationKind::AllocateSmall;
  Allocation.CodeOffset = 5;
  Allocation.StackOffset = Bytes;
  Save.Kind = UnwindOperationKind::PushNonVolatile;
  Save.CodeOffset = 1;
  Save.Register = 3;
  EH.UnwindOperations = {Allocation, Save};
  Image.ExceptionMetadata.Functions.push_back(std::move(EH));
  Image.ExceptionMetadata.rebuildIndex();
}

TEST(Win64CallContract, FrameStorageDoesNotImplementTheSameArgumentTwice) {
  // A borrowed two-field record after a fifth argument. Its first word
  // and last word must stay 24 bytes apart. Either the caller or a callee
  // can also read the slot through memory independently of that argument.
  constexpr va_t Reader = Text + 0x50;
  enum Shape { Argument, Reload, Borrow, StackRecord, StackBorrow };
  for (Shape Kind : {Argument, Reload, Borrow, StackRecord, StackBorrow}) {
    SCOPED_TRACE(int(Kind));
    std::vector<uint8_t> Code(0x80, 0xCC);
    std::vector<uint8_t> Caller{
        0x53, 0x48, 0x83, 0xEC, 0x60,          // push rbx; sub rsp,60h
        0xC7, 0x44, 0x24, 0x30, 11,   0, 0, 0, // record[0] = 11
        0xC7, 0x44, 0x24, 0x48, 19,   0, 0, 0, // record[6] = 19
        0x48, 0x8D, 0x4C, 0x24, 0x30,          // rcx = &record
        0xBA, 1,    0,    0,    0,             // edx = 1
        0x41, 0xB8, 2,    0,    0,    0,       // r8d = 2
        0x41, 0xB9, 3,    0,    0,    0,       // r9d = 3
        0xC7, 0x44, 0x24, 0x20, 7,    0, 0, 0, // fifth argument = 7
        0xE8};
    if (Kind == StackRecord || Kind == StackBorrow)
      Caller.insert(Caller.end() - 1, {0x48, 0x89, 0x4C, 0x24, 0x28});
    const auto ToReader = rel32(Text + Caller.size() + 4, Reader);
    Caller.insert(Caller.end(), ToReader.begin(), ToReader.end());
    if (Kind == Reload)
      Caller.insert(Caller.end(), {0x03, 0x44, 0x24, 0x20});
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x60, 0x5B, 0xC3});
    put(Code, Text, Caller);
    std::vector<uint8_t> Sum{
        0x8B, 0x01, 0x03, 0x41, 0x18, // eax = [rcx] + [rcx+24]
        0x01, 0xD0, 0x44, 0x01, 0xC0, 0x44, 0x01, 0xC8, // + edx, r8d, r9d
        0x03, 0x44, 0x24, 0x28};                        // add eax,[rsp+28h]
    if (Kind == Borrow)
      Sum.insert(Sum.end(), {0x03, 0x41, 0xF0}); // add eax,[rcx-16]
    if (Kind == StackRecord || Kind == StackBorrow)
      Sum.insert(Sum.end(), {0x4C, 0x8B, 0x54, 0x24, 0x30, // r10 = sixth
                             0x41, 0x03, 0x42,
                             uint8_t(Kind == StackBorrow ? 0xF0 : 0x18)});
    Sum.push_back(0xC3);
    put(Code, Reader, Sum);
    auto Image =
        makeImage(Code, {{Text, "send_record"}, {Reader, "sum_record"}}, {});
    describeSavedFrame(Image, Text + Caller.size(), 0x60);
    // A caller reload needs the complete word in MedIR. Once it is separate
    // from the borrowed record, LLVM can forward the stored value across
    // the call. Check the regions here and the result below, not whether
    // optimization kept a name for the temporary.
    std::vector<FrameRegion> Objects;
    if (Kind == Reload)
      Objects = {{-72, -68}, {-56, -8}};
    else if (Kind == Argument)
      Objects = {{-56, -8}};
    for (const auto &[Route, Source] :
         bothViews(Image, {Text, Reader}, Objects)) {
      SCOPED_TRACE(Route);
      EXPECT_NE(Source.find("var_m38"), std::string::npos) << Source;
      if (Kind == Argument || Kind == StackRecord) {
        EXPECT_EQ(Source.find("var_m48"), std::string::npos) << Source;
        EXPECT_EQ(Source.find("gap0["), std::string::npos) << Source;
      } else if (Kind == Borrow || Kind == StackBorrow)
        ASSERT_NE(Source.find("var_m48"), std::string::npos) << Source;
      const int Expected = Kind == Argument      ? 43
                           : Kind == StackRecord ? 62
                                                 : 50;
      source_call_execution_test::compileAndRun(
          Source + "\nint main(void) { return (uint32_t)send_record() != " +
              std::to_string(Expected) + "; }\n",
          {"-O2", "-fno-strict-aliasing"});
    }
  }
}

TEST(Win64CallContract, FrameStorageIsIndependentOfListingAnImportStub) {
  // The fifth argument points to the object above the outgoing word.
  // Decompiling the veneer as well does not give it another reader.
  constexpr va_t Thunk = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> Body = {
      0x48, 0x83, 0xEC, 0x38,       // sub rsp,38h
      0x48, 0x8D, 0x44, 0x24, 0x28, // lea rax,[rsp+28h]
      0x48, 0x89, 0x44, 0x24, 0x20, // mov [rsp+20h],rax
      0xE8};                        // call Thunk
  for (uint8_t B : rel32(Text + Body.size() + 4, Thunk))
    Body.push_back(B);
  Body.insert(Body.end(), {0x8B, 0x44, 0x24, 0x28, // mov eax,[rsp+28h]
                           0x48, 0x83, 0xC4, 0x38, 0xC3});
  put(Code, Text, Body);
  put(Code, Thunk, throughSlot(Thunk, slot(0), /*Jump=*/true));
  auto Image = makeImage(Code, {{Text, "wrap"}, {Thunk, "crt_thunk"}},
                         {"__getmainargs"});
  ASSERT_TRUE(Image.recordImportStub(Thunk, 0));
  // Whole-file discovery lists the stub in HighC; lift mode skips
  // import stubs and would reject requesting one as a lift root.
  for (bool Whole : {false, true}) {
    SCOPED_TRACE(Whole);
    std::set<va_t> Entries;
    if (!Whole)
      Entries.insert(Text);
    for (const auto &[Route, Source] :
         bothViews(Image, Entries, {{-16, 0, 16}}))
      EXPECT_NE(body(Source, "wrap").find("__getmainargs("), std::string::npos)
          << Route << "\n"
          << Source;
  }
}

TEST(Win64CallContract, AByteTransferCanEndBeforeTheTopOfTheFrame) {
  // Only half of the destination, or none of it, is read back. Keep
  // all four transferred bytes, not everything up to the return address.
  enum Use { Above, Below, TransferOnly };
  for (Use Which : {Above, Below, TransferOnly}) {
    SCOPED_TRACE(Which);
    const bool Reverse = Which == Below;
    const uint8_t From = Reverse ? 0x48 : 0x20;
    const uint8_t To = Reverse ? 0x20 : 0x48;
    std::vector<uint8_t> Code{0x48, 0x83, 0xEC, 0x78,     // sub rsp,78h
                              0x89, 0x4C, 0x24, From,     // source = ecx
                              0x48, 0x8D, 0x4C, 0x24, To, // rcx = &destination
                              0x48, 0x8D, 0x54, 0x24, From, // rdx = &source
                              0x41, 0xB8, 4,    0,    0,
                              0}; // r8d = sizeof(source)
    const auto Copy = throughSlot(Text + Code.size(), slot(0));
    Code.insert(Code.end(), Copy.begin(), Copy.end());
    if (Which == TransferOnly)
      Code.insert(Code.end(), {0x8B, 0x44, 0x24, From}); // mov eax,[source]
    else
      Code.insert(Code.end(),
                  {0x0F, 0xB7, 0x44, 0x24, To}); // movzx eax,word [destination]
    Code.insert(Code.end(), {0x48, 0x83, 0xC4, 0x78, 0xC3});
    auto Image = makeImage(Code, {{Text, "transfer"}}, {"memmove"});
    // As in the PE loader, bind the pointer word as well as naming
    // the import. The name alone is not a callable storage identity.
    ASSERT_TRUE(Image.recordImportStorageSlot(
        slot(0), "memmove", 0, ImportStorageEvidence::ImportDirectory));
    // Both operands bind to the byte transfer, its return is dead and
    // neither address has another reader. Preserve the entire copy but
    // don't impose an address-value constraint on either operand.
    for (const auto &[Route, Source] :
         bothViews(Image, {Text}, {{-88, -44, 0}})) {
      SCOPED_TRACE(Route);
      // A pointer to the source is not a pointer-sized memory access.
      // An eight-byte member would round the 44-byte record up to 48.
      EXPECT_NE(Source.find(Reverse ? "int32_t var_m30;" : "int32_t var_m58;"),
                std::string::npos)
          << Source;
      const std::string Object =
          llvm::StringRef(Route) == "HighC" ? "stack_storage" : "frame0";
      if (Which == TransferOnly) {
        // The copy is the only access. Its byte member is still named
        // at the call, not left behind a cast of the entire record.
        EXPECT_NE(Source.find("uint8_t var_m30[4];"), std::string::npos)
            << Source;
        EXPECT_NE(Source.find(Object + ".var_m30"), std::string::npos)
            << Source;
      }
      const std::string End = "} " + Object + ";";
      const auto At = Source.find(End);
      ASSERT_NE(At, std::string::npos) << Source;
      std::string Checked = Source;
      Checked.insert(At + End.size(), "\n    _Static_assert(sizeof(" + Object +
                                          ") == 44, \"transfer record\");");
      const std::string Expected =
          Which == TransferOnly ? "0x12345678" : "0x5678";
      source_call_execution_test::compileAndRun(
          Checked +
              "\nint main(void) { return (uint32_t)transfer(0x12345678) != " +
              Expected + "; }\n",
          {"-O2", "-fno-strict-aliasing"});
    }
  }
}

TEST(Win64CallContract, LastIndexedByteCanEndImmediatelyBeforeASave) {
  // Same eight bytes, walked in each direction. A cursor into the last
  // byte doesn't make it a pointer-width read of the following save.
  constexpr va_t Reader = Text + 0x40;
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    std::vector<uint8_t> Code(0x50, 0xCC);
    std::vector<uint8_t> Caller{
        0x53, 0x48, 0x83, 0xEC, 0x60, // push rbx; sub rsp,60h
        0x48, 0xBA, 1,    2,    3,
        4,    5,    6,    7,    8,    // bytes in increasing order
        0x48, 0x89, 0x54, 0x24, 0x58, // [rsp+58h] = rdx
        0xE8};
    const auto ToReader = rel32(Text + Caller.size() + 4, Reader);
    Caller.insert(Caller.end(), ToReader.begin(), ToReader.end());
    const uint8_t Start = Reverse ? 0x5F : 0x58;
    const uint8_t Step = Reverse ? 0xFF : 1;
    const uint8_t Loop[] = {
        0xB9, 8,    0,    0,    0,     0x31, 0xC0, // ecx = 8; eax = 0
        0x48, 0x8D, 0x54, 0x24, Start,             // rdx = first byte visited
        0x44, 0x0F, 0xB6, 0x02,                    // movzx r8d,byte ptr [rdx]
        0x44, 0x01, 0xC0,                          // add eax,r8d
        0x48, 0x83, 0xC2, Step,                    // advance one byte
        0x48, 0xFF, 0xC9, 0x75, 0xF0,              // dec rcx; jnz
        0x48, 0x83, 0xC4, 0x60, 0x5B,  0xC3};
    Caller.insert(Caller.end(), std::begin(Loop), std::end(Loop));
    put(Code, Text, Caller);
    put(Code, Reader, {0x89, 0xC8, 0xC3}); // mov eax,ecx; ret
    auto Image =
        makeImage(Code, {{Text, "sum_bytes"}, {Reader, "identity"}}, {});
    describeSavedFrame(Image, Text + Caller.size(), 0x60);
    for (const auto &[Route, Source] : bothViews(Image, {Text, Reader})) {
      SCOPED_TRACE(Route);
      EXPECT_EQ(Source.find("gap0[104]"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("gap40[8]"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("frame0[120]"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("frame0[72]"), std::string::npos) << Source;
      source_call_execution_test::compileAndRun(
          Source + "\nint main(void) { return sum_bytes(0) != 36; }\n",
          {"-O2", "-fno-strict-aliasing"});
    }
  }
}

TEST(Win64CallContract, FrameStorageKeepsInteriorPointersAndObservedHomes) {
  // The argument points between the words the callee reads. Keep their
  // distance and the address's low bits. Include two different uses of the
  // register home area, one not on a full alignment boundary.
  constexpr va_t Reader = Text + 0x40;
  for (const uint8_t First : {0x20, 0x10, 0x08}) {
    SCOPED_TRACE(unsigned(First));
    std::vector<uint8_t> Code(0x60, 0xCC);
    std::vector<uint8_t> Caller = {0x53,
                                   0x48,
                                   0x83,
                                   0xEC,
                                   0x50, // push rbx; sub rsp,50h
                                   0xC7,
                                   0x44,
                                   0x24,
                                   First,
                                   19,
                                   0,
                                   0,
                                   0, // first = 19
                                   0xC7,
                                   0x44,
                                   0x24,
                                   uint8_t(First + 36),
                                   23,
                                   0,
                                   0,
                                   0,
                                   0x48,
                                   0x8D,
                                   0x4C,
                                   0x24,
                                   uint8_t(First + 8), // rcx = &first + 8
                                   0xE8};
    const auto ToReader = rel32(Text + Caller.size() + 4, Reader);
    Caller.insert(Caller.end(), ToReader.begin(), ToReader.end());
    Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x50, 0x5B, 0xC3});
    put(Code, Text, Caller);
    put(Code, Reader,
        {0x8B, 0x41, 0xF8,   // mov eax,[rcx-8]
         0x03, 0x41, 0x1C,   // add eax,[rcx+28]
         0x83, 0xE1, 0x0F,   // and ecx,15
         0x01, 0xC8, 0xC3}); // add eax,ecx; ret
    auto Image =
        makeImage(Code, {{Text, "use_record"}, {Reader, "read_record"}}, {});
    describeSavedFrame(Image, Text + Caller.size(), 0x50);
    const FrameRegion Object{First - 0x58, -8, 16};
    for (const auto &[Route, Source] :
         bothViews(Image, {Text, Reader}, {Object})) {
      SCOPED_TRACE(Route);
      EXPECT_NE(Source.find("var_m"), std::string::npos) << Source;
      EXPECT_NE(Source.find("_Alignas(16)"), std::string::npos) << Source;
      if (First == 8)
        EXPECT_NE(Source.find("gap0[8]"), std::string::npos) << Source;
      else
        EXPECT_EQ(Source.find("gap0["), std::string::npos) << Source;
      source_call_execution_test::compileAndRun(
          Source + "\nint main(void) { return (uint32_t)use_record() != " +
              std::to_string(42 + ((First + 8) & 15)) + "; }\n",
          {"-O2", "-fno-strict-aliasing"});
    }
  }
}

TEST(Win64CallContract, FrameStorageRequiresABoundedCursor) {
  // The same cursor walks two arrays. A negative stride, a different
  // origin or an unguarded wide decrement admits no such lower bound.
  constexpr va_t Count = Text + 0x50;
  enum Shape { Forward, Backward, OtherOrigin, ZeroEntry };
  for (const Shape Kind : {Forward, Backward, OtherOrigin, ZeroEntry}) {
    SCOPED_TRACE(int(Kind));
    std::vector<uint8_t> Code(0x60, 0xCC);
    put(Code, Text, {0x53, 0x48, 0x83,
                     0xEC, 0x60,       // push rbx; sub rsp,60h
                     0x48, 0x89, 0xCB, // mov rbx,rcx
                     0x89, 0x54, 0x24,
                     0x20, // save index
                     0xC7, 0x44, 0x24,
                     0x38, 0x15, 0x14,
                     0x13, 0x12, 0x48,
                     0x8D, 0x4C, 0x24,
                     0x20, // lea rcx,[rsp+20h]
                     0xE8, 0x32, 0,
                     0,    0, // call get_count
                     0x85, 0xC0, uint8_t(Kind == ZeroEntry ? 0x75 : 0x74),
                     0x21, 0x44, 0x8B,
                     0x4C, 0x24, 0x20, // mov r9d,[rsp+20h]
                     0x49, 0x01, 0xD9, // add r9,rbx
                     0x4C, 0x8D, 0x44,
                     0x24, 0x38,       // lea r8,[rsp+38h]
                     0x49, 0x29, 0xD8, // sub r8,rbx
                     0x89, 0xC2,       // mov edx,eax
                     0x43, 0x8A, 0x0C,
                     0x08,             // mov cl,[r8+r9]
                     0x41, 0x88, 0x09, // mov [r9],cl
                     0x49, 0xFF, uint8_t(Kind == Backward ? 0xC9 : 0xC1),
                     0x48, 0xFF, 0xCA,
                     0x75, 0xF1, // dec rdx; jnz loop
                     0x8B, 0x44, 0x24,
                     0x20, // mov eax,[rsp+20h]
                     0x48, 0x83, 0xC4,
                     0x60, 0x5B, 0xC3});
    if (Kind == OtherOrigin)
      put(Code, Text + 0x2F, {0x4D, 0x29, 0xC8}); // sub r8,r9
    put(Code, Count, {0x8B, 0x01, 0x83, 0xE0, 0x03, 0xC3});
    auto Image =
        makeImage(Code, {{Text, "bounded_record"}, {Count, "get_count"}}, {});
    describeSavedFrame(Image, Text + 0x4D, 0x60);
    // The lower bound excludes the home slots. The count alone does not
    // narrow the upper margin, which ends where the saved register starts.
    std::vector<FrameRegion> Objects;
    if (Kind == Forward)
      Objects.push_back({-72, -8});
    for (const auto &[Route, Source] :
         bothViews(Image, {Text, Count}, Objects)) {
      SCOPED_TRACE(Route);
      EXPECT_NE(Source.find("var_m"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("gap0[") == std::string::npos, Kind == Forward)
          << Source;
      if (Kind != Forward)
        continue;
      source_call_execution_test::compileAndRun(
          Source + R"C(
int main(void) {
  uint8_t out[6] = {0};
  for (unsigned i = 0; i <= 2; ++i)
    if (bounded_record((uintptr_t)out, i) != i) return 1;
  return out[0] || out[1] != 0x14 || out[2] != 0x13 || out[3] != 0x12 ||
         out[4] || out[5];
}
)C",
          {"-O2", "-fno-strict-aliasing"});
    }
  }
}

TEST(Win64CallContract, APointerCallTakesTheWordsAboveItsOwnStackPointer) {
  // MSVC addresses the locals it keeps in the home slots of its arguments
  // from RBP, which it sets before it makes the frame: [rbp+20h] is R8's
  // home, not the fifth argument the call finds 20h above RSP.  Only the
  // words from there on that the code stores are arguments: the locals in
  // the homes, and those of the frame, lie behind one it never sets.
  constexpr va_t Fifth = Text, Homes = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Fifth,
      {0x55,                                        // push rbp
       0x48, 0x8B, 0xEC,                            // mov rbp, rsp
       0x48, 0x83, 0xEC, 0x40,                      // sub rsp, 40h
       0x48, 0xC7, 0x44, 0x24, 0x20, 0x32, 0, 0, 0, // mov [rsp+20h], 50
       0xC7, 0x45, 0x20, 0x07, 0,    0,    0,       // mov [rbp+20h], 7
       0x4C, 0x8D, 0x45, 0x20,                      // lea r8, [rbp+20h]
       0x41, 0xB9, 0x04, 0,    0,    0,             // mov r9d, 4
       0x48, 0x8B, 0x01, 0xFF, 0xD0,                // call [rcx]
       0x8B, 0x4D, 0x20, 0x48, 0x03, 0xC1,          // add rax, [rbp+20h]
       0x48, 0x83, 0xC4, 0x40, 0x5D, 0xC3});        // the frame; ret
  put(Code, Homes,
      {0x55,                                  // push rbp
       0x48, 0x8B, 0xEC,                      // mov rbp, rsp
       0x48, 0x83, 0xEC, 0x40,                // sub rsp, 40h
       0xC7, 0x45, 0x18, 0x07, 0,    0,    0, // mov [rbp+18h], 7
       0xC7, 0x45, 0x28, 0x09, 0,    0,    0, // mov [rbp+28h], 9
       0x48, 0x8D, 0x55, 0x18,                // lea rdx, [rbp+18h]
       0x48, 0x8B, 0x01, 0xFF, 0xD0,          // call [rcx]
       0x8B, 0x4D, 0x18, 0x48, 0x03, 0xC1,    // add rax, [rbp+18h]
       0x48, 0x83, 0xC4, 0x40, 0x5D, 0xC3});  // the frame; ret
  const BinaryImage Img =
      makeImage(Code, {{Fifth, "fifth"}, {Homes, "homes"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Fifth, Homes})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(pointerCallArguments(body(Source, "fifth")), 5) << Source;
    const int Few = pointerCallArguments(body(Source, "homes"));
    EXPECT_TRUE(Few >= 2 && Few <= 4) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
typedef uint64_t (*routine)(void *, uint64_t, uint32_t *, uint64_t, uint64_t);
static uint64_t five(void *t, uint64_t b, uint32_t *c, uint64_t d, uint64_t e) {
  (void)t;
  *c += 1;
  return (e * 10 + d) * 10 + b;
}
static uint64_t two(void *t, uint32_t *b) {
  (void)t;
  *b += 1;
  return 100;
}
int main(void) {
  void *table[1] = {(void *)five};
  if (((uint64_t (*)(void *, uint64_t, uint64_t, uint64_t))fifth)(
          table, 3, 0, 0) != 504 * 10 + 3 + 8)
    return 1;
  table[0] = (void *)two;
  return ((uint64_t (*)(void *, uint64_t, uint64_t, uint64_t))homes)(
             table, 0, 0, 0) != 100 + 8;
}
)",
                                                {Level});
  }
}

TEST(Win64CallContract, APointerCallTakesNoLocalOfItsCaller) {
  // Each routine calls the first entry of the table it is given.  What it
  // stored on every way to the call, one word behind the other from where a
  // callee finds its fifth argument, are the call's stack arguments: not a
  // local there, whose address it passes or which it reads behind the call,
  // nor one further up, nor what another call took.
  constexpr va_t Fifth = Text, Partly = Text + 0x30, Deeper = Text + 0x80,
                 Kept = Text + 0xC0, Earlier = Text + 0xF0,
                 Either = Text + 0x140, Set = Text + 0x1C0,
                 Branches = Text + 0x200, Framed = Text + 0x400,
                 Halves = Text + 0x440;
  constexpr unsigned Choices = 40;
  std::vector<uint8_t> Code(0x500, 0xCC);
  const auto With = [](std::vector<uint8_t> Body,
                       std::initializer_list<std::vector<uint8_t>> More) {
    for (const std::vector<uint8_t> &Part : More)
      Body.insert(Body.end(), Part.begin(), Part.end());
    return Body;
  };
  // call To, behind the first Before bytes of the routine at At.
  const auto Direct = [](va_t At, size_t Before, va_t To) {
    std::vector<uint8_t> Call = {0xE8};
    for (uint8_t B : rel32(At + Before + 5, To))
      Call.push_back(B);
    return Call;
  };
  const std::vector<uint8_t> ThroughTable = {0x48, 0x8B, 0x01, 0xFF, 0xD0};
  // mov edx, 2; mov r8d, 3; mov r9d, 4
  const std::vector<uint8_t> Registers = {
      0xBA, 2, 0, 0, 0, 0x41, 0xB8, 3, 0, 0, 0, 0x41, 0xB9, 4, 0, 0, 0};
  put(Code, Fifth, {0x48, 0x8B, 0x44, 0x24, 0x28, 0xC3}); // its fifth argument
  // RBP is set while the frame is half made, so the local 20h above it lies
  // 60h above the call's stack pointer; the word there is the fifth argument.
  put(Code, Partly,
      With({0x55, 0x48, 0x83, 0xEC, 0x30,             // push rbp; the half
            0x48, 0x8B, 0xEC, 0x48, 0x83, 0xEC, 0x40, // rbp = rsp; the rest
            0x48, 0xC7, 0x44, 0x24, 0x20, 0x32, 0,    0, 0, // mov [rsp+20h], 50
            0xC7, 0x45, 0x20, 0x07, 0,    0,    0},         // mov [rbp+20h], 7
           {Registers, ThroughTable, {0x48, 0x83, 0xC4, 0x70, 0x5D, 0xC3}}));
  // Another way makes a deeper frame: the local is not where the function's
  // frame begins.  mov r9d, 4 sets the last register.
  put(Code, Deeper,
      With({0x48, 0x83, 0xEC, 0x28, 0x85, 0xD2, 0x74, 0x10, // test edx, edx
            0x48, 0x83, 0xEC, 0x40,                         // sub rsp, 40h
            0xC7, 0x44, 0x24, 0x30, 0x01, 0,    0,    0,    // mov [rsp+30h], 1
            0x48, 0x83, 0xC4, 0x40,                         // add rsp, 40h
            0xC7, 0x44, 0x24, 0x20, 0x07, 0,    0,    0,    // mov [rsp+20h], 7
            0x41, 0xB9, 0x04, 0,    0,    0,    0x4C, 0x8D,
            0x44, 0x24, 0x20}, // lea r8, [rsp+20h]
           {ThroughTable, {0x48, 0x83, 0xC4, 0x28, 0xC3}}));
  // mov [rsp+20h], edx; the registers; the call; the local again
  put(Code, Kept,
      With({0x48, 0x83, 0xEC, 0x28, 0x89, 0x54, 0x24, 0x20},
           {Registers,
            ThroughTable,
            {0x8B, 0x4C, 0x24, 0x20, 0x48, 0x03, 0xC1, // add rax, the local
             0x48, 0x83, 0xC4, 0x28, 0xC3}}));
  // mov rbx, rcx; mov [rsp+20h], 50; call Fifth; mov [rsp+28h], 7
  const std::vector<uint8_t> First = {0x53, 0x48, 0x83, 0xEC, 0x40, 0x48,
                                      0x8B, 0xD9, 0x48, 0xC7, 0x44, 0x24,
                                      0x20, 0x32, 0,    0,    0};
  put(Code, Earlier,
      With(First, {Direct(Earlier, First.size(), Fifth),
                   {0xC7, 0x44, 0x24, 0x28, 0x07, 0, 0, 0, 0x48, 0x8B, 0xCB},
                   Registers,
                   ThroughTable,
                   {0x48, 0x83, 0xC4, 0x40, 0x5B, 0xC3}}));
  // Both ways store the fifth argument, and the block behind the ways that
  // choose the fourth stores the sixth.
  put(Code, Either,
      With({0x48, 0x83, 0xEC, 0x48, 0x85, 0xD2, 0x74, 0x0B, 0x48, 0xC7,
            0x44, 0x24, 0x20, 1,    0,    0,    0,    0xEB, 0x09, // [rsp+20h]
            0x48, 0xC7, 0x44, 0x24, 0x20, 2,    0,    0,    0,    0x41,
            0xB9, 5,    0,    0,    0,    0x45, 0x85, 0xC0, 0x74, 0x03,
            0x41, 0xFF, 0xC1, // r9d = 5 + (r8d != 0)
            0x48, 0xC7, 0x44, 0x24, 0x28, 3,    0,    0,    0}, // [rsp+28h]
           {ThroughTable, {0x48, 0x83, 0xC4, 0x48, 0xC3}}));
  // The word behind the fifth argument is unset, and one more behind it is a
  // local.
  put(Code, Set,
      With({0x48, 0x83, 0xEC, 0x48,                      // sub rsp, 48h
            0x48, 0xC7, 0x44, 0x24, 0x20, 0x32, 0, 0, 0, // mov [rsp+20h], 50
            0xC7, 0x44, 0x24, 0x30, 0x07, 0,    0, 0},   // mov [rsp+30h], 7
           {Registers, ThroughTable, {0x48, 0x83, 0xC4, 0x48, 0xC3}}));
  // More blocks than the search for the stores of a gap follows: R9 counts
  // the bits of EDX, and the local is the home of R8, above this frame.
  std::vector<uint8_t> Counted = {0x55, 0x48, 0x8B, 0xEC, 0x48, 0x83, 0xEC,
                                  0x40, 0x45, 0x33, 0xC9, 0x45, 0x33, 0xC0};
  for (unsigned K = 0; K < Choices; ++K) {
    Counted.insert(Counted.end(), {0xF7, 0xC2}); // test edx, 1 << K
    for (unsigned B = 0; B < 4; ++B)
      Counted.push_back(uint8_t((1u << K % 32) >> (8 * B)));
    // je; inc r9d
    Counted.insert(Counted.end(), {0x74, 0x03, 0x41, 0xFF, 0xC1});
  }
  put(Code, Branches,
      With(Counted, {{0xC7, 0x45, 0x20, 0x07, 0, 0, 0}, // mov [rbp+20h], 7
                     ThroughTable,
                     {0x48, 0x83, 0xC4, 0x40, 0x5D, 0xC3}}));
  // RBP points at the fifth argument.
  put(Code, Framed,
      With({0x55, 0x48, 0x83, 0xEC, 0x30,           // push rbp; 30h
            0x48, 0x8D, 0x6C, 0x24, 0x20,           // lea rbp, [rsp+20h]
            0x48, 0xC7, 0x45, 0x00, 0x32, 0, 0, 0}, // mov [rbp], 50
           {Registers, ThroughTable, {0x48, 0x83, 0xC4, 0x30, 0x5D, 0xC3}}));
  // Two locals share the word, and only the upper is read again.
  put(Code, Halves,
      With({0x48, 0x83, 0xEC, 0x28,                // sub rsp, 28h
            0xC7, 0x44, 0x24, 0x20, 0x07, 0, 0, 0, // mov [rsp+20h], 7
            0x89, 0x54, 0x24, 0x24},               // mov [rsp+24h], edx
           {Registers,
            ThroughTable,
            {0x8B, 0x4C, 0x24, 0x24, 0x48, 0x03, 0xC1, // add rax, the upper
             0x48, 0x83, 0xC4, 0x28, 0xC3}}));

  const BinaryImage Img = makeImage(Code,
                                    {{Fifth, "fifth"},

                                     {Partly, "partly"},
                                     {Deeper, "deeper"},
                                     {Kept, "kept"},
                                     {Earlier, "earlier"},
                                     {Either, "either"},

                                     {Set, "set"},
                                     {Branches, "branches"},
                                     {Framed, "framed"},
                                     {Halves, "halves"}},
                                    {});
  for (const auto &[View, Source] :
       bothViews(Img, {Fifth, Partly, Deeper, Kept, Earlier, Either, Set,
                       Branches, Framed, Halves})) {
    SCOPED_TRACE(View);
    for (const auto &[Name, Arguments] :
         {std::pair("partly", 5), std::pair("deeper", 4), std::pair("kept", 4),
          std::pair("earlier", 4), std::pair("either", 6), std::pair("set", 5),
          std::pair("branches", 4), std::pair("framed", 5),
          std::pair("halves", 4)})
      EXPECT_EQ(pointerCallArguments(body(Source, Name)), Arguments)
          << Name << "\n"
          << body(Source, Name);
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
static uint64_t five(void *t, uint32_t n, uint32_t c, uint32_t d, uint64_t e) {
  (void)t;
  return (((e * 10) + d) * 10 + c) * 10 + n;
}
static uint64_t four(void *t, uint32_t n, uint32_t c, uint32_t d) {
  (void)t;
  return (d * 10 + c) * 10 + n;
}
static uint64_t counts(void *t, uint32_t n, uint32_t *c, uint32_t d) {
  (void)t, (void)n;
  return ++*c * 10 + d;
}
static uint64_t last(void *t, uint32_t n, uint32_t c, uint32_t d, uint64_t e,
                     uint64_t f) {
  (void)t, (void)n, (void)c;
  return (e * 10 + f) * 10 + d;
}
#define ASK(F, ...) ((uint64_t (*)())(void *)F)(table, __VA_ARGS__)
int main(void) {
  void *table[1] = {(void *)five};
  if (ASK(partly, 0ull) != 50432 || ASK(set, 0ull) != 50432 ||
      ASK(framed, 0ull) != 50432)
    return 1;
  table[0] = (void *)counts;
  if (ASK(deeper, 0ull) != 84 || ASK(deeper, 1ull) != 84) return 2;
  table[0] = (void *)last;
  if (ASK(either, 1ull, 0ull) != 135 || ASK(either, 0ull, 1ull) != 236)
    return 3;
  table[0] = (void *)four;
  if (ASK(kept, 1000ull) != 1432 || ASK(earlier, 0ull) != 432 ||
      ASK(halves, 1000ull) != 1432)
    return 4;
  // Bit 0 counts twice, bit 8 once.
  return ASK(branches, 0x101ull) != 557 || ASK(branches, 0ull) != 0 ? 5 : 0;
}
)",
                                                {Level});
  }
}

TEST(Win64CallContract, ACallThroughAChangedVariableTellsItsSetupFromTheRest) {
  // The first routine of an entry ignores its arguments, or reads a fifth.
  // A call through the entry passes neither the register that holds the
  // routine, nor what an earlier call left, but that call's floating result
  // where it sets a later argument.  A position whose two registers are both
  // set, as for a variadic routine, holds the integer.  Behind a full bank
  // it passes every word its caller stores.
  constexpr va_t Slot = 0x140004000;
  constexpr va_t Ignores = Text, One = Text + 0x10, Fifth = Text + 0x20,
                 Real = Text + 0x30, Install = Text + 0x40,
                 Target = Text + 0x60, Result = Text + 0x80,
                 Nothing = Text + 0xA0, Both = Text + 0xC0, Left = Text + 0xE0,
                 Sixth = Text + 0x100;
  std::vector<uint8_t> Code(0x130, 0xCC);
  put(Code, Ignores, {0x31, 0xC0, 0xC3});           // xor eax, eax; ret
  put(Code, One, {0x8B, 0xC1, 0xC3});               // mov eax, ecx; ret
  put(Code, Fifth, {0x8B, 0x44, 0x24, 0x28, 0xC3}); // mov eax, [rsp+28h]; ret
  put(Code, Real, {0xF2, 0x0F, 0x10, 0x01, 0xC3});  // movsd xmm0, [rcx]; ret
  const auto Add = [&](std::vector<uint8_t> &Body, va_t At,
                       std::initializer_list<uint8_t> Bytes, va_t To) {
    Body.insert(Body.end(), Bytes);
    for (uint8_t B : rel32(At + Body.size() + 4, To))
      Body.push_back(B);
  };
  const auto End = [&](std::vector<uint8_t> &Body, va_t At,
                       std::initializer_list<uint8_t> Bytes) {
    Body.insert(Body.end(), Bytes);
    put(Code, At, Body);
  };
  std::vector<uint8_t> Body;
  Add(Body, Install, {0x48, 0x89, 0x0D}, Slot); // mov [entry], rcx, twice
  Add(Body, Install, {0x48, 0x89, 0x0D}, Slot + 8);
  End(Body, Install, {0xC3});
  // sub rsp, 28h; mov edx, 2; mov r9, [entry]; call r9
  Body = {0x48, 0x83, 0xEC, 0x28, 0xBA, 2, 0, 0, 0};
  Add(Body, Target, {0x4C, 0x8B, 0x0D}, Slot);
  End(Body, Target, {0x41, 0xFF, 0xD1, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  // push rbx; sub rsp, 20h; mov rbx, rcx; call real; movsd xmm1, [rbx+8]
  Body = {0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
  Add(Body, Result, {0xE8}, Real);
  Add(Body, Result, {0xF2, 0x0F, 0x10, 0x4B, 0x08, 0xFF, 0x15}, Slot);
  End(Body, Result, {0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
  // sub rsp, 28h; call real; call [entry]
  Body = {0x48, 0x83, 0xEC, 0x28};
  Add(Body, Nothing, {0xE8}, Real);
  Add(Body, Nothing, {0xFF, 0x15}, Slot);
  End(Body, Nothing, {0x48, 0x83, 0xC4, 0x28, 0xC3});
  // sub rsp, 28h; movsd xmm1, [rcx+8]; movq rdx, xmm1; call [entry]
  Body = {0x48, 0x83, 0xEC, 0x28};
  Add(Body, Both,
      {0xF2, 0x0F, 0x10, 0x49, 0x08, 0x66, 0x48, 0x0F, 0x7E, 0xCA, 0xFF, 0x15},
      Slot);
  End(Body, Both, {0x48, 0x83, 0xC4, 0x28, 0xC3});
  // sub rsp, 28h; call one; mov r8d, 3; call [entry]
  Body = {0x48, 0x83, 0xEC, 0x28};
  Add(Body, Left, {0xE8}, One);
  Add(Body, Left, {0x41, 0xB8, 3, 0, 0, 0, 0xFF, 0x15}, Slot);
  End(Body, Left, {0x48, 0x83, 0xC4, 0x28, 0xC3});
  // mov dword [rsp+28h], 6; mov dword [rsp+20h], 5; mov r9d, 4; mov r8d, 3
  Body = {0x48, 0x83, 0xEC, 0x38, 0xC7, 0x44, 0x24, 0x28, 6,    0, 0, 0, 0xC7,
          0x44, 0x24, 0x20, 5,    0,    0,    0,    0x41, 0xB9, 4, 0, 0, 0};
  Add(Body, Sixth, {0x41, 0xB8, 3, 0, 0, 0, 0xFF, 0x15}, Slot + 8);
  End(Body, Sixth, {0x48, 0x83, 0xC4, 0x38, 0xC3});

  BinaryImage Img = makeImage(Code,
                              {{Ignores, "ignores"},
                               {One, "one"},
                               {Fifth, "fifth"},
                               {Real, "real"},
                               {Install, "install"},
                               {Target, "target"},
                               {Result, "result"},
                               {Nothing, "nothing"},
                               {Both, "both"},
                               {Left, "left"},
                               {Sixth, "sixth"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 16;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  for (const va_t Routine : {Ignores, Fifth}) {
    Img.CodePtrRelocSlots.insert(Slot + Data.Data.size());
    for (unsigned B = 0; B < 8; ++B)
      Data.Data.push_back(static_cast<uint8_t>(Routine >> (8 * B)));
  }
  Img.Segments.push_back(std::move(Data));

  for (const auto &[View, Source] :
       bothViews(Img, {Ignores, One, Fifth, Real, Install, Target, Result,
                       Nothing, Both, Left, Sixth})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    for (const auto &[Name, Arguments] :
         {std::pair("target", 2), std::pair("result", 2),
          std::pair("nothing", 0), std::pair("both", 2), std::pair("left", 3),
          std::pair("sixth", 6)})
      EXPECT_EQ(pointerCallArguments(body(Source, Name)), Arguments)
          << Name << "\n"
          << body(Source, Name);
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + R"(
static uint64_t seen;
static uint64_t two(uint32_t a, uint32_t b) { return a * 1000u + b; }
static uint64_t high(uint64_t a, uint64_t b) { (void)a; return b >> 32; }
static uint64_t third(uint64_t a, uint64_t b, uint32_t c) {
  return a + b + c;
}
static uint64_t reals(double a, double b) {
  seen = (uint64_t)(a * 8 + b * 2);
  return 0;
}
static uint64_t six(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e,
                    uint32_t f) {
  return a + 10 * (b + 10 * (c + 10 * (d + 10 * (e + 10ull * f))));
}
#define ASK(F, ...) (uint32_t)((uint64_t (*)())(void *)F)(__VA_ARGS__)
#define USE(F) ((void (*)(void *))(void *)install)((void *)F)
int main(void) {
  double pair[2] = {1.5, 2.5};
  (void)reals;
  USE(two);
  if (ASK(target, 7) != 7002) return 1;
  USE(high);
  if (ASK(both, pair) != 0x40040000) return 2;
  USE(third);
  if (ASK(left, 5) != 3) return 3;
#ifdef FLOATS
  USE(reals);
  (void)ASK(result, pair);
  if (seen != 17) return 4;
#endif
  USE(six);
  return ASK(sixth, 1, 2) != 654321 ? 5 : 0;
}
)",
          // HighC's pointer has no prototype, so its calls pass a floating
          // argument as the integer its register holds.
          {Level, "-std=gnu17", "-Wno-deprecated-non-prototype",
           View == std::string("LLVM-C") ? "-DFLOATS" : "-UFLOATS"});
  }
}

TEST(Win64CallContract,
     ACallThroughAChangedVariableKeepsTheWordsItsFirstReads) {
  // The program starts the variable at a routine that reads five arguments.
  // A caller that stores no fifth one still passes five, the last unknown,
  // and one that uses the word it stores there passes that.
  constexpr va_t Slot = 0x140004000;
  constexpr va_t Reads = Text, Install = Text + 0x10, Unset = Text + 0x20,
                 Again = Text + 0x40;
  std::vector<uint8_t> Code(0x70, 0xCC);
  put(Code, Reads,
      {0x8B, 0x44, 0x24, 0x28, 0x44, 0x01, 0xC8, 0xC3}); // [rsp+28h] + r9d
  std::vector<uint8_t> Stores = {0x48, 0x89, 0x0D};      // mov [slot], rcx; ret
  for (uint8_t B : rel32(Install + 7, Slot))
    Stores.push_back(B);
  Stores.push_back(0xC3);
  put(Code, Install, Stores);
  // sub rsp, 28h; mov r9d, 4; the setup; call [slot]; what follows it; ret
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup,
                         const std::vector<uint8_t> &Behind) {
    std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28, 0x41,
                                 0xB9, 4,    0,    0,    0};
    Body.insert(Body.end(), Setup.begin(), Setup.end());
    const auto Call = throughSlot(At + Body.size(), Slot);
    Body.insert(Body.end(), Call.begin(), Call.end());
    Body.insert(Body.end(), Behind.begin(), Behind.end());
    Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, At, Body);
  };
  Calls(Unset, {}, {});
  Calls(Again, {0xC7, 0x44, 0x24, 0x20, 7, 0, 0, 0}, // mov [rsp+20h], 7
        {0x03, 0x44, 0x24, 0x20});                   // add eax, [rsp+20h]
  BinaryImage Img = makeImage(Code,
                              {{Reads, "reads"},
                               {Install, "install"},
                               {Unset, "unset"},
                               {Again, "again"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 8;
  Data.Data.resize(Data.Size);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  for (unsigned B = 0; B < 8; ++B)
    Data.Data[B] = static_cast<uint8_t>(Reads >> (8 * B));
  Img.CodePtrRelocSlots.insert(Slot);
  Img.Segments.push_back(std::move(Data));
  for (const auto &[View, Source] :
       bothViews(Img, {Reads, Install, Unset, Again})) {
    SCOPED_TRACE(View);
    const std::string Caller = body(Source, "unset");
    EXPECT_EQ(pointerCallArguments(Caller), 5) << Caller;
    EXPECT_NE(Caller.find("__builtin_trap"), std::string::npos) << Caller;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  return (uint32_t)((uint64_t (*)())(void *)again)(1, 2, 3) != 4 + 7 + 7;
}
)",
                                                {Level});
  }
}

TEST(Win64CallContract, APointerCallTakesTheWordsItsCallerStores) {
  // Each routine calls the first entry of the table it is given, most of them
  // with five arguments: the fifth is a word stored before a write through
  // another pointer, or in a block above the call's, or pushed, or changed in
  // place, or one below a local.  A local on its own is none, though it lies
  // above where the fifth would be, or there, or there and beyond, as a
  // record the table has the address of, or a vector read at once, or a word
  // beside another that nothing reads, or holds the routine to call.
  constexpr va_t Behind = Text, Above = Text + 0x30, Pushed = Text + 0x60,
                 Changed = Text + 0x90, Apart = Text + 0xC0,
                 Alone = Text + 0x100, Lent = Text + 0x140,
                 Vector = Text + 0x180, Kept = Text + 0x1C0,
                 Through = Text + 0x1F0, Beside = Text + 0x210;
  std::vector<uint8_t> Code(0x250, 0xCC);
  const auto With = [](std::vector<uint8_t> Body,
                       std::initializer_list<std::vector<uint8_t>> More) {
    for (const std::vector<uint8_t> &Part : More)
      Body.insert(Body.end(), Part.begin(), Part.end());
    return Body;
  };
  // mov edx, 2; mov r8d, 3; mov r9d, 4; call [rcx]
  const std::vector<uint8_t> Call = {
      0xBA, 2,    0, 0, 0, 0x41, 0xB8, 3,    0,    0,    0,
      0x41, 0xB9, 4, 0, 0, 0,    0x48, 0x8B, 0x01, 0xFF, 0xD0};
  const std::vector<uint8_t> Fifty = {0x48, 0xC7, 0x44, 0x24, 0x20,
                                      0x32, 0,    0,    0}; // mov [rsp+20h], 50
  put(Code, Behind,
      With({0x48, 0x83, 0xEC, 0x38}, // sub rsp, 38h
           {Fifty,
            {0x89, 0x51, 0x08}, // mov [rcx+8], edx
            Call,
            {0x48, 0x83, 0xC4, 0x38, 0xC3}}));
  put(Code, Above,
      With({0x48, 0x83, 0xEC, 0x28}, // sub rsp, 28h
           {Fifty,
            {0x31, 0xC0, 0x85, 0xD2, 0x74, 0x16}, // test edx, edx
            Call,
            {0x48, 0x83, 0xC4, 0x28, 0xC3}}));
  put(Code, Pushed,
      With({0x6A, 0x32, 0x48, 0x83, 0xEC, 0x20}, // push 50; sub rsp, 20h
           {Call, {0x48, 0x83, 0xC4, 0x28, 0xC3}}));
  put(Code, Changed,
      With({0x48, 0x83, 0xEC, 0x28,        // sub rsp, 28h
            0x48, 0x89, 0x54, 0x24, 0x20,  // mov [rsp+20h], rdx
            0x83, 0x4C, 0x24, 0x20, 0x02}, // or [rsp+20h], 2
           {Call, {0x48, 0x83, 0xC4, 0x28, 0xC3}}));
  put(Code, Apart,
      With({0x48, 0x83, 0xEC, 0x38}, // sub rsp, 38h
           {Fifty,
            {0x48, 0x89, 0x54, 0x24, 0x30}, // mov [rsp+30h], rdx
            Call,
            {0x48, 0x03, 0x44, 0x24, 0x30, // add rax, [rsp+30h]
             0x48, 0x83, 0xC4, 0x38, 0xC3}}));
  put(Code, Alone,
      {0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x54, 0x24, 0x20, // [rsp+20h] = rdx
       0x48, 0x89, 0x54, 0x24, 0x30,                         // [rsp+30h] = rdx
       0xBA, 2,    0,    0,    0,    0x48, 0x8B, 0x01, 0xFF,
       0xD0, 0x48, 0x03, 0x44, 0x24, 0x30, // add rax, [rsp+30h]
       0xFF, 0x74, 0x24, 0x20, 0x59,       // push [rsp+20h]; pop rcx
       0x48, 0x01, 0xC8, 0x48, 0x83, 0xC4, 0x38, 0xC3}); // add rax, rcx
  put(Code, Kept,
      {0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x54, 0x24, 0x20, // [rsp+20h] = rdx
       0xBA, 2,    0,    0,    0,    0x48, 0x8B, 0x01, 0xFF,
       0xD0, 0x48, 0x8B, 0x4C, 0x24, 0x20,               // mov rcx, [rsp+20h]
       0x48, 0x89, 0x44, 0x24, 0x20,                     // mov [rsp+20h], rax
       0x48, 0x01, 0xC8, 0x48, 0x83, 0xC4, 0x38, 0xC3}); // add rax, rcx
  put(Code, Lent,
      {0x48, 0x83, 0xEC, 0x38, 0x48, 0x8D, 0x44, 0x24, 0x20, // rax = rsp + 20h
       0x48, 0x89, 0x41, 0x08,                               // [rcx+8] = rax
       0xC7, 0x44, 0x24, 0x20, 0x07, 0,    0,    0,          // [rsp+20h] = 7
       0xC7, 0x44, 0x24, 0x28, 0x01, 0,    0,    0,          // [rsp+28h] = 1
       0xC7, 0x44, 0x24, 0x2C, 0x05, 0,    0,    0,          // [rsp+2Ch] = 5
       0xBA, 2,    0,    0,    0,    0x48, 0x8B, 0x01, 0xFF,
       0xD0, 0x48, 0x83, 0xC4, 0x38, 0xC3});
  put(Code, Through,
      {0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0x54, 0x24, 0x20, // [rsp+20h] = rdx
       0xBA, 2,    0,    0,    0,    0xFF, 0x54, 0x24, 0x20, // call [rsp+20h]
       0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Beside,
      With({0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xD3, // push rbx; 30h
            0x48, 0x89, 0x54, 0x24, 0x20,                   // [rsp+20h] = rdx
            0x48, 0x89, 0x54, 0x24, 0x28}, // [rsp+28h] = rbx = rdx
           {Call,
            {0x48, 0x03, 0x44, 0x24, 0x20, // add rax, [rsp+20h]
             0x48, 0x01, 0xD8,             // add rax, rbx
             0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3}}));
  put(Code, Vector,
      {0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x54, 0x24, 0x20, // [rsp+20h] = rdx
       0x48, 0x89, 0x54, 0x24, 0x28,                         // [rsp+28h] = rdx
       0xBA, 2,    0,    0,    0,    0x48, 0x8B, 0x01, 0xFF,
       0xD0, 0x0F, 0x10, 0x44, 0x24, 0x20,               // movups xmm0, it
       0x0F, 0x12, 0xC0, 0x66, 0x48, 0x0F, 0x7E, 0xC1,   // rcx = its top
       0x48, 0x01, 0xC8, 0x48, 0x83, 0xC4, 0x38, 0xC3}); // add rax, rcx
  const BinaryImage Img = makeImage(Code,
                                    {{Behind, "behind"},
                                     {Above, "above"},
                                     {Pushed, "pushed"},
                                     {Changed, "changed"},
                                     {Apart, "apart"},
                                     {Alone, "alone"},
                                     {Lent, "lent"},
                                     {Vector, "vector"},
                                     {Kept, "kept"},
                                     {Through, "through"},
                                     {Beside, "beside"}},
                                    {});
  for (const auto &[View, Source] :
       bothViews(Img, {Behind, Above, Pushed, Changed, Apart, Alone, Lent,
                       Vector, Kept, Through, Beside})) {
    SCOPED_TRACE(View);
    for (const auto &[Name, Arguments] :
         {std::pair("behind", 5), std::pair("above", 5), std::pair("pushed", 5),
          std::pair("changed", 5), std::pair("apart", 5), std::pair("alone", 2),
          std::pair("lent", 2), std::pair("vector", 2), std::pair("kept", 2),
          std::pair("through", 2), std::pair("beside", 4)})
      EXPECT_EQ(pointerCallArguments(body(Source, Name)), Arguments)
          << Name << "\n"
          << body(Source, Name);
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
static uint64_t five(void *t, uint32_t n, uint32_t c, uint32_t d, uint64_t e) {
  (void)t;
  return (((e * 10) + d) * 10 + c) * 10 + n;
}
static uint64_t two(void *t, uint32_t n) { (void)t; return n; }
static uint64_t reads(void *t, uint32_t n) {
  const uint32_t *kept = ((uint32_t **)t)[1];
  return (kept[0] + kept[2] + kept[3]) * 10 + n;
}
#define ASK(F, ...) ((uint64_t (*)())(void *)F)(table, __VA_ARGS__)
int main(void) {
  void *table[2] = {(void *)five, 0};
  if (ASK(behind, 6ull) != 50432 || *(uint32_t *)&table[1] != 6) return 1;
  if (ASK(above, 1ull) != 50432 || ASK(above, 0ull) != 0) return 2;
  if (ASK(pushed, 0ull) != 50432 || ASK(apart, 1000ull) != 51432) return 3;
  if (ASK(changed, 9ull) != 11432) return 4;
  table[0] = (void *)two;
  if (ASK(alone, 1000ull) != 2002 || ASK(vector, 1000ull) != 1002) return 5;
  if (ASK(kept, 1000ull) != 1002 || ASK(through, two) != 2) return 6;
  if (ASK(beside, 1000ull) != 2002) return 8;
  table[0] = (void *)reads;
  return ASK(lent, 0ull) != 132 ? 7 : 0;
}
)",
                                                {Level});
  }
}

TEST(Win64CallContract, APointerCallTakesWordsADeclaredCallTookBefore) {
  // t->kind = 1; ObReferenceObjectByHandle(h, 0, 0, 0, &object, 0); and then
  // t->five(t, 2, 3, 4, 50): the first call's declaration reads its fifth and
  // sixth argument from the words where the second finds its fifth, behind a
  // store that may change them.
  std::vector<uint8_t> Body = {
      0x53, 0x48, 0x83, 0xEC, 0x40,                   // push rbx; sub rsp, 40h
      0x48, 0x89, 0xCB, 0x48, 0x89, 0xD1,             // rbx = rcx; rcx = rdx
      0x31, 0xD2, 0x45, 0x31, 0xC0, 0x45, 0x31, 0xC9, // edx = r8d = r9d = 0
      0x48, 0x8D, 0x44, 0x24, 0x30,                   // lea rax, [rsp+30h]
      0x48, 0x89, 0x44, 0x24, 0x20,                   // mov [rsp+20h], rax
      0x48, 0xC7, 0x44, 0x24, 0x28, 0,    0,    0,    0, // mov [rsp+28h], 0
      0xC7, 0x43, 0x08, 1,    0,    0,    0};            // mov dword [rbx+8], 1
  const auto Declared = throughSlot(Text + Body.size(), slot(0));
  Body.insert(Body.end(), Declared.begin(), Declared.end());
  Body.insert(Body.end(), {0x48, 0xC7, 0x44, 0x24, 0x20, 50,
                           0,    0,    0, // mov [rsp+20h], 50
                           0xBA, 2,    0,    0,    0,    0x41,
                           0xB8, 3,    0,    0,    0, // edx = 2; r8d = 3
                           0x41, 0xB9, 4,    0,    0,    0,
                           0x48, 0x89, 0xD9,             // r9d = 4; rcx = rbx
                           0x48, 0x8B, 0x03, 0xFF, 0xD0, // call [rbx]
                           0x48, 0x83, 0xC4, 0x40, 0x5B, 0xC3});
  BinaryImage Img =
      makeImage(Body, {{Text, "both"}}, {"ObReferenceObjectByHandle"});
  Img.Imports.front().Module = "ntoskrnl.exe";
  for (const auto &[View, Source] : bothViews(Img, {Text}))
    EXPECT_EQ(pointerCallArguments(body(Source, "both")), 5) << View << "\n"
                                                             << Source;
}

TEST(Win64CallContract, AnImportsCallPassesNoParameterItNeverSet) {
  // for (; n; ++list, --n) settle(*list, 0);  return last;  R8 brings a
  // parameter nothing reads on the first turn, and what `settle` left there on
  // every other: an import nothing describes takes neither.
  constexpr va_t Loop = Text + 0x10;
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, Text,
      {0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x20, // push rbx, rsi, rdi; 20h
       0x48, 0x89, 0xCE, 0x89, 0xD7,             // rsi = rcx; edi = edx
       0x4C, 0x89, 0xCB, 0x90,                   // rbx = r9
       0x48, 0x8B, 0x0E, 0x31, 0xD2});           // rcx = [rsi]; edx = 0
  put(Code, Loop + 5, throughSlot(Loop + 5, slot(0))); // call [settle]
  put(Code, Loop + 11,
      {0x48, 0x83, 0xC6, 0x08, 0x83, 0xEF, 0x01, 0x75, 0xEC, // rsi += 8; jne
       0x48, 0x89, 0xD8, 0x48, 0x83, 0xC4, 0x20, 0x5F, 0x5E, 0x5B, 0xC3});
  const BinaryImage Img = makeImage(Code, {{Text, "all"}}, {"fixture_settle"});
  for (const auto &[View, Source] : bothViews(Img, {Text})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(callArguments(body(Source, "all"), "fixture_settle"), 2)
        << Source;
  }
}

TEST(Win64CallContract, APointerCallPassesWhatEveryWayToItSets) {
  // `for (i = 0; i < n; ++i) sum += each(i)`, first with its locals in the
  // frame, one of them where a callee finds its fifth argument, then with
  // them in registers.  RDX brings `n` on the first turn and what `each` left
  // on every other.
  constexpr va_t Turns = Text, Rolled = Text + 0x50;
  // int x = next(3); return each(x);  `x` lies there too, and is read again
  // before the call.
  constexpr va_t Next = Text + 0x80, Before = Text + 0x90;
  // t->fourth(t, n, c, c ? 6 : 5): the call's block writes no register.
  constexpr va_t Joined = Text + 0xC0;
  // The same with whole registers loaded, the last one's first write on a way
  // among them, and one that only one way sets, which no callee can read.
  constexpr va_t Loaded = Text + 0x180, Arms = Text + 0x1A0,
                 OneWay = Text + 0x1C0;
  // Result Outer::get() { return inner->get(); }: the buffer for the result
  // stays in RDX, also where the call stands behind `if (inner)`.
  constexpr va_t Buffer = Text + 0xE0, Guarded = Text + 0x150;
  // Both ways load RDX for the target alone.  Then a parameter is only used:
  // it stays in R9, but nothing set it for the call, which the local above
  // the four home slots does not show either.
  constexpr va_t Methods = Text + 0x100, Unused = Text + 0x120;
  std::vector<uint8_t> Code(0x1E0, 0xCC);
  put(Code, Turns,
      {0x89, 0x54, 0x24, 0x10,                   // mov [rsp+10h], edx
       0x48, 0x89, 0x4C, 0x24, 0x08,             // mov [rsp+8], rcx
       0x48, 0x83, 0xEC, 0x38,                   // sub rsp, 38h
       0xC7, 0x44, 0x24, 0x24, 0,    0,    0, 0, // mov [rsp+24h], 0
       0xC7, 0x44, 0x24, 0x20, 0,    0,    0, 0, // mov [rsp+20h], 0
       0xEB, 0x0A,                               // jmp to the test
       0x8B, 0x44, 0x24, 0x20, 0xFF, 0xC0,       // mov eax, [rsp+20h]; inc eax
       0x89, 0x44, 0x24, 0x20,                   // mov [rsp+20h], eax
       0x8B, 0x44, 0x24, 0x48,                   // mov eax, [rsp+48h]
       0x39, 0x44, 0x24, 0x20, 0x7D, 0x14,       // cmp [rsp+20h], eax; jge
       0x8B, 0x4C, 0x24, 0x20,                   // mov ecx, [rsp+20h]
       0xFF, 0x54, 0x24, 0x40,                   // call [rsp+40h]
       0x8B, 0x4C, 0x24, 0x24, 0x01, 0xC1,       // mov ecx, [rsp+24h]; add
       0x89, 0x4C, 0x24, 0x24, 0xEB, 0xD8,       // mov [rsp+24h], ecx; jmp
       0x8B, 0x44, 0x24, 0x24,                   // mov eax, [rsp+24h]
       0x48, 0x83, 0xC4, 0x38, 0xC3});
  put(Code, Rolled,
      {0x56, 0x57, 0x53, 0x55, 0x48, 0x83, 0xEC, 0x28, // four pushes; 28h
       0x48, 0x89, 0xCE, 0x89, 0xD7,                   // rsi = rcx; edi = edx
       0x31, 0xDB, 0x31, 0xED,                         // ebx = ebp = 0
       0x89, 0xD9, 0xFF, 0xD6,                         // mov ecx, ebx; call rsi
       0x01, 0xC5, 0xFF, 0xC3,                         // ebp += eax; ++ebx
       0x39, 0xFB, 0x7C, 0xF4,                         // cmp ebx, edi; jl
       0x89, 0xE8, 0x48, 0x83, 0xC4, 0x28,             // mov eax, ebp
       0x5D, 0x5B, 0x5F, 0x5E, 0xC3});
  put(Code, Next, {0x8D, 0x41, 0x04, 0xC3}); // lea eax, [rcx+4]; ret
  std::vector<uint8_t> ReadsFirst = {
      0x48, 0x89, 0x4C, 0x24, 0x08,                    // mov [rsp+8], rcx
      0x48, 0x83, 0xEC, 0x38, 0xB9, 3, 0, 0, 0, 0xE8}; // 38h; ecx = 3
  for (uint8_t B : rel32(Before + ReadsFirst.size() + 4, Next)) // call next
    ReadsFirst.push_back(B);
  ReadsFirst.insert(ReadsFirst.end(),
                    {0x89, 0x44, 0x24, 0x20, // mov [rsp+20h], eax
                     0x8B, 0x4C, 0x24, 0x20, // mov ecx, [rsp+20h]
                     0xFF, 0x54, 0x24, 0x40, // call [rsp+40h]
                     0x48, 0x83, 0xC4, 0x38, 0xC3});
  put(Code, Before, ReadsFirst);
  put(Code, Joined, {0x48, 0x83, 0xEC, 0x28,          // sub rsp, 28h
                     0x41, 0xB9, 5,    0,    0,    0, // mov r9d, 5
                     0x45, 0x85, 0xC0, 0x74, 0x06,    // test r8d, r8d; je
                     0x41, 0xB9, 6,    0,    0,    0, // mov r9d, 6
                     0x48, 0x8B, 0x01, 0xFF, 0xD0,    // call [rcx]
                     0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Loaded,
      {0x48, 0x83, 0xEC, 0x28, 0x4C, 0x8B, 0x49, 0x08, // r9 = [rcx+8]
       0x45, 0x85, 0xC0, 0x74, 0x04,                   // test r8d, r8d; je
       0x4C, 0x8B, 0x49, 0x10,                         // mov r9, [rcx+10h]
       0x48, 0x8B, 0x01, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Arms, {0x48, 0x83, 0xEC, 0x28, 0x45, 0x85, 0xC0, 0x74, 0x06, // je
                   0x4C, 0x8B, 0x49, 0x10, 0xEB, 0x04, // mov r9, [rcx+10h]; jmp
                   0x4C, 0x8B, 0x49, 0x08,             // mov r9, [rcx+8]
                   0x48, 0x8B, 0x01, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, OneWay,
      {0x48, 0x83, 0xEC, 0x28, 0x85, 0xD2, 0x74, 0x06, // test edx, edx; je
       0x41, 0xB8, 5,    0,    0,    0,                // mov r8d, 5
       0x48, 0x8B, 0x01, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Buffer,
      {0x53, 0x48, 0x83, 0xEC, 0x20,       // push rbx; sub rsp, 20h
       0x48, 0x8B, 0x49, 0x08,             // mov rcx, [rcx+8]
       0x48, 0x89, 0xD3,                   // mov rbx, rdx
       0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, // mov rax, [rcx]; call [rax+8]
       0x48, 0x89, 0xD8,                   // mov rax, rbx
       0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
  put(Code, Guarded,
      {0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x49, 0x08, // the same
       0x48, 0x89, 0xD3, 0x48, 0x85, 0xC9, 0x74, 0x06, // test rcx, rcx; je
       0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, 0x48, 0x89, 0xD8,
       0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
  put(Code, Methods,
      {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x11, // sub rsp, 28h; rdx = [rcx]
       0x45, 0x85, 0xC0, 0x74, 0x04,             // test r8d, r8d; je
       0x48, 0x8B, 0x51, 0x08,                   // mov rdx, [rcx+8]
       0xFF, 0x52, 0x08,                         // call [rdx+8]
       0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Unused,
      {0x48, 0x83, 0xEC, 0x38, 0x4C, 0x01, 0x49, 0x08, // add [rcx+8], r9
       0x45, 0x85, 0xC0, 0x74, 0x02, 0xFF, 0x01,       // je; inc [rcx]
       0x48, 0x8B, 0x49, 0x10,                         // mov rcx, [rcx+10h]
       0x48, 0x89, 0x4C, 0x24, 0x20,                   // mov [rsp+20h], rcx
       0xBA, 5,    0,    0,    0,                      // mov edx, 5
       0x48, 0x8B, 0x01, 0xFF, 0xD0,                   // call [rcx]
       0x48, 0x03, 0x44, 0x24, 0x20,                   // add rax, [rsp+20h]
       0x48, 0x83, 0xC4, 0x38, 0xC3});
  const BinaryImage Img = makeImage(Code,
                                    {{Turns, "turns"},
                                     {Rolled, "rolled"},
                                     {Next, "next"},
                                     {Before, "before"},
                                     {Joined, "joined"},
                                     {Buffer, "buffer"},
                                     {Guarded, "guarded"},
                                     {Methods, "methods"},
                                     {Unused, "unused"},
                                     {Loaded, "loaded"},
                                     {Arms, "arms"},
                                     {OneWay, "oneway"}},
                                    {});
  for (const auto &[View, Source] :
       bothViews(Img, {Turns, Rolled, Next, Before, Joined, Buffer, Guarded,
                       Methods, Unused, Loaded, Arms, OneWay})) {
    SCOPED_TRACE(View);
    for (const auto &[Name, Arguments] :
         {std::pair("turns", 1), std::pair("rolled", 1), std::pair("before", 1),
          std::pair("joined", 4), std::pair("buffer", 2),
          std::pair("guarded", 2), std::pair("unused", 2),
          std::pair("loaded", 4), std::pair("arms", 4)})
      EXPECT_EQ(pointerCallArguments(body(Source, Name)), Arguments)
          << Name << "\n"
          << body(Source, Name);
    EXPECT_LT(pointerCallArguments(body(Source, "methods")), 2) << Source;
    EXPECT_LT(pointerCallArguments(body(Source, "oneway")), 3) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
static uint32_t each(uint32_t i) { return i + 1; }
static uint64_t four(void *t, uint32_t n, uint32_t c, uint32_t d) {
  (void)t;
  return (d * 10 + c) * 10 + n;
}
static uint64_t *get(void *inner, uint64_t *result) {
  result[0] = ((uint64_t *)inner)[1];
  return result;
}
int main(void) {
  void *table[3] = {(void *)four, (void *)5, (void *)6};
  void *methods[2] = {0, (void *)get};
  uint64_t inner[2] = {(uint64_t)(uintptr_t)methods, 77};
  uint64_t outer[2] = {0, (uint64_t)(uintptr_t)inner};
  uint64_t result[1] = {0};
  if ((uint32_t)((uint64_t (*)())(void *)turns)((void *)each, 5ull) != 15 ||
      (uint32_t)((uint64_t (*)())(void *)rolled)((void *)each, 5ull) != 15)
    return 1;
  if ((uint32_t)((uint64_t (*)())(void *)before)((void *)each) != 8)
    return 2;
  if (((uint64_t (*)())(void *)joined)(table, 1ull, 0ull) != 501 ||
      ((uint64_t (*)())(void *)joined)(table, 1ull, 2ull) != 621 ||
      ((uint64_t (*)())(void *)loaded)(table, 1ull, 0ull) != 501 ||
      ((uint64_t (*)())(void *)loaded)(table, 1ull, 2ull) != 621 ||
      ((uint64_t (*)())(void *)arms)(table, 1ull, 0ull) != 501 ||
      ((uint64_t (*)())(void *)arms)(table, 1ull, 2ull) != 621)
    return 3;
  ((uint64_t (*)())(void *)buffer)(outer, result);
  if (result[0] != 77)
    return 4;
  uint64_t other[1] = {0}, none[2] = {0, 0};
  ((uint64_t (*)())(void *)guarded)(outer, other);
  ((uint64_t (*)())(void *)guarded)(none, result);
  return other[0] != 77 || result[0] != 77 ? 5 : 0;
}
)",
                                                {Level});
  }
}

TEST(Win64CallContract, ACallThroughAConstantSlotCallsItsRoutine) {
  // `static int (*const step)(int) = next`: the slot always holds `next`,
  // called in place or from the register it was loaded into.  Both views call
  // the routine.  A number nothing relocates may be no address, and the loader
  // stores a routine of its own in a slot of the load configuration.
  constexpr va_t Slots = 0x140005000;
  constexpr va_t Next = Text, Constant = Text + 0x10, Loaded = Text + 0x30,
                 Number = Text + 0x50, Guard = Text + 0x70,
                 Segmented = Text + 0x90;
  std::vector<uint8_t> Code(0xb0, 0xCC);
  put(Code, Next, {0x8D, 0x41, 0x01, 0xC3}); // lea eax, [rcx+1]; ret
  Segment Data;
  Data.Name = ".rdata";
  Data.VA = Slots;
  Data.Flags = SegmentFlags::Readable;
  for (const va_t At : {Constant, Loaded, Number, Guard, Segmented}) {
    // sub rsp, 28h; mov ecx, 4; call [slot]; add rsp, 28h; ret
    std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28, 0xB9, 4, 0, 0, 0};
    const va_t Slot = Slots + Data.Data.size();
    if (At == Loaded || At == Segmented) {
      // mov rax, [slot]; call rax
      if (At == Segmented)
        Body.push_back(
            0x65); // GS changes the address, even with this RIP offset.
      const uint32_t Distance =
          static_cast<uint32_t>(Slot - (At + Body.size() + 7));
      Body.insert(Body.end(), {0x48, 0x8B, 0x05});
      for (unsigned B = 0; B < 4; ++B)
        Body.push_back(static_cast<uint8_t>(Distance >> (8 * B)));
      Body.insert(Body.end(), {0xFF, 0xD0});
    } else {
      const auto Call = throughSlot(At + Body.size(), Slot);
      Body.insert(Body.end(), Call.begin(), Call.end());
    }
    Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, At, Body);
    for (unsigned B = 0; B < 8; ++B)
      Data.Data.push_back(static_cast<uint8_t>(Next >> (8 * B)));
  }
  Data.Size = Data.FileSz = Data.Data.size();
  BinaryImage Img = makeImage(Code,
                              {{Next, "next"},
                               {Constant, "constant"},
                               {Loaded, "loaded"},
                               {Number, "number"},
                               {Segmented, "segmented"},
                               {Guard, "guard"}},
                              {});
  Img.Segments.push_back(Data);
  Img.LoadsAtLinkAddress = false;
  Img.CodePtrRelocSlots = {Slots, Slots + 8, Slots + 24, Slots + 32};
  ASSERT_TRUE(Img.recordRuntimeCallablePointerSlot(
      Slots + 24, RuntimeCallablePointerSlotKind::GuardCFCheck));
  for (const auto &[View, Source] :
       bothViews(Img, {Next, Constant, Loaded, Guard})) {
    SCOPED_TRACE(View);
    for (const char *Direct : {"constant", "loaded"})
      EXPECT_NE(body(Source, Direct).find("next("), std::string::npos)
          << Source;
    EXPECT_EQ(body(Source, "guard").find("next("), std::string::npos) << Source;
  }
  // LLVM C refuses the call of a number that may be no address.
  const auto Callee = [&](va_t Entry) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Entry};
    Options.SourceProjection = true;
    const auto Result = Pipeline().run(Img, Context, Options);
    EXPECT_TRUE(Result.Success) << Result.Error;
    std::optional<va_t> Target;
    for (const auto &Function : Result.LowFuncs)
      if (Function.Entry == Entry)
        for (const auto &Block : Function.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL)
              Target = Op.Inputs[0].Offset;
    return Target;
  };
  EXPECT_EQ(Callee(Constant), Next);
  EXPECT_EQ(Callee(Loaded), Next);
  EXPECT_EQ(Callee(Number), std::nullopt);
  EXPECT_EQ(Callee(Segmented), std::nullopt);
}

TEST(Win64CallContract, ADirectCallPassesTheVectorOfASharedPosition) {
  // An argument's position names an integer and a vector register.  The
  // routine takes a double there, while the integer register still holds a
  // parameter of the caller that shares the position:
  //   double doubles(double a, int b) { return weigh(a, b + b) * 2; }
  //   double swapped(int a, double b) { return weigh(b, a); }
  constexpr va_t Weigh = Text, Doubles = Text + 0x10, Swapped = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  // addsd xmm0, xmm0; addsd xmm0, xmm1; ret
  put(Code, Weigh, {0xF2, 0x0F, 0x58, 0xC0, 0xF2, 0x0F, 0x58, 0xC1, 0xC3});
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup,
                         const std::vector<uint8_t> &Behind) {
    std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
    Body.insert(Body.end(), Setup.begin(), Setup.end());
    Body.push_back(0xE8);
    for (uint8_t B : rel32(At + Body.size() + 4, Weigh))
      Body.push_back(B);
    Body.insert(Body.end(), Behind.begin(), Behind.end());
    Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, At, Body);
  };
  // xorps xmm1, xmm1; cvtsi2sd xmm1, edx; addsd xmm1, xmm1
  Calls(Doubles,
        {0x0F, 0x57, 0xC9, 0xF2, 0x0F, 0x2A, 0xCA, 0xF2, 0x0F, 0x58, 0xC9},
        {0xF2, 0x0F, 0x58, 0xC0}); // addsd xmm0, xmm0
  // xorps xmm2, xmm2; cvtsi2sd xmm2, ecx; movaps xmm0, xmm1; movaps xmm1, xmm2
  Calls(Swapped,
        {0x0F, 0x57, 0xD2, 0xF2, 0x0F, 0x2A, 0xD1, 0x0F, 0x28, 0xC1, 0x0F, 0x28,
         0xCA},
        {});
  const BinaryImage Img = makeImage(
      Code, {{Weigh, "weigh"}, {Doubles, "doubles"}, {Swapped, "swapped"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Weigh, Doubles, Swapped})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (((double (*)(double, int))(void *)doubles)(1.5, 3) != 18) return 1;
  return ((double (*)(int, double))(void *)swapped)(5, 2.25) != 9.5;
}
)",
                                                {Level, "-std=gnu17"});
  }
}

TEST(Win64CallContract, ACallThroughAChangedVariablePassesWhatItsCallerSets) {
  // A table's entries start at routines that ignore their arguments, as the
  // kernel's HalPrivateDispatchTable does, and the program puts others there
  // that read them.  What the first routine reads is the least a call through
  // the entry passes: it passes what its caller sets for it as well.
  constexpr va_t Slot = 0x140004000;
  constexpr va_t Ignores = Text, Narrow = Text + 0x10, Second = Text + 0x20,
                 Install = Text + 0x1E0, Ints = Text + 0x40, Hole = Text + 0x60,
                 Wide = Text + 0x80, Reals = Text + 0xA0, Mixed = Text + 0xC0,
                 Many = Text + 0x100, Joined = Text + 0x140,
                 After = Text + 0x180, Copies = Text + 0x1C0,
                 Flag = Text + 0x200, Owner = Text + 0x240,
                 Number = Text + 0x260;
  constexpr size_t Entries = 3;
  std::vector<uint8_t> Code(0x280, 0xCC);
  const std::vector<uint8_t> Frame = {0x48, 0x83, 0xEC, 0x48};
  const std::vector<uint8_t> Leave = {0x48, 0x83, 0xC4, 0x48, 0xC3};
  // sub rsp, 48h; the setup; call [entry]; add rsp, 48h; ret
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup,
                         size_t Entry) {
    std::vector<uint8_t> Body = Frame;
    Body.insert(Body.end(), Setup.begin(), Setup.end());
    const auto Call = throughSlot(At + Body.size(), Slot + 8 * Entry);
    Body.insert(Body.end(), Call.begin(), Call.end());
    Body.insert(Body.end(), Leave.begin(), Leave.end());
    put(Code, At, Body);
  };
  put(Code, Ignores, {0x31, 0xC0, 0xC3});      // xor eax, eax; ret
  put(Code, Narrow, {0x0F, 0xB6, 0xC2, 0xC3}); // movzx eax, dl; ret
  put(Code, Second, {0x8D, 0x04, 0x52, 0xC3}); // lea eax, [rdx+2*rdx]; ret
  std::vector<uint8_t> Stores; // mov [entry], rcx, for each entry; ret
  for (size_t K = 0; K < Entries; ++K) {
    Stores.insert(Stores.end(), {0x48, 0x89, 0x0D});
    for (uint8_t B : rel32(Install + Stores.size() + 4, Slot + 8 * K))
      Stores.push_back(B);
  }
  Stores.push_back(0xC3);
  put(Code, Install, Stores);
  Calls(Ints, {0xFF, 0xC1, 0x01, 0xD2}, 0); // inc ecx; add edx, edx
  Calls(Hole, {0x83, 0xC2, 0x05}, 0);       // add edx, 5
  // imul edx, edx, 1000, for a routine that reads DL alone
  Calls(Wide, {0x69, 0xD2, 0xE8, 0x03, 0, 0}, 1);
  // movsd xmm0, [rcx]; movsd xmm1, [rcx+8]
  Calls(Reals, {0xF2, 0x0F, 0x10, 0x01, 0xF2, 0x0F, 0x10, 0x49, 0x08}, 0);
  // movsd xmm3, [rcx+8]; movsd xmm1, [rcx]; mov r8d, 9; mov ecx, edx
  Calls(Mixed,
        {0xF2, 0x0F, 0x10, 0x59, 0x08, 0xF2, 0x0F, 0x10, 0x09, 0x41, 0xB8, 9, 0,
         0, 0, 0x8B, 0xCA},
        0);
  // mov dword [rsp+28h], 6; mov dword [rsp+20h], 5; mov r9d, 4; mov r8d, 3
  Calls(Many,
        {0xC7, 0x44, 0x24, 0x28, 6, 0, 0, 0, 0xC7, 0x44, 0x24, 0x20, 5, 0,
         0,    0,    0x41, 0xB9, 4, 0, 0, 0, 0x41, 0xB8, 3,    0,    0, 0},
        0);
  // test ecx, ecx; je L; lea edx, [rcx+7]; jmp M; L: mov edx, 70; M:
  Calls(
      Joined,
      {0x85, 0xC9, 0x74, 0x05, 0x8D, 0x51, 0x07, 0xEB, 0x05, 0xBA, 70, 0, 0, 0},
      0);
  // push rbx's place: mov [rsp+38h], rbx; mov ebx, edx; call Second;
  // mov edx, ebx; mov rbx, [rsp+38h]; mov ecx, eax
  std::vector<uint8_t> AfterSetup = {0x48, 0x89, 0x5C, 0x24,
                                     0x38, 0x8B, 0xDA, 0xE8};
  for (uint8_t B : rel32(After + Frame.size() + AfterSetup.size() + 4, Second))
    AfterSetup.push_back(B);
  for (uint8_t B : {0x8B, 0xD3, 0x48, 0x8B, 0x5C, 0x24, 0x38, 0x8B, 0xC8})
    AfterSetup.push_back(B);
  Calls(After, AfterSetup, 0);
  // movups xmm0, [rdx]; movups [rcx], xmm0
  Calls(Copies, {0x0F, 0x10, 0x02, 0x0F, 0x11, 0x01}, 0);
  // call Second; cmp eax, 6; setae dl; mov ecx, eax
  std::vector<uint8_t> FlagSetup = {0xE8};
  for (uint8_t B : rel32(Flag + Frame.size() + FlagSetup.size() + 4, Second))
    FlagSetup.push_back(B);
  for (uint8_t B : {0x83, 0xF8, 0x06, 0x0F, 0x93, 0xC2, 0x8B, 0xC8})
    FlagSetup.push_back(B);
  Calls(Flag, FlagSetup, 0);
  // Both registers of the first position serve something else first: the call
  // takes the pointer, not the number read through it, which it takes where
  // that is all XMM0 is for.
  // mov rcx, [rcx]; movsd xmm0, [rcx+8]; movsd [rcx], xmm0
  Calls(
      Owner,
      {0x48, 0x8B, 0x09, 0xF2, 0x0F, 0x10, 0x41, 0x08, 0xF2, 0x0F, 0x11, 0x01},
      0);
  // mov rcx, [rcx]; movsd xmm0, [rcx+8]
  Calls(Number, {0x48, 0x8B, 0x09, 0xF2, 0x0F, 0x10, 0x41, 0x08}, 0);

  BinaryImage Img = makeImage(Code,
                              {{Ignores, "ignores"},
                               {Narrow, "narrow"},
                               {Second, "second"},
                               {Install, "install"},
                               {Ints, "ints"},
                               {Hole, "hole"},
                               {Wide, "wide"},
                               {Reals, "reals"},
                               {Mixed, "mixed"},
                               {Many, "many"},
                               {Joined, "joined"},
                               {After, "after"},
                               {Copies, "copies"},
                               {Flag, "flag"},
                               {Owner, "owner"},
                               {Number, "number"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 8 * Entries;
  Data.Data.resize(Data.Size);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  const va_t First[Entries] = {Ignores, Narrow, Second};
  for (size_t K = 0; K < Entries; ++K) {
    for (unsigned B = 0; B < 8; ++B)
      Data.Data[8 * K + B] = static_cast<uint8_t>(First[K] >> (8 * B));
    Img.CodePtrRelocSlots.insert(Slot + 8 * K);
  }
  Img.Segments.push_back(std::move(Data));

  const std::set<va_t> Functions = {
      Ignores, Narrow, Second, Install, Ints,   Hole, Wide,  Reals,
      Mixed,   Many,   Joined, After,   Copies, Flag, Owner, Number};
  for (const auto &[View, Source] : bothViews(Img, Functions)) {
    SCOPED_TRACE(View);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "reals")), 2) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "mixed")), 4) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "owner")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "number")), 1) << Source;
    // The vector only moves through XMM0.
    EXPECT_LE(pointerCallArguments(body(Source, "copies")), 2) << Source;
    EXPECT_EQ(body(Source, "copies").find("__m128"), std::string::npos)
        << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + R"(
static uint64_t seen;
static uint64_t ints2(uint32_t a, uint32_t b) { return a * 1000u + b; }
static uint64_t flag2(uint32_t a, uint8_t b) { return a * 10u + b; }
static uint64_t reals2(double a, double b) {
  seen = (uint64_t)(a * 8 + b * 2);
  return 0;
}
static uint64_t mixed4(uint32_t a, double b, uint32_t c, double d) {
  seen = (uint64_t)(a + b * 10 + c * 100 + d * 1000);
  return 0;
}
static uint64_t owner1(const double *a) { return a[0] * 100 + a[1] * 2; }
static uint64_t number1(double a) { return a * 4; }
static uint64_t many6(uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                      uint32_t e, uint32_t f) {
  return a + 10 * (b + 10 * (c + 10 * (d + 10 * (e + 10ull * f))));
}
#define ASK(F, ...) (uint32_t)((uint64_t (*)())(void *)F)(__VA_ARGS__)
int main(void) {
  double pair[2] = {1.5, 2.5};
  (void)pair, (void)reals2, (void)mixed4, (void)number1;
  if (ASK(ints, 1, 2) || (ASK(wide, 1, 2) & 255) != (2000 & 255)) return 1;
  ((void (*)(void *))(void *)install)((void *)ints2);
  if (ASK(ints, 1, 2) != 2004) return 2;
  if (ASK(hole, 3, 4) != 3009) return 3;
  if (ASK(wide, 1, 2) != 3000) return 4;
  if (ASK(joined, 1, 0) != 1008 || ASK(joined, 0, 0) != 70) return 5;
  if (ASK(after, 5, 6) != 18006) return 6;
  ((void (*)(void *))(void *)install)((void *)flag2);
  if (ASK(flag, 0, 2) != 61 || ASK(flag, 0, 1) != 30) return 9;
  double own[2] = {0.5, 3.5}, *where = own;
  ((void (*)(void *))(void *)install)((void *)owner1);
  if (ASK(owner, &where) != 357) return 10;
#ifdef FLOATS
  ((void (*)(void *))(void *)install)((void *)reals2);
  (void)ASK(reals, pair);
  if (seen != 17) return 7;
  ((void (*)(void *))(void *)install)((void *)mixed4);
  (void)ASK(mixed, pair, 4);
  if (seen != 4 + 15 + 900 + 2500) return 8;
  ((void (*)(void *))(void *)install)((void *)number1);
  if (ASK(number, &where) != 14) return 11;
#endif
  ((void (*)(void *))(void *)install)((void *)many6);
  return ASK(many, 1, 2) != 654321;
}
)",
          // HighC's pointer has no prototype, so its calls pass a floating
          // argument as the integer its register holds.
          {Level, "-std=gnu17", "-Wno-deprecated-non-prototype",
           View == std::string("LLVM-C") ? "-DFLOATS" : "-UFLOATS"});
  }
}

TEST(Win64CallContract, WhatServedSomethingElseProvesNoArgumentBelowIt) {
  // As under System V: R9 set for the call alone is its fourth argument, an
  // address in R9 that the caller loaded through is none, and nor is a number
  // it copied through XMM2.
  constexpr va_t Slot = 0x140004000;
  constexpr va_t Reads = Text, ForCall = Text + 0x10, Passing = Text + 0x30,
                 Copied = Text + 0x50;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Reads, {0x8D, 0x41, 0x01, 0xC3}); // lea eax, [rcx+1]; ret
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup) {
    std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
    Body.insert(Body.end(), Setup.begin(), Setup.end());
    const auto Call = throughSlot(At + Body.size(), Slot);
    Body.insert(Body.end(), Call.begin(), Call.end());
    Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, At, Body);
  };
  Calls(ForCall, {0x41, 0xB9, 5, 0, 0, 0}); // mov r9d, 5
  // lea r9, [rcx+8]; mov ecx, [r9]
  Calls(Passing, {0x4C, 0x8D, 0x49, 0x08, 0x41, 0x8B, 0x09});
  // movsd xmm2, [rcx]; movsd [rcx+8], xmm2
  Calls(Copied, {0xF2, 0x0F, 0x10, 0x11, 0xF2, 0x0F, 0x11, 0x51, 0x08});
  BinaryImage Img = makeImage(Code,
                              {{Reads, "reads"},
                               {ForCall, "for_call"},
                               {Passing, "passing"},
                               {Copied, "copied"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 8;
  for (unsigned B = 0; B < 8; ++B)
    Data.Data.push_back(static_cast<uint8_t>(Reads >> (8 * B)));
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.CodePtrRelocSlots.insert(Slot);
  Img.Segments.push_back(std::move(Data));
  for (const auto &[View, Source] :
       bothViews(Img, {Reads, ForCall, Passing, Copied})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(pointerCallArguments(body(Source, "for_call")), 4) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "passing")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "copied")), 1) << Source;
  }
}

TEST(Win64CallContract, WhatServedSomethingElseIsNoDispatchersArgument) {
  // Through the Control Flow Guard dispatcher too.  port() is the kernel's
  // ReadPortWithIndex32: it loads its port through R9, which is no argument,
  // for nothing set R8 below it.  method() tests the flags it passes behind
  // its own object.  stale()'s second call no longer has its second parameter
  // in RDX, below the count it added; own() still does.  proved() sets RDX for
  // the call alone, so the call takes the RCX below too, which is lost, and
  // stops for it.  In mixed() a double holds that position.
  // features() is FsRtlGetSupportedFeatures: it writes through its second
  // parameter and hands on both, the first of which it never reads.  handed()
  // is SeCompareSigningLevels: whether it hands on the two registers below its
  // pointer's nothing says, so the call stops.  maybe() has written RCX on one
  // way, and behind() called something before, so neither does.
  constexpr va_t Slot = 0x140004000, Other = Slot + 8, Flag = Slot + 16;
  constexpr va_t Reads = Text, Dispatch = Text + 0x10, Port = Text + 0x20,
                 Method = Text + 0x50, Stale = Text + 0x80,
                 ForCall = Text + 0xC0, Features = Text + 0x100,
                 Handed = Text + 0x140, Maybe = Text + 0x170,
                 Behind = Text + 0x1A0, Spoil = Text + 0x1E0,
                 Own = Text + 0x1F0, Proved = Text + 0x220,
                 Mixed = Text + 0x260;
  std::vector<uint8_t> Code(0x2A0, 0xCC);
  put(Code, Reads, {0x8D, 0x41, 0x01, 0xC3}); // lea eax, [rcx+1]; ret
  put(Code, Dispatch, {0xFF, 0xE0});          // jmp rax
  // Appends an instruction that names Address at its end.
  const auto Append = [&](va_t At, std::vector<uint8_t> &Body,
                          std::vector<uint8_t> Instruction, va_t Address) {
    Body.insert(Body.end(), Instruction.begin(), Instruction.end());
    for (uint8_t B : rel32(At + Body.size() + 4, Address))
      Body.push_back(B);
  };
  // Appends a load of the pointer and the call of the dispatcher.
  const auto Through = [&](va_t At, std::vector<uint8_t> &Body, va_t Pointer) {
    if (Pointer)
      Append(At, Body, {0x48, 0x8B, 0x05}, Pointer); // mov rax, [Pointer]
    Append(At, Body, {0xE8}, Dispatch);
  };
  std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
                               0x49, 0x89, 0xC9,       // mov r9, rcx
                               0x0F, 0xB6, 0xC2,       // movzx eax, dl
                               0x0F, 0xB6, 0x49, 0x08, // movzx ecx, [rcx+8]
                               0x0F, 0xAF, 0xC8,       // imul ecx, eax
                               0x49, 0x03, 0x09};      // add rcx, [r9]
  Through(Port, Body, Slot);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Port, Body);
  Body = {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
          0x8B, 0x51, 0x08,       // mov edx, [rcx+8]
          0x31, 0xC0,             // xor eax, eax
          0x85, 0xD2,             // test edx, edx
          0x74, 0x08,             // je past the call
          0x48, 0x8B, 0x01};      // mov rax, [rcx]
  Through(Method, Body, 0);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Method, Body);
  Body = {0x53, 0x48, 0x83, 0xEC, 0x20, // push rbx; sub rsp, 20h
          0x48, 0x89, 0xCB,             // mov rbx, rcx
          0x01, 0x51, 0x08};            // add [rcx+8], edx
  Through(Stale, Body, Slot);
  Body.insert(Body.end(), {0x44, 0x8B, 0x43, 0x08, // mov r8d, [rbx+8]
                           0x44, 0x01, 0xC0,       // add eax, r8d
                           0x89, 0xC1});           // mov ecx, eax
  Through(Stale, Body, Slot);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3});
  put(Code, Stale, Body);
  Body = {0x48, 0x83, 0xEC, 0x28,       // sub rsp, 28h
          0x41, 0xB8, 5,    0,    0, 0, // mov r8d, 5
          0x8B, 0x52, 0x08};            // mov edx, [rdx+8]
  Through(ForCall, Body, Slot);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, ForCall, Body);
  Body = {0x48, 0x83, 0xEC, 0x28,  // sub rsp, 28h
          0x31, 0xC0,              // xor eax, eax
          0x89, 0x02,              // mov [rdx], eax
          0x4C, 0x8B, 0x42, 0x08,  // mov r8, [rdx+8]
          0x4D, 0x85, 0xC0,        // test r8, r8
          0x74, 0x09,              // je past the call
          0x49, 0x8B, 0x40, 0x10}; // mov rax, [r8+10h]
  Through(Features, Body, 0);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Features, Body);
  Body = {0x48, 0x83, 0xEC, 0x28};                 // sub rsp, 28h
  Append(Handed, Body, {0x4C, 0x8B, 0x05}, Other); // mov r8, [Other]
  Body.insert(Body.end(), {0x31, 0xC0,             // xor eax, eax
                           0x4D, 0x85, 0xC0,       // test r8, r8
                           0x74, 0x08,             // je past the call
                           0x4C, 0x89, 0xC0});     // mov rax, r8
  Through(Handed, Body, 0);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Handed, Body);
  Body = {0x48, 0x83, 0xEC, 0x28};                   // sub rsp, 28h
  Append(Maybe, Body, {0x44, 0x8B, 0x0D}, Flag);     // mov r9d, [Flag]
  Body.insert(Body.end(), {0x45, 0x85, 0xC9,         // test r9d, r9d
                           0x74, 0x0A,               // je past the store
                           0x41, 0x8D, 0x49, 0x01}); // lea ecx, [r9+1]
  Append(Maybe, Body, {0x89, 0x0D}, Flag);           // mov [Flag], ecx
  Through(Maybe, Body, Other);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Maybe, Body);
  Body = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
  Through(Behind, Body, Other);
  Append(Behind, Body, {0x8B, 0x15}, Flag); // mov edx, [Flag]
  Body.insert(Body.end(), {0x01, 0xC2});    // add edx, eax
  Append(Behind, Body, {0x89, 0x15}, Flag); // mov [Flag], edx
  Through(Behind, Body, Other);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Behind, Body);
  Body = {0x48, 0x83, 0xEC, 0x28,  // sub rsp, 28h
          0x4C, 0x8B, 0x41, 0x08,  // mov r8, [rcx+8]
          0x4D, 0x85, 0xC0,        // test r8, r8
          0x74, 0x10,              // je past the call
          0x48, 0x8B, 0x09,        // mov rcx, [rcx]
          0x41, 0x01, 0x50, 0x18,  // add [r8+18h], edx
          0x49, 0x8B, 0x40, 0x10}; // mov rax, [r8+10h]
  Through(Own, Body, 0);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Own, Body);
  Body.clear();
  Append(Spoil, Body, {0x8B, 0x0D}, Flag); // mov ecx, [Flag]
  Body.push_back(0xC3);
  put(Code, Spoil, Body);
  Body = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
  Append(Proved, Body, {0xE8}, Spoil);
  Append(Proved, Body, {0x44, 0x8B, 0x05}, Flag); // mov r8d, [Flag]
  Append(Proved, Body, {0x44, 0x01, 0x05}, Flag); // add [Flag], r8d
  Body.insert(Body.end(), {0xBA, 5, 0, 0, 0});    // mov edx, 5
  Through(Proved, Body, Other);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Proved, Body);
  Body = {0x48, 0x83, 0xEC, 0x28}; // sub rsp, 28h
  Append(Mixed, Body, {0xE8}, Spoil);
  Append(Mixed, Body, {0xF2, 0x0F, 0x10, 0x05}, Slot); // movsd xmm0, [Slot]
  Append(Mixed, Body, {0x8B, 0x15}, Flag);             // mov edx, [Flag]
  Append(Mixed, Body, {0x01, 0x15}, Flag);             // add [Flag], edx
  Through(Mixed, Body, Other);
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Mixed, Body);
  BinaryImage Img = makeImage(Code,
                              {{Reads, "reads"},
                               {Dispatch, "_guard_dispatch_icall"},
                               {Port, "port"},
                               {Method, "method"},
                               {Stale, "stale"},
                               {ForCall, "for_call"},
                               {Features, "features"},
                               {Handed, "handed"},
                               {Maybe, "maybe"},
                               {Behind, "behind"},
                               {Spoil, "spoil"},
                               {Own, "own"},
                               {Proved, "proved"},
                               {Mixed, "mixed"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 24;
  Data.Data.resize(24);
  writeLE<uint64_t>(Data.Data.data(), Reads);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.CodePtrRelocSlots.insert(Slot);
  Img.Segments.push_back(std::move(Data));
  for (const auto &[View, Source] : bothViews(Img, {Handed, Spoil, Proved}))
    for (const char *Name : {"handed", "proved"}) {
      const std::string Call = body(Source, Name);
      EXPECT_NE(Call.find("__builtin_trap"), std::string::npos)
          << View << Source;
      EXPECT_EQ(pointerCallArguments(Call), 3) << View << Source;
    }
  for (const auto &[View, Source] :
       bothViews(Img, {Reads, Port, Method, Stale, ForCall, Features, Maybe,
                       Behind, Own, Spoil, Mixed})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "port")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "method")), 2) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "for_call")), 3) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "maybe")), 0) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "own")), 3) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "mixed")), 2) << Source;
    source_call_execution_test::compileAndRun(
        Source + R"(
static uint64_t sum(uint32_t a, uint32_t b) { return a * 10u + b; }
static uint64_t give(uint32_t a, uint32_t *place) { return *place = a + 1; }
static uint64_t join(uint64_t a, uint32_t b, uint32_t *c) {
  return c[7] = a * 100 + b * 10 + c[6];
}
#define ASK(F, ...) (uint32_t)((uint64_t (*)())(void *)F)(__VA_ARGS__)
int main(void) {
  void *table[3] = {0, 0, (void *)give};
  void *supported[2] = {0, table};
  if (ASK(features, 7, supported) != 8 || *(uint32_t *)supported != 8)
    return 5;
  uint64_t place[2] = {40, 3};
  if (ASK(port, place, 2) != 47) return 1;
  struct { void *routine; uint32_t flags; } object = {(void *)sum, 4};
  if (ASK(method, &object) != (uint32_t)((uintptr_t)&object * 10u + 4))
    return 2;
  object.flags = 0;
  if (ASK(method, &object)) return 3;
  object.flags = 6;
  if (ASK(stale, &object, 2) != (uint32_t)((uintptr_t)&object + 10)) return 4;
  struct { uint64_t unused[2]; void *routine; uint32_t count, seen; } held = {
      {0}, (void *)join, 1, 0};
  void *pair[2] = {(void *)2, &held};
  ((void (*)())(void *)own)(pair, 3);
  return held.seen == 234 ? 0 : 6;
}
)",
        {"-std=gnu17", "-Wno-deprecated-non-prototype"});
  }
}

TEST(Win64CallContract, ADispatchersCallPassesWhatOneWaySetsForIt) {
  // masked() is the kernel's KseHookMmMapIoSpace: it clears two bits of its
  // parameter on one way and hands it on to a hook that starts at nothing.
  // later() changes its third parameter so, below which the second lies as it
  // arrived.  spent() stores what one way sets, and passes nothing.  handler()
  // is masked() through a variable that starts at a routine of no parameters.
  // checked() leaves where nothing of its parameter is left, and walks() reads
  // a table through R9, which it advances and does not pass.
  constexpr va_t Hook = 0x140004000, Flag = Hook + 8, Handlers = Hook + 16;
  constexpr va_t Dispatch = Text, Masked = Text + 0x10, Later = Text + 0x40,
                 Spent = Text + 0x70, Install = Text + 0xA0,
                 Handler = Text + 0xC0, Ignores = Text + 0xE0,
                 Checked = Text + 0xF0, Walks = Text + 0x120;
  std::vector<uint8_t> Code(0x150, 0xCC);
  put(Code, Dispatch, {0xFF, 0xE0});      // jmp rax
  put(Code, Ignores, {0x31, 0xC0, 0xC3}); // xor eax, eax; ret
  const auto Append = [&](va_t At, std::vector<uint8_t> &Body,
                          std::vector<uint8_t> Instruction, va_t Address) {
    Body.insert(Body.end(), Instruction.begin(), Instruction.end());
    for (uint8_t B : rel32(At + Body.size() + 4, Address))
      Body.push_back(B);
  };
  const auto Finish = [&](va_t At, std::vector<uint8_t> &Body) {
    Append(At, Body, {0x48, 0x8B, 0x05}, Hook); // mov rax, [Hook]
    Append(At, Body, {0xE8}, Dispatch);
    Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, At, Body);
  };
  std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28,  // sub rsp, 28h
                               0xF6, 0xC1, 0x03,        // test cl, 3
                               0x74, 0x04,              // je past the mask
                               0x48, 0x83, 0xE1, 0xFC}; // and rcx, -4
  Finish(Masked, Body);
  Body = {0x48, 0x83, 0xEC, 0x28,                // sub rsp, 28h
          0x4D, 0x85, 0xC0,                      // test r8, r8
          0x79, 0x04,                            // jns past the bit
          0x49, 0x83, 0xC8, 0x01};               // or r8, 1
  Append(Later, Body, {0x48, 0x8B, 0x0D}, Flag); // mov rcx, [Flag]
  Finish(Later, Body);
  Body = {0x48, 0x83, 0xEC, 0x28};                // sub rsp, 28h
  Append(Spent, Body, {0x44, 0x8B, 0x0D}, Flag);  // mov r9d, [Flag]
  Body.insert(Body.end(), {0x45, 0x85, 0xC9,      // test r9d, r9d
                           0x74, 0x0A,            // je past the store
                           0x41, 0x8D, 0x49, 1}); // lea ecx, [r9+1]
  Append(Spent, Body, {0x89, 0x0D}, Flag);        // mov [Flag], ecx
  Finish(Spent, Body);
  Body.clear();
  Append(Install, Body, {0x48, 0x89, 0x0D}, Hook); // mov [Hook], rcx
  Append(Install, Body, {0x48, 0x89, 0x15}, Flag); // mov [Flag], rdx
  Append(Install, Body, {0x48, 0x89, 0x0D}, Handlers);
  Body.push_back(0xC3);
  put(Code, Install, Body);
  Body = {0x48, 0x83, 0xEC, 0x28,  // sub rsp, 28h
          0xF6, 0xC1, 0x03,        // test cl, 3
          0x74, 0x04,              // je past the mask
          0x48, 0x83, 0xE1, 0xFC}; // and rcx, -4
  const auto Call = throughSlot(Handler + Body.size(), Handlers);
  Body.insert(Body.end(), Call.begin(), Call.end());
  Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Handler, Body);
  Body = {0x48, 0x83, 0xEC, 0x28, // sub rsp, 28h
          0xF6, 0xC1, 0x03,       // test cl, 3
          0x74, 0x06,             // je to the call
          0x48, 0x83, 0xE1, 0xFC, // and rcx, -4
          0x74, 0x0C};            // je past it
  Finish(Checked, Body);
  Body = {0x48, 0x83, 0xEC, 0x28};               // sub rsp, 28h
  Append(Walks, Body, {0x4C, 0x8D, 0x0D}, Flag); // lea r9, [Flag]
  Body.insert(Body.end(), {0x31, 0xC0,           // xor eax, eax
                           0x41, 0x03, 0x01,     // add eax, [r9]
                           0x49, 0x83, 0xC1, 4,  // add r9, 4
                           0xFF, 0xC9,           // dec ecx
                           0x75, 0xF5});         // jne to the load
  Append(Walks, Body, {0x89, 0x05}, Flag);       // mov [Flag], eax
  Finish(Walks, Body);
  BinaryImage Img = makeImage(Code,
                              {{Dispatch, "_guard_dispatch_icall"},
                               {Masked, "masked"},
                               {Later, "later"},
                               {Spent, "spent"},
                               {Install, "install"},
                               {Handler, "handler"},
                               {Ignores, "ignores"},
                               {Checked, "checked"},
                               {Walks, "walks"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Hook;
  Data.Data.assign(24, 0);
  writeLE<uint64_t>(Data.Data.data() + 16, Ignores);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.CodePtrRelocSlots.insert(Handlers);
  Img.Segments.push_back(Data);
  for (const auto &[View, Source] :
       bothViews(Img, {Masked, Later, Spent, Install, Handler, Ignores, Checked,
                       Walks})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(pointerCallArguments(body(Source, "masked")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "handler")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "checked")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "walks")), 1) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "later")), 3) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "spent")), 0) << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    source_call_execution_test::compileAndRun(
        Source + R"(
static uint64_t seen;
static unsigned calls;
static uint64_t same(uint64_t a) { ++calls; seen = a; return a; }
static uint64_t join(uint64_t a, uint64_t b, uint64_t c) {
  return a * 10000 + b * 100 + (c & 63);
}
#define ASK(F, ...) (uint64_t)((uint64_t (*)())(void *)F)(__VA_ARGS__)
int main(void) {
  ((void (*)())(void *)install)(same, (uint64_t)0);
  if (ASK(masked, (uint64_t)0x1003) != 0x1000) return 1;
  if (ASK(masked, (uint64_t)0x1004) != 0x1004) return 2;
  if (ASK(handler, (uint64_t)0x1006) != 0x1004) return 5;
  // The path past the call does not define RAX. Observe the callback's
  // argument rather than calling a possibly void function for a result.
  calls = 0;
  checked(0x1007);
  if (calls != 1 || seen != 0x1004) return 6;
  checked(0x1008);
  if (calls != 2 || seen != 0x1008) return 7;
  checked(1);
  if (calls != 2) return 8;
  ((void (*)())(void *)install)(join, (uint64_t)5);
  if (ASK(later, (uint64_t)0, (uint64_t)7, (uint64_t)8) != 50708) return 3;
  return ASK(later, (uint64_t)0, (uint64_t)7, (uint64_t)-8) == 50757 ? 0 : 4;
}
)",
        {"-std=gnu17", "-Wno-deprecated-non-prototype"});
  }
}

TEST(Win64CallContract, ScalarArgumentsSharePositionsWithAddressRegisters) {
  // RDX locates all three fields. Its position holds the float in XMM1.
  // In the second routine the same XMM1 load only copies a field. RDX
  // passes the address, even though the routine has read through it.
  constexpr va_t Mix = Text, Copy = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Mix, {0x48, 0x83, 0xEC, 0x28,       // sub rsp,28h
                  0x48, 0x8B, 0x12,             // mov rdx,[rdx]
                  0x48, 0x8B, 0x01,             // mov rax,[rcx]
                  0xF3, 0x0F, 0x10, 0x0A,       // movss xmm1,[rdx]
                  0xF2, 0x0F, 0x10, 0x52, 0x08, // movsd xmm2,[rdx+8]
                  0x44, 0x8B, 0x4A, 0x10,       // mov r9d,[rdx+16]
                  0xFF, 0x50, 0x08,             // call [rax+8]
                  0x48, 0x83, 0xC0, 0x07,       // add rax,7
                  0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Copy, {0x48, 0x83, 0xEC, 0x28,       // sub rsp,28h
                   0x48, 0x8B, 0x12,             // mov rdx,[rdx]
                   0x48, 0x8B, 0x01,             // mov rax,[rcx]
                   0xF3, 0x0F, 0x10, 0x0A,       // movss xmm1,[rdx]
                   0xF3, 0x0F, 0x11, 0x4A, 0x04, // movss [rdx+4],xmm1
                   0xFF, 0x10,                   // call [rax]
                   0x48, 0x83, 0xC4, 0x28, 0xC3});
  const auto Img =
      makeImage(Code, {{Mix, "pass_fields"}, {Copy, "copy_field"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Mix, Copy})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(pointerCallArguments(body(Source, "pass_fields")), 4) << Source;
    EXPECT_EQ(pointerCallArguments(body(Source, "copy_field")), 2) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + R"(
struct fields { float first, saved; double next; unsigned count; };
static struct fields sample = { 1.75f, 0, -3.5, 23 };
static uint64_t check_fields(uint64_t self, float x, double y, uint64_t n) {
    return self && x == sample.first && y == sample.next && n == sample.count;
}
static uint64_t check_copy(uint64_t self, struct fields *p) {
    return self && p == &sample && p->saved == p->first;
}
int main(void) {
    void *table[] = {(void *)check_copy, (void *)check_fields};
    void **receiver = table;
    struct fields *p = &sample;
    if (((uint64_t (*)(void *,void *))(void *)pass_fields)(&receiver,&p) != 8)
        return 1;
    return ((uint64_t (*)(void *,void *))(void *)copy_field)(&receiver,&p) != 1;
}
)",
          {Level, "-std=gnu17", "-Wno-deprecated-non-prototype"});
  }
}

TEST(Win64CallContract, AFourthScalarFollowsAnUntouchedThirdWord) {
  // Only the callback consumes R8. The fourth slot holds a float loaded
  // through the second argument, so the third word cannot be skipped.
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, Text, {0x48, 0x83, 0xEC, 0x28,       // sub rsp,28h
                   0x48, 0x8B, 0x01,             // mov rax,[rcx]
                   0xF3, 0x0F, 0x10, 0x5A, 0x04, // movss xmm3,[rdx+4]
                   0xFF, 0x50, 0x08,             // call [rax+8]
                   0x48, 0x83, 0xC0, 0x07,       // add rax,7
                   0x48, 0x83, 0xC4, 0x28, 0xC3});
  const auto Img = makeImage(Code, {{Text, "pass_weight"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Text})) {
    SCOPED_TRACE(View);
    ASSERT_EQ(pointerCallArguments(body(Source, "pass_weight")), 4) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + R"(
static uint64_t check_weight(uint64_t self, uint64_t data, uint64_t tag,
                             float weight) {
    return self && data && tag == 0x1234567887654321ULL && weight == -2.5f;
}
int main(void) {
    float pair[] = { 4.5f, -2.5f };
    void *table[] = {0, (void *)check_weight};
    void **receiver = table;
    return ((uint64_t (*)(void *,void *,uint64_t))(void *)pass_weight)(
               &receiver, pair, 0x1234567887654321ULL) != 8;
}
)",
          {Level, "-std=gnu17", "-Wno-deprecated-non-prototype"});
  }
}

TEST(Win64CallContract, AStackArgumentFollowsAnUntouchedFourthWord) {
  // Only the callback consumes R9. An outgoing fifth word cannot take
  // its place, nor can the direct caller drop the value it sets in R9.
  constexpr va_t Invoke = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Text,
      {0x48, 0x83, 0xEC, 0x28,                    // sub rsp,28h
       0x48, 0xC7, 0x44, 0x24, 0x20, 29, 0, 0, 0, // mov [rsp+20h],29
       0x48, 0x8B, 0x01,                          // mov rax,[rcx]
       0x41, 0xB8, 19,   0,    0,    0,           // mov r8d,19
       0xFF, 0x50, 0x08,                          // call [rax+8]
       0x48, 0x83, 0xC0, 0x07,                    // add rax,7
       0x48, 0x83, 0xC4, 0x28, 0xC3});
  std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x28,       // sub rsp,28h
                                 0xBA, 17,   0,    0,    0,    // mov edx,17
                                 0x41, 0xB8, 41,   0,    0, 0, // mov r8d,41
                                 0x49, 0xB9, 23,   0,    0, 0,
                                 1,    0,    0,    0, // mov r9,100000017h
                                 0xE8};
  for (uint8_t B : rel32(Invoke + Caller.size() + 4, Text))
    Caller.push_back(B);
  Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
  put(Code, Invoke, Caller);
  const auto Img =
      makeImage(Code, {{Text, "pass_tag"}, {Invoke, "send_tag"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Text, Invoke})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(pointerCallArguments(body(Source, "pass_tag")), 5) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + R"(
static uint64_t check_tag(uint64_t self, uint64_t a, uint64_t b,
                          uint64_t tag, uint64_t last) {
    return self && a == 17 && b == 19 && tag == 0x100000017ULL && last == 29;
}
int main(void) {
    void *table[] = {0, (void *)check_tag};
    void **receiver = table;
    return ((uint64_t (*)(void *))(void *)send_tag)(&receiver) != 8;
}
)",
          {Level, "-std=gnu17", "-Wno-deprecated-non-prototype"});
  }
}

TEST(Win64CallContract, ARemovedLocalLoadCannotEstablishAnIncomingWord) {
  // A dead load can disappear before call recovery. The earlier register
  // summary still says the caller had no reason to pass R9.
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, Text,
      {0x48, 0x83, 0xEC, 0x28,                            // sub rsp,28h
       0x48, 0xC7, 0x44, 0x24, 0x20, 29,   0,    0,    0, // mov [rsp+20h],29
       0x4C, 0x8B, 0x5C, 0x24, 0x20,                      // mov r11,[rsp+20h]
       0x48, 0x8B, 0x01,                                  // mov rax,[rcx]
       0x41, 0xB8, 19,   0,    0,    0,                   // mov r8d,19
       0xFF, 0x50, 0x08,                                  // call [rax+8]
       0x48, 0x83, 0xC0, 0x07, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  const auto Img = makeImage(Code, {{Text, "local_word"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Text})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(pointerCallArguments(body(Source, "local_word")), 3) << Source;
  }
}

TEST(Win64CallContract, ScalarUnpackPreservesPreparedIntegerAndStackArguments) {
  // The upper double is moved into place after all the integer arguments,
  // including the fifth one on the stack. XMM0 holds only an intermediate.
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, Text,
      {0x48, 0x83, 0xEC, 0x28,                    // sub rsp,28h
       0x48, 0x8B, 0x01,                          // mov rax,[rcx]
       0x41, 0xB8, 9,    0,    0,    0,           // mov r8d,9
       0x41, 0xB9, 10,   0,    0,    0,           // mov r9d,10
       0x48, 0xC7, 0x44, 0x24, 0x20, 11, 0, 0, 0, // mov [rsp+20h],11
       0x66, 0x0F, 0x10, 0x02,                    // movupd xmm0,[rdx]
       0x66, 0x0F, 0x28, 0xC8,                    // movapd xmm1,xmm0
       0x66, 0x0F, 0x15, 0xC8,                    // unpckhpd xmm1,xmm0
       0xF2, 0x0F, 0x59, 0xC8,                    // mulsd xmm1,xmm0
       0xFF, 0x50, 0x08,                          // call [rax+8]
       0x48, 0x83, 0xC4, 0x28, 0xC3});
  const auto Img = makeImage(Code, {{Text, "pass_product"}}, {});
  for (const auto &[View, Source] : bothViews(Img, {Text})) {
    SCOPED_TRACE(View);
    ASSERT_EQ(pointerCallArguments(body(Source, "pass_product")), 5) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"}) {
      auto Flags = x86FloatingPointTargetFlags();
      Flags.append({Level, "-std=gnu17", "-Wno-deprecated-non-prototype"});
      source_call_execution_test::compileAndRun(Source + R"(
static uint64_t check_product(uint64_t self, double product, uint64_t a,
                              uint64_t b, uint64_t c) {
    return self && product == -6.5 && a == 9 && b == 10 && c == 11;
}
int main(void) {
    double pair[] = { 2.0, -3.25 };
    void *table[] = {0, (void *)check_product};
    void **receiver = table;
    return ((uint64_t (*)(void *,void *))(void *)pass_product)(&receiver,pair) != 1;
}
)",
                                                Flags);
    }
  }
}

TEST(Win64CallContract, ADispatchersCallPassesNumbersInTheirPositions) {
  // Control Flow Guard's dispatcher jumps to what RAX names with every other
  // register as it is, those of floating arguments too.  Each number holds one
  // of the four positions, whatever the integer register of that is left with:
  // the caller's own parameter, or what an earlier call left there.  Of two set
  // in passing the pointer is the argument, and a vector copied through XMM0 is
  // none.  Nor does a routine that only copies one through it return a number:
  // kept() passes the pointer that routine left in RCX.
  constexpr va_t Slot = 0x140004000, Half = Slot + 8;
  constexpr va_t Reads = Text, Dispatch = Text + 0x10, Install = Text + 0x20,
                 Alone = Text + 0x30, Later = Text + 0x60, Below = Text + 0x90,
                 Single = Text + 0xC0, Last = Text + 0xF0, Owner = Text + 0x130,
                 Copies = Text + 0x160, Returns = Text + 0x190,
                 Result = Text + 0x1A0, Moves = Text + 0x1D0,
                 Kept = Text + 0x1F0;
  std::vector<uint8_t> Code(0x220, 0xCC);
  // Appends an instruction that names Address at its end.
  const auto Append = [&](va_t At, std::vector<uint8_t> &Body,
                          std::vector<uint8_t> Instruction, va_t Address) {
    Body.insert(Body.end(), Instruction.begin(), Instruction.end());
    for (uint8_t B : rel32(At + Body.size() + 4, Address))
      Body.push_back(B);
  };
  // sub rsp, 28h; the setup; mov rax, [Slot]; call Dispatch; add rsp, 28h; ret
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup,
                         va_t First = 0) {
    std::vector<uint8_t> Body = {0x48, 0x83, 0xEC, 0x28};
    if (First)
      Append(At, Body, {0xE8}, First);
    Body.insert(Body.end(), Setup.begin(), Setup.end());
    Append(At, Body, {0x48, 0x8B, 0x05}, Slot);
    Append(At, Body, {0xE8}, Dispatch);
    Body.insert(Body.end(), {0x48, 0x83, 0xC4, 0x28, 0xC3});
    put(Code, At, Body);
  };
  put(Code, Reads, {0x31, 0xC0, 0xC3}); // xor eax, eax; ret
  put(Code, Dispatch, {0xFF, 0xE0});    // jmp rax
  std::vector<uint8_t> Body;
  Append(Install, Body, {0x48, 0x89, 0x0D}, Slot); // mov [Slot], rcx; ret
  Body.push_back(0xC3);
  put(Code, Install, Body);
  Calls(Alone, {0xF2, 0x0F, 0x10, 0x01}); // movsd xmm0, [rcx]
  // movsd xmm1, [rcx]; mov ecx, 7
  Calls(Later, {0xF2, 0x0F, 0x10, 0x09, 0xB9, 7, 0, 0, 0});
  // movsd xmm0, [rcx]; mov edx, 7
  Calls(Below, {0xF2, 0x0F, 0x10, 0x01, 0xBA, 7, 0, 0, 0});
  // movss xmm0, [rcx]; mov edx, 3
  Calls(Single, {0xF3, 0x0F, 0x10, 0x01, 0xBA, 3, 0, 0, 0});
  // movsd xmm3, [rcx]; mov r8d, 3; mov edx, 2; mov ecx, 1
  Calls(Last, {0xF2, 0x0F, 0x10, 0x19, 0x41, 0xB8, 3, 0, 0, 0,
               0xBA, 2,    0,    0,    0,    0xB9, 1, 0, 0, 0});
  // mov rcx, [rcx]; movsd xmm0, [rcx+8]; movsd [rcx], xmm0
  Calls(Owner, {0x48, 0x8B, 0x09, 0xF2, 0x0F, 0x10, 0x41, 0x08, 0xF2, 0x0F,
                0x11, 0x01});
  // movups xmm0, [rdx]; movups [rcx], xmm0
  Calls(Copies, {0x0F, 0x10, 0x02, 0x0F, 0x11, 0x01});
  Body.clear();
  Append(Returns, Body, {0xF2, 0x0F, 0x10, 0x05}, Half); // movsd xmm0, [Half]
  Body.push_back(0xC3);
  put(Code, Returns, Body);
  Calls(Result, {0xBA, 9, 0, 0, 0}, Returns); // call Returns; mov edx, 9
  put(Code, Moves,
      {0x48, 0x85, 0xD2,                  // test rdx, rdx
       0x74, 0x07,                        // je to the return
       0x0F, 0x10, 0x02,                  // movups xmm0, [rdx]
       0x0F, 0x11, 0x42, 0x10,            // movups [rdx+10h], xmm0
       0xC3});                            // ret
  Calls(Kept, {0xBA, 9, 0, 0, 0}, Moves); // call Moves; mov edx, 9
  BinaryImage Img = makeImage(Code,
                              {{Reads, "reads"},
                               {Dispatch, "_guard_dispatch_icall"},
                               {Install, "install"},
                               {Alone, "alone"},
                               {Later, "later"},
                               {Below, "below"},
                               {Single, "single"},
                               {Last, "last"},
                               {Owner, "owner"},
                               {Copies, "copies"},
                               {Returns, "returns"},
                               {Result, "result"},
                               {Moves, "moves"},
                               {Kept, "kept"}},
                              {});
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 16;
  Data.Data.resize(16);
  writeLE<uint64_t>(Data.Data.data(), Reads);
  writeLE<uint64_t>(Data.Data.data() + 8, llvm::bit_cast<uint64_t>(0.5));
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.CodePtrRelocSlots.insert(Slot);
  Img.Segments.push_back(std::move(Data));
  for (const auto &[View, Source] :
       bothViews(Img, {Reads, Install, Alone, Later, Below, Single, Last, Owner,
                       Copies, Returns, Result, Moves, Kept})) {
    SCOPED_TRACE(View);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    for (const auto &[Name, Arguments] :
         {std::pair("alone", 1), std::pair("later", 2), std::pair("below", 2),
          std::pair("single", 2), std::pair("last", 4), std::pair("owner", 1),
          std::pair("copies", 0), std::pair("result", 2), std::pair("kept", 2)})
      EXPECT_EQ(pointerCallArguments(body(Source, Name)), Arguments)
          << Name << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Source + R"(
static uint64_t alone1(double a) { return a * 4; }
static uint64_t later1(uint32_t a, double b) { return a * 100 + b * 4; }
static uint64_t below1(double a, uint32_t b) { return a * 4 + b * 100; }
static uint64_t single1(float a, uint32_t b) { return a * 4 + b * 100; }
static uint64_t last1(uint32_t a, uint32_t b, uint32_t c, double d) {
  return a * 1000 + b * 100 + c * 10 + d * 2;
}
static uint64_t owner1(const double *a) { return a[0] * 100 + a[1] * 2; }
static uint64_t kept1(const double *a, uint32_t b) { return a[1] * 2 + b; }
#define ASK(F, ROUTINE, ...)                                                   \
  (((void (*)(void *))(void *)install)((void *)ROUTINE),                       \
   (uint32_t)((uint64_t (*)())(void *)F)(__VA_ARGS__))
int main(void) {
  double number = 2.5, own[2] = {0.5, 3.5}, *where = own;
  float narrow = 1.5f;
  if (ASK(alone, alone1, &number) != 10) return 1;
  if (ASK(later, later1, &number) != 710) return 2;
  if (ASK(below, below1, &number) != 710) return 3;
  if (ASK(single, single1, &narrow) != 306) return 4;
  if (ASK(last, last1, &number) != 1235) return 5;
  if (ASK(owner, owner1, &where) != 357) return 6;
  if (ASK(kept, kept1, own, (void *)0) != 16) return 8;
  return ASK(result, below1) != 902 ? 7 : 0;
}
)",
          {Level, "-std=gnu17", "-Wno-deprecated-non-prototype"});
  }
}
