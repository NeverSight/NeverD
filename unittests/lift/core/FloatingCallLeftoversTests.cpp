//===- FloatingCallLeftoversTests.cpp - Floating call setup evidence ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Call-clobber joins cannot introduce speculative floating arguments.

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace {
using namespace neverd;

const std::map<va_t, std::string> Names{{0x2000, "prepare_callback"},
                                        {0x3000, "consume_scalar"}};

MedFunc joinedCall(Arch Architecture, BinaryFormat Format, unsigned Variant,
                   bool Indirect) {
  const auto &TRI = getTargetRegInfo(Architecture);
  auto Value = [&](MedVar::VarKind Kind, int Id, uint16_t Size,
                   uint64_t Register = 0, int Version = 0) {
    MedVar V;
    V.Kind = Kind;
    V.Id = Id;
    V.Size = Size;
    V.RegOff = Register;
    V.SSAVer = Version;
    V.TheArch = Architecture;
    return V;
  };
  auto Op = [](NdOp Code, MedVar Output, std::initializer_list<MedVar> Inputs) {
    MedOp O;
    O.Opcode = Code;
    O.Output = Output;
    for (const auto &Input : Inputs)
      O.addInput(Input);
    return O;
  };
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "call_scalar";
  F.ReturnType = NdType::makeInt(8, false);
  F.Params = {Value(MedVar::Param, 0, 1)};
  if (Indirect)
    F.Params.push_back(Value(MedVar::Param, 1, 8));
  F.Blocks.resize(4);
  for (unsigned I = 0; I < F.Blocks.size(); ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = F.Entry + I * 0x100;
  }
  F.Blocks[0].Succs = {1, 2};
  F.Blocks[1].Preds = {0};
  F.Blocks[2].Preds = {0};
  F.Blocks[1].Succs = F.Blocks[2].Succs = {3};
  F.Blocks[3].Preds = {1, 2};
  const uint64_t Register = TRI.floatingParamRegs(Format).front();
  const auto First = Value(MedVar::Reg, 10, 16, Register, 1);
  const auto Second = Value(MedVar::Reg, 10, 16, Register, 2);
  const auto Joined = Value(MedVar::Reg, 10, 16, Register, 3);
  for (unsigned I = 0; I < 2; ++I) {
    auto Call = Op(NdOp::CALL, {}, {MedVar::makeConst(0x2000, 8)});
    Call.CallSiteId = I + 1;
    Call.CalleeRegisterArgs = 0;
    Call.CalleeStackArgs = 0;
    Call.CalleeVectorArgs = 0;
    F.Blocks[I].Ops.push_back(Call);
    F.CallClobbers.push_back({I ? Second : First, Call.CallSiteId});
  }
  F.Blocks[0].Ops.push_back(
      Op(NdOp::COND_BR, {}, {MedVar::makeConst(0x1200, 8), F.Params[0]}));
  F.Blocks[1].Ops.push_back(
      Op(NdOp::BRANCH, {}, {MedVar::makeConst(0x1300, 8)}));
  F.Blocks[2].Ops.push_back(
      Op(NdOp::BRANCH, {}, {MedVar::makeConst(0x1300, 8)}));
  PhiNode Phi;
  Phi.Output = Joined;
  Phi.Args = {{1, Second}, {2, First}};
  if (Variant == 1)
    Phi.Args[1].second = MedVar::makeConst(7, 16);
  if (Variant == 2) {
    F.CallClobbers[0].PreservedPrefixSize = 8;
    F.CallClobbers[0].PreservedInput = MedVar::makeConst(7, 16);
  }
  if (Variant == 3) {
    MedStructReturnCandidate Result;
    Result.CallSiteId = 1;
    Result.Fields = {First};
    F.StructReturnCandidates.push_back(Result);
  }
  if (Variant == 4)
    Phi.ExceptionalEntry = MedVar::makeConst(7, 16);
  F.Blocks[3].Phis.push_back(Phi);
  const auto IntegerRegisters = TRI.integerParamRegs(Format);
  for (unsigned I = 0; I != 2; ++I)
    F.Blocks[3].Ops.push_back(
        Op(NdOp::COPY, Value(MedVar::Reg, 30 + I, 8, IntegerRegisters[I], 1),
           {MedVar::makeConst(I ? 29 : 19, 8)}));
  auto Call =
      Op(Indirect ? NdOp::INDIR_CALL : NdOp::CALL, Value(MedVar::Temp, 20, 8),
         {Indirect ? F.Params[1] : MedVar::makeConst(0x3000, 8),
          MedVar::makeConst(19, 8), MedVar::makeConst(29, 8)});
  Call.CalleeRegisterArgs = 2;
  Call.CalleeStackArgs = 0;
  Call.CalleeVectorArgs = -1;
  F.Blocks[3].Ops.push_back(Call);
  F.Blocks[3].Ops.push_back(Op(NdOp::RETURN, {}, {Call.Output}));
  for (auto &Block : F.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      Block.Ops[I].Addr = Block.StartAddr + I * 4;
  return F;
}

TEST(FloatingCallLeftovers, OnlyEntirelyClobberedJoinsEndSpeculativeArguments) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Indirect : {false, true})
        for (unsigned Variant = 0; Variant != 5; ++Variant) {
          SCOPED_TRACE(testing::Message()
                       << unsigned(Architecture) << ':' << unsigned(Format)
                       << ':' << Indirect << ':' << Variant);
          BinaryImage Image;
          Image.Arch = Architecture;
          Image.Format = Format;
          Image.Bits = Bitness::Bits64;
          auto F = joinedCall(Architecture, Format, Variant, Indirect);
          for (unsigned Repeat = 0; Repeat != 2; ++Repeat) {
            recoverCallAbi(F, Architecture, Names, &Image);
            ASSERT_EQ(F.CallInfos.size(), 3u);
            const auto &Arguments = F.CallInfos.back().Args;
            // The explicit integer prefix occupies slots 0 and 1 on Win64;
            // XMM0 cannot introduce a third argument in that convention.
            const bool SharedSlots =
                Architecture == Arch::X64 && Format == BinaryFormat::COFF;
            ASSERT_EQ(Arguments.size(), Variant && !SharedSlots ? 3u : 2u);
            EXPECT_EQ(Arguments[0], MedVar::makeConst(19, 8));
            EXPECT_EQ(Arguments[1], MedVar::makeConst(29, 8));
          }
        }
}

BinaryImage importStubImage(const char *Module, const char *Name) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x3000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xCC);
  Image.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Module = Module;
  Imp.Name = Name;
  Imp.IATAddr = 0x5000;
  Image.Imports.push_back(std::move(Imp));
  EXPECT_TRUE(Image.recordImportStub(0x3000, 0));
  return Image;
}

TEST(FloatingCallLeftovers, AVariadicLibraryRoutineReadsTheVectorsALCounts) {
  // The join holds an earlier call's XMM0 on one path and a constant on the
  // other, which a callee nothing describes takes as a third argument.  A C
  // library's variadic routine reads as many vector registers as AL counts:
  // with AL zero, as `xor eax, eax` sets it before gawk's sscanf, XMM0 is no
  // argument.  An unknown count bounds nothing.
  auto Image = importStubImage("libc.so.6", "__isoc23_sscanf");
  for (const int Count : {-1, 0}) {
    SCOPED_TRACE(Count);
    auto F = joinedCall(Image.Arch, Image.Format, 1, false);
    MedOp &Call = F.Blocks.back().Ops[2];
    ASSERT_EQ(Call.Opcode, NdOp::CALL);
    // As gawk's sscanf, the routine has no argument summary.
    Call.CalleeRegisterArgs = -1;
    Call.VariadicVectorCount = Count;
    recoverCallAbi(F, Image.Arch, Names, &Image);
    ASSERT_EQ(F.CallInfos.size(), 3u);
    EXPECT_EQ(F.CallInfos.back().Args.size(), Count < 0 ? 3u : 2u);
  }
}

TEST(FloatingCallLeftovers, AVariadicDefinitionBehindAStubUsesAL) {
  // A call through the PLT borrows its argument layout from the definition.
  // The local definition saves XMM arguments, the stub itself does not.
  auto Image = importStubImage("", "emit_values");
  constexpr va_t Definition = 0x3800;
  const std::map<va_t, PointerVariableCallee> Slots{{0x5000, {"", Definition}}};
  std::map<va_t, int> Registers{{Definition, 2}}, Total{{Definition, 2}};
  std::map<va_t, bool> Variadic{{Definition, true}};
  const std::set<va_t> VectorCallees{Definition};
  for (const int Count : {-1, 0, 1}) {
    SCOPED_TRACE(Count);
    auto F = joinedCall(Image.Arch, Image.Format, 1, false);
    MedOp &Call = F.Blocks.back().Ops[2];
    ASSERT_EQ(Call.Opcode, NdOp::CALL);
    Call.CalleeRegisterArgs = -1;
    Call.VariadicVectorCount = Count;
    recoverCallAbi(F, Image.Arch, Names, &Image, &Registers, &Total, nullptr,
                   nullptr, nullptr, nullptr, &Variadic, nullptr, nullptr,
                   nullptr, &VectorCallees, &Slots);
    ASSERT_EQ(F.CallInfos.size(), 3u);
    const auto &Recovered = F.CallInfos.back();
    EXPECT_EQ(Recovered.TargetAddr, 0x3000u);
    ASSERT_EQ(Recovered.Args.size(), Count == 0 ? 2u : 3u);
    EXPECT_EQ(Recovered.Args[0], MedVar::makeConst(19, 8));
    EXPECT_EQ(Recovered.Args[1], MedVar::makeConst(29, 8));
    if (Count != 0)
      EXPECT_EQ(Recovered.Args[2], F.Blocks.back().Phis[0].Output);
  }
}

TEST(FloatingCallLeftovers, AVariadicStubTakesJoinedIntegerArguments) {
  // AL rules out the floating bank. An extra integer can still be set
  // before the join or in the block containing the call.
  auto Image = importStubImage("", "emit_values");
  constexpr va_t Definition = 0x3800;
  const std::map<va_t, PointerVariableCallee> Slots{{0x5000, {"", Definition}}};
  std::map<va_t, int> Registers{{Definition, 2}}, Total{{Definition, 2}};
  const auto Args = getTargetRegInfo(Image.Arch).integerParamRegs(Image.Format);
  enum Setup { Joined, Missing, Clobbered, Local, Gap, LiveIn, AfterJoin };
  for (bool Open : {false, true})
    for (Setup How :
         {Joined, Missing, Clobbered, Local, Gap, LiveIn, AfterJoin}) {
      SCOPED_TRACE(testing::Message() << Open << '/' << How);
      auto F = joinedCall(Image.Arch, Image.Format, 0, false);
      auto &Join = F.Blocks.back();
      auto Write = Join.Ops.front();
      Join.Ops.erase(Join.Ops.begin(), Join.Ops.begin() + 2);
      auto &Call = Join.Ops.front();
      ASSERT_EQ(Call.Opcode, NdOp::CALL);
      Call.NumInputs = 1;
      Call.CalleeRegisterArgs = -1;
      Call.CalleeStackArgs = -1;
      Call.VariadicVectorCount = 0;
      const bool HasJoin = How == Joined || How == Missing ||
                           How == Clobbered || How == AfterJoin;
      for (int I = 0; I != (HasJoin ? 3 : 2); ++I) {
        auto &Phi = Join.Phis.emplace_back();
        Phi.Output.Kind = MedVar::Reg;
        Phi.Output.TheArch = Image.Arch;
        Phi.Output.SSAVer = 1;
        Phi.Output.RegOff = Args[I];
        Phi.Output.Size = 8;
        Phi.Output.Id = 30 + I;
        Phi.Args = {{1, MedVar::makeConst(11 + I, 8)},
                    {2, MedVar::makeConst(21 + I, 8)}};
      }
      if (How == Missing)
        Join.Phis.back().Args.front().second =
            MedVar::makeUnspecified(8, Image.Arch);
      if (How == Clobbered) {
        MedVar Value = Join.Phis.back().Output;
        ++Value.SSAVer;
        Join.Phis.back().Args.front().second = Value;
        F.CallClobbers.push_back({Value, 2});
      }
      if (!HasJoin || How == AfterJoin) {
        const int I = How == Gap || How == AfterJoin ? 3 : 2;
        Write.Output.RegOff = Args[I];
        Write.Output.Id = 30 + I;
        if (How == LiveIn) {
          Write.Inputs[0] = Write.Output;
          Write.Inputs[0].SSAVer = 0;
        }
        Join.Ops.insert(Join.Ops.begin(), Write);
      }
      std::map<va_t, bool> Variadic{{Definition, Open}};
      const std::set<va_t> VectorCallees =
          Open ? std::set<va_t>{Definition} : std::set<va_t>{};
      recoverCallAbi(F, Image.Arch, Names, &Image, &Registers, &Total, nullptr,
                     nullptr, nullptr, nullptr, &Variadic, nullptr, nullptr,
                     nullptr, &VectorCallees, &Slots);
      ASSERT_EQ(F.CallInfos.size(), 3u);
      const auto &Recovered = F.CallInfos.back();
      const unsigned Extra = How == AfterJoin                ? 2
                             : How == Joined || How == Local ? 1
                                                             : 0;
      ASSERT_EQ(Recovered.Args.size(), 2u + (Open ? Extra : 0u));
      for (size_t I = 0;
           I < std::min(Recovered.Args.size(), Join.Phis.size() - 1); ++I)
        EXPECT_EQ(Recovered.Args[I], Join.Phis[I + 1].Output);
      if (Open && (How == Local || How == AfterJoin))
        EXPECT_EQ(Recovered.Args.back(), Write.Inputs[0]);
    }
}

TEST(FloatingCallLeftovers, AProgramsOwnErrCallStaysAReturningCall) {
  // gawk takes its C library from libc.so.6 and defines its own err, which
  // returns.  The LLVM emitter marked a call to it noreturn by err's name
  // alone while the callee was still a declaration, so LLVM C printed
  // __builtin_unreachable() after each call.  Only the call's own proof
  // (MedOp::DoesNotReturn) says such a routine never returns.
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.DynInfo.NeededLibs = {"libc.so.6"};
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x2000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xC3);
  Image.Segments.push_back(std::move(Text));
  Symbol Err = Symbol::makeFunc(0x2000);
  Err.Name = "err";
  Image.Symbols.push_back(std::move(Err));
  const std::map<va_t, std::string> Callees{{0x2000, "err"}};
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "warn_saved";
  F.ReturnType = NdType::makeVoid();
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  F.Blocks[0].StartAddr = F.Entry;
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(0x2000, 8));
  Call.CallSiteId = 1;
  Call.CalleeRegisterArgs = 0;
  Call.CalleeStackArgs = 0;
  Call.CalleeVectorArgs = 0;
  Call.Addr = F.Entry;
  F.Blocks[0].Ops.push_back(Call);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = F.Entry + 5;
  F.Blocks[0].Ops.push_back(Return);
  recoverCallAbi(F, Image.Arch, Callees, &Image);
  llvm::LLVMContext Context;
  MedLLVMEmitter Emitter;
  auto Module =
      Emitter.emit({F}, Context, "own_err", Image.Arch,
                   {Callees.begin(), Callees.end()}, &Image, Image.Format);
  ASSERT_TRUE(Module);
  unsigned Calls = 0;
  for (const llvm::Function &Function : *Module)
    for (const llvm::BasicBlock &Block : Function)
      for (const llvm::Instruction &Instruction : Block)
        if (const auto *Site = llvm::dyn_cast<llvm::CallBase>(&Instruction))
          if (const llvm::Function *Callee = Site->getCalledFunction();
              Callee && Callee->getName() == "err") {
            ++Calls;
            EXPECT_FALSE(Site->doesNotReturn());
          }
  EXPECT_EQ(Calls, 1u);
}

TEST(FloatingCallLeftovers, ADeclarationSaysWhetherAnImportReturnsAFloat) {
  // What a routine declared to return an integer leaves in the vector result
  // register is no result; a long double may be one, as MSVC's and Darwin's
  // are doubles there, unless the ABI returns it on the x87 stack.
  struct Case {
    const char *Routine;
    Arch Architecture;
    BinaryFormat Format;
    std::optional<bool> Float;
  };
  constexpr va_t Slot = 0x2000;
  for (const Case &C : {
           Case{"atoi", Arch::X64, BinaryFormat::ELF, false},
           Case{"free", Arch::X64, BinaryFormat::ELF, false},
           Case{"getenv", Arch::AArch64, BinaryFormat::ELF, false},
           Case{"atof", Arch::X64, BinaryFormat::ELF, true},
           Case{"pow", Arch::X64, BinaryFormat::COFF, true},
           Case{"strtold", Arch::X64, BinaryFormat::ELF, false},
           Case{"_strtold", Arch::X64, BinaryFormat::MachO, false},
           Case{"strtold", Arch::X64, BinaryFormat::COFF, std::nullopt},
           Case{"strtold", Arch::AArch64, BinaryFormat::ELF, std::nullopt},
           Case{"_strtold", Arch::AArch64, BinaryFormat::MachO, std::nullopt},
           Case{"csqrt", Arch::X64, BinaryFormat::ELF, std::nullopt},
           Case{"undescribed", Arch::X64, BinaryFormat::ELF, std::nullopt},
       }) {
    SCOPED_TRACE(testing::Message()
                 << C.Routine << " " << getArchName(C.Architecture) << " "
                 << static_cast<int>(C.Format));
    BinaryImage Image;
    Image.Arch = C.Architecture;
    Image.Format = C.Format;
    Image.Bits = Bitness::Bits64;
    Import Routine;
    Routine.Name = C.Routine;
    Routine.IATAddr = Slot;
    Image.Imports.push_back(Routine);
    EXPECT_EQ(importReturnsFloat(Image, Slot), C.Float);
    EXPECT_EQ(importReturnsFloat(Image, Slot + 8), std::nullopt);
  }
}

TEST(FloatingCallLeftovers, KnownFloatingConsumersRetainUnavailableInputs) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  auto F = joinedCall(Image.Arch, Image.Format, 0, false);
  const std::map<va_t, int> Counts{{0x3000, 1}};
  recoverCallAbi(F, Image.Arch, Names, &Image, nullptr, nullptr, &Counts);
  ASSERT_EQ(F.CallInfos.size(), 3u);
  ASSERT_EQ(F.CallInfos.back().Args.size(), 3u);
  EXPECT_EQ(F.CallInfos.back().Args.back(), F.Blocks.back().Phis[0].Output);
}

TEST(FloatingCallLeftovers, FloatingReturnJoinsRemainArgumentsInAnyBlockOrder) {
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    auto F = joinedCall(Image.Arch, Image.Format, 0, true);
    // Both producers are in the branch arms. The join may be visited before
    // either producer's floating result has been rebound from its clobber.
    F.Blocks[2].Ops.insert(F.Blocks[2].Ops.begin(), F.Blocks[0].Ops.front());
    F.Blocks[0].Ops.erase(F.Blocks[0].Ops.begin());
    for (auto &Block : F.Blocks)
      for (auto &Call : Block.Ops)
        if (Call.CallSiteId) {
          Call.Output.Kind = MedVar::Reg;
          Call.Output.Id = 50;
          Call.Output.SSAVer = Call.CallSiteId;
          Call.Output.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
          Call.Output.Size = 8;
          Call.Output.TheArch = Image.Arch;
        }
    if (Reverse)
      std::swap(F.Blocks[1], F.Blocks[3]);
    const std::map<va_t, uint16_t> Results{{0x2000, 8}};
    for (unsigned Repeat = 0; Repeat != 2; ++Repeat) {
      recoverCallAbi(F, Image.Arch, Names, &Image, nullptr, nullptr, nullptr,
                     &Results);
      ASSERT_EQ(F.CallInfos.size(), 3u);
      for (const auto &Call : F.CallInfos)
        if (Call.IsIndirect)
          EXPECT_EQ(Call.Args.size(), 3u);
    }
  }
}

TEST(FloatingCallLeftovers,
     BothSourceRoutesExecuteEveryBranchWithoutPhantomFP) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = Format;
    Image.Bits = Bitness::Bits64;
    auto F = joinedCall(Image.Arch, Format, 0, false);
    recoverCallAbi(F, Image.Arch, Names, &Image);
    ASSERT_EQ(F.CallInfos.back().Args.size(), 2u);
    llvm::LLVMContext Context;
    MedLLVMEmitter Emitter;
    Emitter.setPreserveUnknownSourceValues(true);
    auto Module = Emitter.emit({F}, Context, "call_leftovers", Image.Arch,
                               {Names.begin(), Names.end()}, &Image, Format);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    Pipeline::optimizeOrPromoteModule(*Module);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(testing::Message() << unsigned(Format) << ':' << LLVM);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      if (LLVM) {
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, Output, {}));
      } else {
        MedToHighConverter Converter;
        Converter.setFuncNames(&Names);
        auto High = Converter.convert(F, Image.Arch);
        ASSERT_TRUE(HighCEmitter().emit({High}, Output));
      }
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      const std::string Provider =
          R"(
#include <stdint.h>
static unsigned preparations, observations;
)" + std::string(LLVM ? "uint64_t" : "int") +
          " prepare_callback(void) { ++preparations; return 0; }\n" +
          std::string(LLVM ? "uint64_t consume_scalar(uint64_t a, uint64_t b)"
                           : "int64_t consume_scalar(int64_t a, int64_t b)") +
          R"( {
  ++observations;
  return a == 19 && b == 29 ? UINT64_C(0x123456789ABCDE) : 0;
}
)";
      const std::string Main = R"(
int main(void) {
  if (call_scalar(0) != UINT64_C(0x123456789ABCDE)) return 1;
  if (call_scalar(1) != UINT64_C(0x123456789ABCDE)) return 2;
  return observations != 2 || preparations != 3;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Provider + Source + Main,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}
} // namespace
