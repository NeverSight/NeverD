#include "../../../lib/loader/Swift/SwiftErrorRuntime.h"
#include "../../../lib/pipeline/PipelineReturnModelingDetail.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighSwiftErrorProjection.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedSourceParameterUses.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace neverd {
void narrowSourceConcatLocals(HighFunc &Function);
}

namespace {
using namespace neverd;

void executeC(const std::string &Source, bool Math);

TEST(SourceABI, ComplexValuesAreNotOrdinaryFloatingRecords) {
  for (const uint16_t Bytes : {4, 8}) {
    auto Complex = NdType::makeComplex(Bytes);
    ASSERT_TRUE(Complex);
    EXPECT_EQ(sourceComplexComponentBytes(Complex), Bytes);
    EXPECT_TRUE(equalSourceTypes(Complex, NdType::makeComplex(Bytes)));
    auto Record = NdType::makeStruct(
        {NdType::makeFloat(Bytes), NdType::makeFloat(Bytes)});
    ASSERT_TRUE(Record);
    Record->Passing = NdRecordPassing::ByValue;
    EXPECT_FALSE(equalSourceTypes(Complex, Record));
    EXPECT_FALSE(equalSourceTypes(Record, Complex));
    EXPECT_TRUE(sourceAggregateMembers(Complex).empty());
    EXPECT_TRUE(sourceAggregateMembers(NdType::makeStruct({Complex})).empty());
    EXPECT_EQ(typeToC(Complex),
              Bytes == 4 ? "float _Complex" : "double _Complex");
    Complex->SourceName = typeToC(Complex);
    EXPECT_FALSE(
        isMsvcClassValueReturn(Complex, Arch::X64, BinaryFormat::COFF));
    auto Bad = std::make_shared<NdType>(*Complex);
    Bad->ScalarLeaves[1].Offset = 0;
    EXPECT_FALSE(sourceComplexComponentBytes(Bad));
    EXPECT_FALSE(equalSourceTypes(Bad, Bad));
    EXPECT_THROW(typeToC(Bad), std::invalid_argument);
    Bad = std::make_shared<NdType>(*Complex);
    Bad->Fields[1] = NdType::makeInt(Bytes);
    EXPECT_FALSE(equalSourceTypes(Bad, Bad));
  }
  EXPECT_FALSE(NdType::makeComplex(0));
  EXPECT_FALSE(NdType::makeComplex(2));
  EXPECT_FALSE(NdType::makeComplex(16));
}

TEST(SourceABI, ComplexConstructionAndProjectionPreserveComponentBits) {
  for (const uint16_t Bytes : {4, 8}) {
    SCOPED_TRACE(Bytes);
    const auto Scalar = NdType::makeFloat(Bytes);
    const auto Complex = NdType::makeComplex(Bytes);
    const auto Integer = NdType::makeInt(Bytes, false);
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "make_complex";
    Function.ReturnType = Complex;
    std::vector<ExprPtr> Parts;
    for (unsigned I = 0; I != 2; ++I) {
      Function.Params.push_back({I ? "imaginary" : "real", Integer});
      MedVar Parameter;
      Parameter.Kind = MedVar::Param;
      Parameter.Id = I;
      Parameter.Size = Bytes;
      Parts.push_back(
          HighExpr::makeBitCast(HighExpr::makeVar(Parameter, Integer), Scalar));
    }
    auto Value = HighExpr::makeRecord(Complex, Parts);
    ASSERT_EQ(Value->Kind, ExprKind::Record);
    auto Imaginary = HighExpr::makeRecordField(Value, Bytes, Bytes);
    EXPECT_TRUE(equalSourceTypes(Imaginary->Type, Scalar));
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = Value;
    Function.Body = {Return};
    HighFunc Projection = Function;
    Projection.Entry += 0x100;
    Projection.Name = "imaginary_bits";
    Projection.ReturnType = Integer;
    Projection.Body[0].RetVal = HighExpr::makeBitCast(Imaginary, Integer);
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    ASSERT_TRUE(HighCEmitter().emit({Function, Projection}, OS, Options));
    EXPECT_NE(Source.find("__builtin_complex("), std::string::npos);
    const std::string Word = Bytes == 4 ? "uint32_t" : "uint64_t";
    Source += "\nint main(void) { const " + Word + " values[] = {0, " +
              (Bytes == 4 ? "0x80000000u, 0x7fc01234u, 0xff800000u"
                          : "0x8000000000000000ull, 0x7ff8000000001234ull, "
                            "0xfff0000000000000ull") +
              "}; for (unsigned i=0;i<4;++i) for(unsigned j=0;j<4;++j) { " +
              typeToC(Complex) + " z=make_complex(values[i],values[j]); " +
              typeToC(Scalar) + " r=__real__ z, m=__imag__ z; " + Word +
              " a,b; __builtin_memcpy(&a,&r,sizeof(a)); "
              "__builtin_memcpy(&b,&m,sizeof(b)); "
              "if(a!=values[i] || b!=values[j] || "
              "imaginary_bits(values[i],values[j])!=values[j]) return 1; "
              "} return 0; }\n";
    executeC(Source, false);
  }
}

TEST(SourceABI, ParameterOnlyBindingKeepsPhysicalComplexResults) {
  for (const Arch Architecture :
       {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32, Arch::MIPS64N32EL,
        Arch::MIPS64, Arch::MIPS64EL})
    for (const uint16_t Bytes : {4, 8}) {
      SCOPED_TRACE(getArchName(Architecture));
      SCOPED_TRACE(Bytes);
      const auto &Registers = getTargetRegInfo(Architecture);
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.Name = "physical_complex";
      Function.ReturnType = NdType::makeComplex(Bytes);
      Function.SourceParametersBound = true;
      // The entry adapter binds parameters, without replacing the RETURN's
      // physical carriers with a source aggregate operand.
      ASSERT_FALSE(Function.SourceTypeHint);
      Function.Blocks.resize(1);
      auto &Block = Function.Blocks.front();
      Block.Id = 0;
      Block.StartAddr = Function.Entry;
      for (unsigned I = 0; I != 2; ++I) {
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.Id = I;
        Parameter.RegOff = Registers.IntParamRegs[I];
        Parameter.Size = Bytes;
        Parameter.TheArch = Architecture;
        Function.Params.push_back(Parameter);
        Function.TypedParams.push_back(
            {I ? "imaginary" : "real", NdType::makeInt(Bytes, false)});
        MedOp Copy;
        Copy.Opcode = NdOp::COPY;
        Copy.Addr = Function.Entry + 4 * I;
        Copy.Output.Kind = MedVar::Reg;
        Copy.Output.RegOff = Registers.FPReturnRegs[I];
        Copy.Output.Id = 10 + I;
        Copy.Output.SSAVer = 1;
        Copy.Output.Size = Bytes;
        Copy.Output.TheArch = Architecture;
        Copy.addInput(Parameter);
        Block.Ops.push_back(Copy);
        Function.MultiReturn.push_back(
            {Registers.FPReturnRegs[I], Bytes, true});
      }
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Function.Entry + 8;
      Return.addInput(MedVar::makeConst(123, 4));
      Block.Ops.push_back(Return);
      auto High = MedToHighConverter().convert(Function, Architecture);
      unsigned Returns = 0;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        if (Statement.Kind != StmtKind::Return)
          return;
        ++Returns;
        ASSERT_TRUE(Statement.RetVal);
        EXPECT_EQ(Statement.RetVal->Kind, ExprKind::Record);
        EXPECT_TRUE(
            equalSourceTypes(Statement.RetVal->Type, Function.ReturnType));
      });
      ASSERT_EQ(Returns, 1u);
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = BinaryFormat::ELF;
      ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
      const std::string Word = Bytes == 4 ? "uint32_t" : "uint64_t";
      Source += "\nint main(void) { const " + Word + " values[] = {0, " +
                (Bytes == 4 ? "0x80000000u, 0x7fc01234u, 0xff800000u"
                            : "0x8000000000000000ull, 0x7ff8000000001234ull, "
                              "0xfff0000000000000ull") +
                "}; for (unsigned i=0;i<4;++i) for(unsigned j=0;j<4;++j) { " +
                typeToC(Function.ReturnType) +
                " z=physical_complex(values[i],values[j]); " +
                typeToC(NdType::makeFloat(Bytes)) +
                " r=__real__ z, m=__imag__ z; " + Word +
                " a,b; __builtin_memcpy(&a,&r,sizeof(a)); "
                "__builtin_memcpy(&b,&m,sizeof(b)); "
                "if(a!=values[i] || b!=values[j]) return 1; "
                "} return 0; }\n";
      executeC(Source, false);
    }
}

TEST(SourceABI, SourceCallsReplaceGenericRegisterArgumentSummaries) {
  for (const auto Architecture : {Arch::X64, Arch::AArch64}) {
    for (const bool SwiftContext : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(SwiftContext);
      SourceFunctionTypeHint Hint;
      Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
      Hint.ReturnType = NdType::makeInt(8);
      Hint.Parameters = {
          {"first", SwiftContext ? NdType::makeInt(8) : NdType::makeFloat(8)},
          {"second", SwiftContext ? NdType::makePtr(NdType::makeVoid())
                                  : NdType::makeInt(4)}};
      std::string Error;
      if (SwiftContext) {
        Hint.Parameters[1].TheRole =
            SourceParameterTypeHint::Role::SwiftContext;
        ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error))
            << Error;
      } else {
        ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Architecture, Error))
            << Error;
      }
      const auto &TRI = getTargetRegInfo(Architecture);
      LowFunc Low;
      Low.Entry = 0x1000;
      LowBlock Block;
      Block.Id = 0;
      Block.StartAddr = Low.Entry;
      Block.EndAddr = Low.Entry + 8;
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = Low.Entry;
      Call.Output = NdVar::reg(TRI.IntReturnReg, 8);
      Call.addInput(NdVar::cst(0x2000, 8));
      LowOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Low.Entry + 4;
      Return.addInput(Call.Output);
      Block.Ops = {Call, Return};
      Low.Blocks = {Block};
      GPRReadWidths Reads{};
      // A generic SysV summary orders integer arguments before vector ones
      // and does not describe Swift's dedicated context register. The source
      // ABI must publish its own order and lanes exactly once before SSA.
      Reads[x86reg::RDI / 8] = SwiftContext ? 8 : 4;
      if (!SwiftContext)
        Reads[kX64VectorFamilyBase] = 8;
      const std::map<va_t, GPRReadWidths> Summaries{{0x2000, Reads}};
      const std::map<va_t, SourceFunctionTypeHint> Hints{{0x2000, Hint}};
      LowToMedConverter Converter;
      Converter.setSourceCallHintsEnabled(true);
      Converter.setSourceCalleeTypeHints(&Hints);
      Converter.setCallEntryReadGPRs(&Summaries);
      // Standalone source clients use the same explicit contract outside
      // Mach-O. Native-image runtime discovery retains its separate gate.
      for (const auto Format : {BinaryFormat::MachO, BinaryFormat::ELF}) {
        SCOPED_TRACE(static_cast<unsigned>(Format));
        auto Med = Converter.convert(Low, Architecture, Format);
        const std::map<va_t, std::string> Names{{0x2000, "typed_helper"}};
        recoverCallAbi(Med, Architecture, Names);
        ASSERT_EQ(Med.CallInfos.size(), 1U);
        const auto &Info = Med.CallInfos.front();
        ASSERT_TRUE(Info.SourceCallHint);
        EXPECT_TRUE(equalSourceABIs(Info.SourceCallHint->Signature, Hint));
        ASSERT_EQ(Info.Args.size(), 2U);
        for (size_t I = 0; I < Info.Args.size(); ++I) {
          EXPECT_EQ(Info.Args[I].RegOff,
                    Hint.Parameters[I].Location.RegisterOffset);
          EXPECT_EQ(Info.Args[I].Size, Hint.Parameters[I].Location.ValueBytes);
        }
        for (const auto &B : Med.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.SourceCallHint) {
              EXPECT_EQ(Op.CalleeRegisterArgs, -1);
              EXPECT_EQ(Op.CalleeVectorArgs, -1);
              EXPECT_EQ(Op.CalleeVectorArgWidths, 0U);
            }
      }
    }
  }
}

TEST(SourceABI, UnboundSourceCallsRetainGenericArguments) {
  for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
    SCOPED_TRACE(Mutation);
    SourceFunctionTypeHint Hint;
    Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
    Hint.ReturnType = NdType::makeInt(8);
    Hint.Parameters = {{"value", NdType::makeInt(8)}};
    std::string Error;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Arch::X64, Error)) << Error;
    if (Mutation == 1)
      Hint.Architecture = Arch::AArch64;
    if (Mutation == 2)
      Hint.Parameters[0].Location.ValueBytes = 3;
    LowFunc Low;
    Low.Entry = 0x1000;
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Low.Entry + 8;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Low.Entry;
    Call.Output = NdVar::reg(x86reg::RAX, 8);
    Call.addInput(NdVar::cst(0x2000, 8));
    if (Mutation == 4) {
      Call.addInput(NdVar::reg(x86reg::RDI, 4));
      Call.addInput(NdVar::reg(x86reg::RSI, 8));
    }
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Low.Entry + 4;
    Return.addInput(Call.Output);
    Block.Ops = {Call, Return};
    Low.Blocks = {Block};
    GPRReadWidths Reads{};
    Reads[x86reg::RDI / 8] = 4;
    Reads[x86reg::RSI / 8] = 8;
    const std::map<va_t, GPRReadWidths> Summaries{{0x2000, Reads}};
    const std::map<va_t, SourceFunctionTypeHint> Hints{
        {Mutation == 3 ? 0x3000 : 0x2000, Hint}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(Mutation != 0);
    Converter.setSourceCalleeTypeHints(&Hints);
    Converter.setCallEntryReadGPRs(&Summaries);
    const std::map<va_t, FormattedCall> Formatted{
        {Call.Addr, {{{x86reg::RDI, 4}, {x86reg::RSI, 8}}}}};
    if (Mutation == 5)
      Converter.setFormattedCalls(&Formatted);
    auto Med = Converter.convert(Low, Arch::X64, BinaryFormat::MachO);
    const auto &Ops = Med.Blocks.front().Ops;
    const auto It = std::find_if(Ops.begin(), Ops.end(), [](const MedOp &Op) {
      return Op.Opcode == NdOp::CALL;
    });
    ASSERT_NE(It, Ops.end());
    EXPECT_FALSE(It->SourceCallHint);
    EXPECT_EQ(It->ExactArguments, Mutation == 5);
    ASSERT_EQ(It->NumInputs, 3U);
    EXPECT_EQ(It->Inputs[1].RegOff, x86reg::RDI);
    EXPECT_EQ(It->Inputs[1].Size, 4U);
    EXPECT_EQ(It->Inputs[2].RegOff, x86reg::RSI);
    EXPECT_EQ(It->Inputs[2].Size, 8U);
  }
}

TEST(SourceABI, PrototypeArgumentCountsDoNotReplaceExplicitOperands) {
  SourceFunctionTypeHint Hint;
  Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Hint.ReturnType = NdType::makeInt(8);
  Hint.Parameters = {{"first", NdType::makeInt(4)},
                     {"second", NdType::makeInt(8)}};
  std::string Error;
  ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Arch::AArch64, Error)) << Error;
  LowFunc Low;
  Low.Entry = 0x1000;
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = Low.Entry + 8;
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = Low.Entry;
  Call.Output = NdVar::reg(a64reg::X0, 8);
  Call.addInput(NdVar::cst(0x2000, 8));
  Call.addInput(NdVar::cst(11, 4));
  Call.addInput(NdVar::cst(22, 8));
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Low.Entry + 4;
  Return.addInput(Call.Output);
  Block.Ops = {Call, Return};
  Low.Blocks = {Block};
  const std::map<va_t, int> Counts{{0x2000, 2}};
  const std::map<va_t, SourceFunctionTypeHint> Hints{{0x2000, Hint}};
  LowToMedConverter Converter;
  Converter.setSourceCallHintsEnabled(true);
  Converter.setSourceCalleeTypeHints(&Hints);
  Converter.setCallEntryArgumentCounts(&Counts);
  auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::COFF);
  const auto &Ops = Med.Blocks.front().Ops;
  const auto It = std::find_if(Ops.begin(), Ops.end(), [](const MedOp &Op) {
    return Op.Opcode == NdOp::CALL;
  });
  ASSERT_NE(It, Ops.end());
  EXPECT_FALSE(It->SourceCallHint);
  ASSERT_EQ(It->NumInputs, 3U);
  ASSERT_TRUE(It->Inputs[1].isConst());
  EXPECT_EQ(It->Inputs[1].ConstVal, 11U);
  ASSERT_TRUE(It->Inputs[2].isConst());
  EXPECT_EQ(It->Inputs[2].ConstVal, 22U);
}

TEST(SourceABI, NativeAArch64FullQRegisterRequiresVectorCarrier) {
  SourceFunctionTypeHint Hint;
  Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Hint.Architecture = Arch::AArch64;
  Hint.HasExplicitABI = true;
  Hint.ReturnType = NdType::makeVoid();
  auto Vector = NdType::makeInt(16);
  Vector->SourceName = kSourceAArch64Vector128CType;
  Hint.Parameters = {{"payload", Vector}};
  Hint.Parameters[0].Location = {SourceABICarrierKind::FloatingRegister,
                                 a64reg::V0, 0, 16};
  std::string Error;
  ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;

  auto Scalar = NdType::makeInt(16);
  EXPECT_FALSE(equalSourceTypes(Vector, Scalar));
  auto Bad = Hint;
  Bad.Parameters[0].Type = Scalar;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters[0].Location.ValueBytes = 8;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters[0].Location.Kind = SourceABICarrierKind::IntegerRegister;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters[0].Location.RegisterOffset =
      getTargetRegInfo(Arch::AArch64).FPParamRegs[1];
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Origin = SourceFunctionTypeHint::OriginKind::DarwinSDK;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Architecture = Arch::X64;
  EXPECT_FALSE(validateSourceABI(Bad, Error));

  Hint.Parameters.push_back({"next_payload", Vector});
  Hint.Parameters[1].Location = {SourceABICarrierKind::FloatingRegister,
                                 a64reg::V(1), 0, 16};
  EXPECT_TRUE(validateSourceABI(Hint, Error)) << Error;
  Bad = Hint;
  Bad.Parameters[1].Location.RegisterOffset = a64reg::V(2);
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters.erase(Bad.Parameters.begin());
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Hint.Parameters[0].Type = NdType::makeFloat(8);
  Hint.Parameters[0].Location.ValueBytes = 8;
  EXPECT_TRUE(validateSourceABI(Hint, Error)) << Error;
}

TEST(SourceABI, NativeAArch64TwoFullQRegistersEmitExecutableSource) {
  SourceFunctionTypeHint Hint;
  Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Hint.Architecture = Arch::AArch64;
  Hint.HasExplicitABI = true;
  Hint.ReturnType = NdType::makeInt(8);
  Hint.ReturnLocation = {SourceABICarrierKind::IntegerRegister, a64reg::X0, 0,
                         8};
  auto Vector = NdType::makeInt(16);
  Vector->SourceName = kSourceAArch64Vector128CType;
  Hint.Parameters = {{"payload", Vector}, {"next_payload", Vector}};
  Hint.Parameters[0].Location = {SourceABICarrierKind::FloatingRegister,
                                 a64reg::V0, 0, 16};
  Hint.Parameters[1].Location = {SourceABICarrierKind::FloatingRegister,
                                 a64reg::V(1), 0, 16};
  std::string Error;
  ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "vector_word_xor";
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = Low.Entry + 32;
  LowOp Extract;
  Extract.Opcode = NdOp::SUBBYTES;
  Extract.Addr = Low.Entry;
  Extract.Output = NdVar::tmp(0, 8);
  Extract.addInput(NdVar::reg(a64reg::V0, 16));
  Extract.addInput(NdVar::cst(0, 4));
  LowOp ExtractHigh = Extract;
  ExtractHigh.Addr = Low.Entry + 4;
  ExtractHigh.Output = NdVar::tmp(1, 8);
  ExtractHigh.Inputs[1] = NdVar::cst(8, 4);
  LowOp ExtractNext = Extract;
  ExtractNext.Addr = Low.Entry + 8;
  ExtractNext.Output = NdVar::tmp(2, 8);
  ExtractNext.Inputs[0] = NdVar::reg(a64reg::V(1), 16);
  LowOp ExtractNextHigh = ExtractNext;
  ExtractNextHigh.Addr = Low.Entry + 12;
  ExtractNextHigh.Output = NdVar::tmp(3, 8);
  ExtractNextHigh.Inputs[1] = NdVar::cst(8, 4);
  LowOp Combine;
  Combine.Opcode = NdOp::INT_XOR;
  Combine.Addr = Low.Entry + 16;
  Combine.Output = NdVar::tmp(4, 8);
  Combine.addInput(Extract.Output);
  Combine.addInput(ExtractHigh.Output);
  LowOp CombineNext = Combine;
  CombineNext.Addr = Low.Entry + 20;
  CombineNext.Output = NdVar::tmp(5, 8);
  CombineNext.Inputs[0] = ExtractNext.Output;
  CombineNext.Inputs[1] = ExtractNextHigh.Output;
  LowOp CombineBoth = Combine;
  CombineBoth.Addr = Low.Entry + 24;
  CombineBoth.Output = NdVar::reg(a64reg::X0, 8);
  CombineBoth.Inputs[0] = Combine.Output;
  CombineBoth.Inputs[1] = CombineNext.Output;
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Low.Entry + 28;
  Return.addInput(NdVar::reg(a64reg::X0, 8));
  Block.Ops = {Extract, ExtractHigh, ExtractNext, ExtractNextHigh,
               Combine, CombineNext, CombineBoth, Return};
  Low.Blocks = {Block};
  std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, Hint}};
  LowToMedConverter Converter;
  Converter.setSourceCalleeTypeHints(&Hints);
  auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::MachO);
  Med.SourceTypeHint = Hint;
  inferMedTypes(Med, Arch::AArch64);
  ASSERT_TRUE(Med.SourceTypeHint);
  auto High = MedToHighConverter().convert(Med, Arch::AArch64);
  ASSERT_TRUE(High.SourceTypeHint);

  LowFunc Forward;
  Forward.Entry = 0x1100;
  Forward.Name = "vector_forward";
  LowBlock ForwardBlock;
  ForwardBlock.Id = 0;
  ForwardBlock.StartAddr = Forward.Entry;
  ForwardBlock.EndAddr = Forward.Entry + 8;
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = Forward.Entry;
  Call.addInput(NdVar::cst(Low.Entry, 8));
  LowOp ForwardReturn;
  ForwardReturn.Opcode = NdOp::RETURN;
  ForwardReturn.Addr = Forward.Entry + 4;
  ForwardReturn.addInput(NdVar::reg(a64reg::X0, 8));
  ForwardBlock.Ops = {Call, ForwardReturn};
  Forward.Blocks = {ForwardBlock};
  Converter.setSourceCallHintsEnabled(true);
  auto ForwardMed =
      Converter.convert(Forward, Arch::AArch64, BinaryFormat::MachO);
  ForwardMed.SourceTypeHint = Hint;
  const std::map<va_t, std::string> Names{{Low.Entry, Low.Name}};
  recoverCallAbi(ForwardMed, Arch::AArch64, Names);
  inferMedTypes(ForwardMed, Arch::AArch64);
  MedToHighConverter HighConverter;
  HighConverter.setFuncNames(&Names);
  auto ForwardHigh = HighConverter.convert(ForwardMed, Arch::AArch64);
  ASSERT_TRUE(ForwardHigh.SourceTypeHint);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  ASSERT_TRUE(HighCEmitter().emit({ForwardHigh, High}, OS, Options));
  OS.flush();
  EXPECT_NE(Source.find("vector_size(16)"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__builtin_bit_cast(uint8_t"), std::string::npos)
      << Source;
  executeC(Source + R"(
int main(void) {
  uint8_t __attribute__((vector_size(16))) payload = {
      0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
      0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
  uint8_t __attribute__((vector_size(16))) next_payload = {
      0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
      0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  return vector_forward(payload, next_payload) ==
                 (UINT64_C(0xfedcba9876543210) ^
                  UINT64_C(0xefcdab8967452301) ^
                  UINT64_C(0x1122334455667788) ^
                  UINT64_C(0x8877665544332211))
             ? 0 : 1;
}
)",
           false);
}

TEST(SourceABI, EmptyBoundCallDoesNotAcquireUnrelatedRegisterArguments) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    for (bool Malformed : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Malformed);
      MedFunc Function;
      Function.Name = "zero_argument_call";
      MedBlock Block;
      Block.Id = 0;
      MedOp Write;
      Write.Opcode = NdOp::COPY;
      Write.Output.Kind = MedVar::Reg;
      Write.Output.Id = 42;
      Write.Output.RegOff = TRI.IntParamRegs.front();
      Write.Output.Size = 8;
      Write.Output.TheArch = Architecture;
      Write.addInput(MedVar::makeConst(73, 8));
      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->Signature.ReturnType = NdType::makeVoid();
      std::string Error;
      ASSERT_TRUE(
          assignDarwinScalarSourceABI(Hint->Signature, Architecture, Error))
          << Error;
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      if (Malformed)
        Call.addInput(Write.Output);
      Call.SourceCallHint = Hint;
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Block.Ops = {Write, Call, Return};
      Function.Blocks = {Block};
      const auto High = MedToHighConverter().convert(Function, Architecture);
      unsigned Calls = 0;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        forEachExpr(Statement, [&](const ExprPtr &Expression) {
          if (Expression && Expression->Kind == ExprKind::Call &&
              Expression->CallAddr == 0x2000) {
            ++Calls;
            EXPECT_TRUE(Expression->Operands.empty());
          }
        });
      });
      EXPECT_EQ(Calls, 1U);
    }
  }
}

TEST(SourceABI, SwiftArm64HomogeneousFloatRecordUsesFourFPLanes) {
  SourceFunctionTypeHint Hint;
  Hint.Origin = SourceFunctionTypeHint::OriginKind::SwiftMangled;
  Hint.ReturnType = NdType::makePtr(NdType::makeVoid());
  auto Double = NdType::makeFloat(8);
  Hint.Parameters = {
      {"rect", NdType::makeStruct({Double, Double, Double, Double})},
      {"self", NdType::makePtr(NdType::makeVoid())}};
  Hint.Parameters[1].TheRole = SourceParameterTypeHint::Role::SwiftContext;
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Arch::AArch64, Error)) << Error;
  ASSERT_EQ(Hint.Parameters[0].Components.size(), 4U);
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  for (unsigned I = 0; I < 4; ++I) {
    EXPECT_EQ(Hint.Parameters[0].Components[I].Kind,
              SourceABICarrierKind::FloatingRegister);
    EXPECT_EQ(Hint.Parameters[0].Components[I].RegisterOffset,
              TRI.FPParamRegs[I]);
  }
  EXPECT_EQ(Hint.Parameters[1].Location.RegisterOffset, a64reg::X20);
  EXPECT_EQ(sourceABIParameters(Hint).size(), 5U);
  EXPECT_TRUE(validateSourceABI(Hint, Error)) << Error;
  Hint.Parameters[0].Components[2].RegisterOffset = TRI.FPParamRegs[4];
  EXPECT_FALSE(validateSourceABI(Hint, Error));
  Hint.Parameters[0].Components[2].RegisterOffset = TRI.FPParamRegs[2];
  Hint.Parameters[0].Type =
      NdType::makeStruct({Double, NdType::makeInt(8), Double, Double});
  EXPECT_FALSE(validateSourceABI(Hint, Error));
}

TEST(SourceABI, SwiftPointTransformKeepsTwoFloatingInputsAndResults) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.Origin = SourceFunctionTypeHint::OriginKind::SwiftMangled;
    const auto Double = NdType::makeFloat(8);
    const auto Point = NdType::makeStruct({Double, Double});
    Hint.ReturnType = Point;
    Hint.Parameters = {{"point", Point},
                       {"self", NdType::makePtr(NdType::makeVoid())}};
    Hint.Parameters[1].TheRole = SourceParameterTypeHint::Role::SwiftContext;
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error)) << Error;
    const auto &TRI = getTargetRegInfo(Architecture);
    ASSERT_EQ(Hint.ReturnComponents.size(), 2U);
    ASSERT_EQ(Hint.Parameters[0].Components.size(), 2U);
    for (size_t I = 0; I != 2; ++I) {
      for (const auto &Location :
           {Hint.ReturnComponents[I], Hint.Parameters[0].Components[I]}) {
        EXPECT_EQ(Location.Kind, SourceABICarrierKind::FloatingRegister);
        EXPECT_EQ(Location.RegisterOffset, TRI.FPParamRegs[I]);
        EXPECT_EQ(Location.ValueBytes, 8U);
      }
    }
    EXPECT_EQ(Hint.Parameters[1].Location.RegisterOffset,
              Architecture == Arch::AArch64 ? a64reg::X20 : x86reg::R13);
    ASSERT_EQ(sourceABIParameters(Hint).size(), 3U);
    EXPECT_TRUE(validateSourceABI(Hint, Error)) << Error;
    for (unsigned Mutation = 0; Mutation != 18; ++Mutation) {
      auto Wrong = Hint;
      switch (Mutation) {
      case 0:
        Wrong.ReturnComponents[1].RegisterOffset = TRI.FPParamRegs[2];
        break;
      case 1:
        Wrong.Parameters[0].Components[1].RegisterOffset = TRI.FPParamRegs[0];
        break;
      case 2:
        Wrong.Parameters[0].Components[0].Kind =
            SourceABICarrierKind::IntegerRegister;
        break;
      case 3:
        Wrong.ReturnComponents[0].ValueBytes = 4;
        break;
      case 4:
        Wrong.Parameters[1].Location.RegisterOffset = TRI.IntParamRegs[0];
        break;
      case 5:
        Wrong.ReturnType = NdType::makeStruct({Double, NdType::makeInt(8)});
        break;
      case 6:
        Wrong.Parameters[0].Type =
            NdType::makeStruct({NdType::makeFloat(4), NdType::makeFloat(4)});
        break;
      case 7:
        Wrong.ReturnType = NdType::makeStruct({Double, Double, Double});
        break;
      case 8:
        Wrong.Parameters[0].IndirectByValue = true;
        break;
      case 9:
        Wrong.Parameters[1].TheRole = SourceParameterTypeHint::Role::Ordinary;
        break;
      case 10:
        Wrong.Parameters.push_back({"hidden", NdType::makeInt(8)});
        break;
      case 11:
        Wrong.ReturnLocation = {SourceABICarrierKind::IndirectResultPointer,
                                TRI.indirectResultReg(), 0, 8};
        break;
      case 12:
        Wrong.ReturnType =
            NdType::makeStruct({NdType::makeStruct({Double}), Double});
        break;
      case 13:
        Wrong.Parameters[0].Type =
            NdType::makeStruct({Double, NdType::makeStruct({Double})});
        break;
      case 14:
        Wrong.ReturnType = NdType::makeStruct({Double, Double});
        Wrong.ReturnType->Alignment = 16;
        break;
      case 15:
        Wrong.Parameters[0].Type = NdType::makeStruct({Double, Double});
        Wrong.Parameters[0].Type->Alignment = 4;
        break;
      case 16:
        Wrong.ReturnType = NdType::makeStruct({Double, Double});
        Wrong.ReturnType->FieldOffsets[1] = 4;
        break;
      case 17:
        Wrong.Parameters[0].Type = NdType::makeStruct({Double, Double});
        Wrong.Parameters[0].Type->FieldOffsets[1] = 0;
        break;
      }
      EXPECT_FALSE(validateSourceABI(Wrong, Error)) << Mutation;
    }
    auto Wrong = Hint;
    Wrong.Parameters[0].Type = NdType::makeStruct({Double, Double, Double});
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Wrong, Architecture, Error));
  }
}

TEST(SourceABI, SwiftPointForwardingPreservesBothIEEECarriers) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.Origin = SourceFunctionTypeHint::OriginKind::SwiftMangled;
    const auto Double = NdType::makeFloat(8);
    const auto Point = NdType::makeStruct({Double, Double});
    Hint.ReturnType = Point;
    Hint.Parameters = {{"point", Point},
                       {"self", NdType::makePtr(NdType::makeVoid())}};
    Hint.Parameters[1].TheRole = SourceParameterTypeHint::Role::SwiftContext;
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error)) << Error;
    const auto &TRI = getTargetRegInfo(Architecture);
    const std::map<va_t, SourceFunctionTypeHint> Hints{{0x1000, Hint},
                                                       {0x2000, Hint}};
    const std::map<va_t, std::string> Names{{0x1000, "point_forward"},
                                            {0x2000, "point_identity"}};
    std::vector<HighFunc> Functions;
    for (const auto Entry : {va_t(0x2000), va_t(0x1000)}) {
      LowFunc Low;
      Low.Entry = Entry;
      Low.Name = Names.at(Entry);
      LowBlock Block;
      Block.Id = 0;
      Block.StartAddr = Entry;
      Block.EndAddr = Entry + 8;
      if (Entry == 0x1000) {
        LowOp Call;
        Call.Opcode = NdOp::CALL;
        Call.Addr = Entry;
        Call.addInput(NdVar::cst(0x2000, 8));
        Block.Ops.push_back(Call);
      }
      LowOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Entry + 4;
      Return.addInput(NdVar::reg(TRI.IntReturnReg, 8));
      Block.Ops.push_back(Return);
      Low.Blocks = {Block};
      LowToMedConverter Converter;
      Converter.setSourceCalleeTypeHints(&Hints);
      Converter.setSourceCallHintsEnabled(true);
      auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
      Med.SourceTypeHint = Hint;
      recoverCallAbi(Med, Architecture, Names);
      inferMedTypes(Med, Architecture);
      MedToHighConverter HighConverter;
      HighConverter.setFuncNames(&Names);
      Functions.push_back(HighConverter.convert(Med, Architecture));
      ASSERT_TRUE(Functions.back().SourceTypeHint);
      EXPECT_TRUE(equalSourceTypes(Functions.back().ReturnType, Point));
    }
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    OS.flush();
    Source += "\ntypedef " + typeToC(Point) + " PointResult;\n";
    executeC(Source + R"(
int main(void) {
  const uint64_t bits[] = {UINT64_C(0), UINT64_C(0x8000000000000000),
      UINT64_C(0x3ff0000000000000), UINT64_C(0xbff0000000000000),
      UINT64_C(1), UINT64_C(0x7ff0000000000000),
      UINT64_C(0x7ff8000000000123), UINT64_C(0xfff8000000000456)};
  for (unsigned i = 0; i != 8; ++i) for (unsigned j = 0; j != 8; ++j) {
    PointResult input;
    __builtin_memcpy(&input.field_0, &bits[i], 8);
    __builtin_memcpy(&input.field_1, &bits[j], 8);
    PointResult output = point_forward(input, (void*)(uintptr_t)0x112233);
    uint64_t left, right;
    __builtin_memcpy(&left, &output.field_0, 8);
    __builtin_memcpy(&right, &output.field_1, 8);
    if (left != bits[i] || right != bits[j]) return 1;
  }
  return 0;
}
)",
             false);
  }
}

TEST(SourceABI, BoundRecordCallAbiRetainsEveryRenamedComponent) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (bool Floating : {false, true}) {
      const auto Member = Floating ? NdType::makeFloat(8) : NdType::makeInt(8);
      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->TargetAddress = 0x2000;
      Hint->TargetName = "bound_record";
      Hint->Signature.ReturnType = NdType::makeVoid();
      Hint->Signature.Parameters = {
          {"pair", NdType::makeStruct({Member, Member})}};
      std::string Error;
      if (Floating && Architecture == Arch::X64) {
        // Darwin x64 floating records are outside the supported fixed layout.
        EXPECT_FALSE(
            assignDarwinFixedSourceABI(Hint->Signature, Architecture, Error));
        continue;
      }
      ASSERT_TRUE(
          assignDarwinFixedSourceABI(Hint->Signature, Architecture, Error))
          << Error;
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.SourceCallHint = Hint;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      for (unsigned I = 0; I < 2; ++I) {
        MedVar V;
        V.Kind = MedVar::Temp;
        V.Id = 73 + I;
        V.SSAVer = 9;
        V.Size = 8;
        V.TheArch = Architecture;
        Call.addInput(V);
      }
      MedFunc Function;
      Function.Blocks.resize(1);
      Function.Blocks[0].Id = 0;
      Function.Blocks[0].Ops = {Call};
      recoverCallAbi(Function, Architecture, {});
      ASSERT_EQ(Function.CallInfos.size(), 1U);
      const auto &Info = Function.CallInfos[0];
      EXPECT_EQ(Info.SourceCallHint, Hint);
      ASSERT_EQ(Info.Args.size(), 2U);
      for (unsigned I = 0; I < 2; ++I) {
        EXPECT_EQ(Info.Args[I].Id, 73 + I);
        EXPECT_EQ(Info.Args[I].SSAVer, 9);
      }
    }
}

TEST(SourceABI, AddressUsesDoNotRewriteDeclaredIntegerParameters) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeInt(8);
    Hint.Parameters = {{"address_bits", NdType::makeInt(8)}};
    std::string Error;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
    MedFunc Function;
    Function.Name = "read_address_bits";
    Function.SourceTypeHint = Hint;
    Function.ReturnType = Hint.ReturnType;
    MedVar Address;
    Address.Kind = MedVar::Param;
    Address.Id = 0;
    Address.Size = 8;
    Address.TheArch = Architecture;
    Address.RegOff = Hint.Parameters[0].Location.RegisterOffset;
    Function.Params = {Address};
    Function.TypedParams = {{"address_bits", Hint.Parameters[0].Type}};
    MedOp Load;
    Load.Opcode = NdOp::LOAD;
    Load.Output.Kind = MedVar::Temp;
    Load.Output.Id = 5;
    Load.Output.Size = 8;
    Load.addInput(Address);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(Load.Output);
    MedBlock Block;
    Block.Id = 0;
    Block.Ops = {Load, Return};
    Function.Blocks = {Block};
    const auto High = MedToHighConverter().convert(Function, Architecture);
    ASSERT_EQ(High.Params.size(), 1U);
    EXPECT_TRUE(equalSourceTypes(High.Params[0].Type, Hint.Parameters[0].Type));
  }
}

TEST(SourceABI, TerminalIntrinsicsDoNotDefineSyntheticCallResults) {
  for (const auto [Architecture, IntrinsicId] :
       {std::pair{Arch::AArch64, Intrinsic::Brk},
        std::pair{Arch::X64, Intrinsic::Ud2}}) {
    MedFunc Function;
    Function.Name = "terminal_intrinsic";
    MedBlock Block;
    Block.Id = 0;
    MedOp Trap;
    Trap.Opcode = NdOp::INTRINSIC;
    Trap.Output.Kind = MedVar::Temp;
    Trap.Output.Id = 0;
    Trap.Output.Size = 8;
    Trap.addInput(MedVar::makeConst(static_cast<uint64_t>(IntrinsicId), 4));
    Block.Ops = {Trap};
    Function.Blocks = {Block};
    const auto High = MedToHighConverter().convert(Function, Architecture);
    unsigned Traps = 0;
    walkStmts(High.Body, [&](const HighStmt &Statement) {
      EXPECT_NE(Statement.Kind, StmtKind::Assign);
      if (Statement.Kind == StmtKind::Call && Statement.CallExpr &&
          Statement.CallExpr->IntrinsicId == IntrinsicId) {
        ++Traps;
        EXPECT_EQ(Statement.CallExpr->Type->Kind, NdTypeKind::Void);
      }
    });
    EXPECT_EQ(Traps, 1U);
  }
}

TEST(SourceABI, DarwinIntegerPairResultRequiresBothReturnRegisters) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeInt(16, false);
    std::string Diagnostic;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Diagnostic))
        << Diagnostic;
    EXPECT_TRUE(validateSourceABI(Hint, Diagnostic)) << Diagnostic;
    const auto &TRI = getTargetRegInfo(Architecture);
    ASSERT_EQ(Hint.ReturnComponents.size(), 2U);
    EXPECT_EQ(Hint.ReturnLocation.Kind, SourceABICarrierKind::None);
    for (unsigned I = 0; I != 2; ++I) {
      EXPECT_EQ(Hint.ReturnComponents[I].RegisterOffset, TRI.IntReturnRegs[I]);
      EXPECT_EQ(Hint.ReturnComponents[I].ValueBytes, 8U);
    }
    for (unsigned Mutation = 0; Mutation != 10; ++Mutation) {
      auto Bad = Hint;
      switch (Mutation) {
      case 0:
        Bad.ReturnComponents.pop_back();
        break;
      case 1:
        Bad.ReturnComponents[1] = Bad.ReturnComponents[0];
        break;
      case 2:
        std::swap(Bad.ReturnComponents[0], Bad.ReturnComponents[1]);
        break;
      case 3:
        Bad.ReturnComponents[1].ValueBytes = 4;
        break;
      case 4:
        Bad.ReturnComponents[1].ExtendTo32Bits = true;
        break;
      case 5:
        Bad.ReturnComponents[1].EntryStackOffset = 8;
        break;
      case 6:
        Bad.ReturnComponents[1].Kind = SourceABICarrierKind::FloatingRegister;
        break;
      case 7:
        Bad.ReturnLocation = Bad.ReturnComponents[0];
        break;
      case 8:
        Bad.ReturnType = NdType::makeVoid();
        break;
      case 9:
        Bad.ReturnType = NdType::makeInt(8);
        break;
      }
      EXPECT_FALSE(validateSourceABI(Bad, Diagnostic)) << Mutation;
    }
    Hint.ReturnType = NdType::makeInt(8);
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Diagnostic));
    EXPECT_TRUE(Hint.ReturnComponents.empty());
    Hint.Parameters = {{"wide", NdType::makeInt(16)}};
    EXPECT_EQ(assignDarwinScalarSourceABI(Hint, Architecture, Diagnostic),
              Architecture == Arch::AArch64);
  }
}

TEST(SourceABI, SwiftWordCallsKeepConventionAndRejectUnmodelledResults) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Pointer = NdType::makePtr(NdType::makeVoid());
    for (const auto &Result :
         {Pointer, NdType::makeInt(16, false),
          NdType::makeStruct({Pointer, NdType::makeInt(8)})}) {
      for (size_t Count = 0; Count <= TRI.IntParamRegs.size() + 2; ++Count) {
        SourceFunctionTypeHint Hint;
        Hint.ReturnType = Result;
        Hint.Parameters.assign(Count, {"word", NdType::makeInt(8, false)});
        std::string Error;
        ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error))
            << Error;
        EXPECT_EQ(Hint.Convention,
                  SourceFunctionTypeHint::ConventionKind::Swift);
        EXPECT_TRUE(validateSourceABI(Hint, Error));
        for (size_t I = 0; I < Count; ++I) {
          const auto &Location = Hint.Parameters[I].Location;
          EXPECT_EQ(Location.Kind, I < TRI.IntParamRegs.size()
                                       ? SourceABICarrierKind::IntegerRegister
                                       : SourceABICarrierKind::Stack);
          if (I < TRI.IntParamRegs.size())
            EXPECT_EQ(Location.RegisterOffset, TRI.IntParamRegs[I]);
        }
        if (Result->Size == 16) {
          ASSERT_EQ(Hint.ReturnComponents.size(), 2U);
          for (size_t I = 0; I < 2; ++I)
            EXPECT_EQ(Hint.ReturnComponents[I].RegisterOffset,
                      TRI.IntReturnRegs[I]);
        }
        auto Invalid = Hint;
        Invalid.Convention =
            static_cast<SourceFunctionTypeHint::ConventionKind>(255);
        EXPECT_FALSE(validateSourceABI(Invalid, Error));
        if (Count) {
          Invalid = Hint;
          Invalid.Parameters[0].Location = {SourceABICarrierKind::Stack, 0, 8,
                                            8};
          EXPECT_FALSE(validateSourceABI(Invalid, Error));
          Invalid = Hint;
          Invalid.Parameters[0].Location.RegisterOffset =
              TRI.IntParamRegs.back();
          EXPECT_FALSE(validateSourceABI(Invalid, Error));
        }
        ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Architecture, Error));
        EXPECT_EQ(Hint.Convention, SourceFunctionTypeHint::ConventionKind::C);
      }
    }
    for (const auto &Unsupported :
         {NdType::makeInt(2),
          NdType::makeStruct({Pointer, Pointer, Pointer})}) {
      SourceFunctionTypeHint Hint;
      Hint.ReturnType = Unsupported;
      std::string Error;
      EXPECT_FALSE(assignDarwinSwiftSourceABI(Hint, Architecture, Error));
    }
    for (const auto &Unsupported :
         {NdType::makeStruct({Pointer, Pointer, Pointer})}) {
      SourceFunctionTypeHint Hint;
      std::string Error;
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters = {{"unsupported", Unsupported}};
      EXPECT_FALSE(assignDarwinSwiftSourceABI(Hint, Architecture, Error));
    }
    if (Architecture == Arch::X64) {
      SourceFunctionTypeHint Hint;
      Hint.ReturnType = NdType::makeFloat(8);
      std::string Error;
      EXPECT_FALSE(assignDarwinSwiftSourceABI(Hint, Architecture, Error));
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters = {{"float", NdType::makeFloat(8)}};
      EXPECT_FALSE(assignDarwinSwiftSourceABI(Hint, Architecture, Error));
    }
  }
}

TEST(SourceABI, SwiftArm64FourWordResultRequiresExactReturnBank) {
  const auto Word = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeStruct({Word, Pointer, Word, Pointer});
  Hint.Parameters = {{"arg", Word}};
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Arch::AArch64, Error)) << Error;
  ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
  EXPECT_EQ(Hint.ReturnType->Size, 32U);
  ASSERT_EQ(Hint.ReturnComponents.size(), 4U);
  const auto &Registers = getTargetRegInfo(Arch::AArch64).IntParamRegs;
  for (size_t I = 0; I < 4; ++I) {
    EXPECT_EQ(Hint.ReturnComponents[I].Kind,
              SourceABICarrierKind::IntegerRegister);
    EXPECT_EQ(Hint.ReturnComponents[I].RegisterOffset, Registers[I]);
    EXPECT_EQ(Hint.ReturnComponents[I].ValueBytes, 8U);
  }
  for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
    auto Invalid = Hint;
    if (Mutation == 0)
      Invalid.ReturnComponents[2].RegisterOffset = Registers[4];
    if (Mutation == 1)
      Invalid.ReturnComponents[3].ValueBytes = 4;
    if (Mutation == 2)
      Invalid.ReturnComponents.pop_back();
    if (Mutation == 3)
      Invalid.Convention = SourceFunctionTypeHint::ConventionKind::C;
    if (Mutation == 4)
      Invalid.ReturnComponents[1].ExtendTo32Bits = true;
    EXPECT_FALSE(validateSourceABI(Invalid, Error)) << Mutation;
  }
  auto Unsupported = Hint;
  EXPECT_FALSE(assignDarwinSwiftSourceABI(Unsupported, Arch::X64, Error));
  ASSERT_TRUE(assignDarwinFixedSourceABI(Unsupported, Arch::AArch64, Error));
  EXPECT_EQ(Unsupported.ReturnLocation.Kind,
            SourceABICarrierKind::IndirectResultPointer);
  EXPECT_EQ(Unsupported.ReturnLocation.RegisterOffset,
            getTargetRegInfo(Arch::AArch64).indirectResultReg());
  EXPECT_TRUE(Unsupported.ReturnComponents.empty());
}

TEST(SourceABI, SwiftArm64ScalarFloatUsesIndependentRegisterBank) {
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeFloat(8);
  Hint.Parameters = {{"first", NdType::makeFloat(8)},
                     {"object", Pointer},
                     {"second", NdType::makeFloat(4)},
                     {"count", NdType::makeInt(8, false)}};
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Arch::AArch64, Error)) << Error;
  ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
  const auto &Registers = getTargetRegInfo(Arch::AArch64);
  EXPECT_EQ(Hint.Parameters[0].Location.RegisterOffset,
            Registers.FPParamRegs[0]);
  EXPECT_EQ(Hint.Parameters[0].Location.ValueBytes, 8U);
  EXPECT_EQ(Hint.Parameters[1].Location.RegisterOffset,
            Registers.IntParamRegs[0]);
  EXPECT_EQ(Hint.Parameters[2].Location.RegisterOffset,
            Registers.FPParamRegs[1]);
  EXPECT_EQ(Hint.Parameters[2].Location.ValueBytes, 4U);
  EXPECT_EQ(Hint.Parameters[3].Location.RegisterOffset,
            Registers.IntParamRegs[1]);
  EXPECT_EQ(Hint.ReturnLocation.Kind, SourceABICarrierKind::FloatingRegister);
  EXPECT_EQ(Hint.ReturnLocation.RegisterOffset, Registers.FPReturnReg);
  for (unsigned Mutation = 0; Mutation < 3; ++Mutation) {
    auto Invalid = Hint;
    if (Mutation == 0)
      Invalid.Parameters[2].Location.RegisterOffset = Registers.FPParamRegs[2];
    if (Mutation == 1)
      Invalid.Parameters[2].Location.ValueBytes = 8;
    if (Mutation == 2)
      Invalid.ReturnLocation.RegisterOffset = Registers.FPParamRegs[1];
    EXPECT_FALSE(validateSourceABI(Invalid, Error)) << Mutation;
  }
  auto Unsupported = Hint;
  EXPECT_FALSE(assignDarwinSwiftSourceABI(Unsupported, Arch::X64, Error));
  Unsupported = Hint;
  Unsupported.Parameters.insert(Unsupported.Parameters.end(),
                                Registers.FPParamRegs.size(),
                                {"extra", NdType::makeFloat(8)});
  EXPECT_FALSE(assignDarwinSwiftSourceABI(Unsupported, Arch::AArch64, Error));
}

TEST(SourceABI, SwiftPointActionRequiresTwoDoublesAndContext) {
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeVoid();
  Hint.Parameters = {{"x", NdType::makeFloat(8)},
                     {"y", NdType::makeFloat(8)},
                     {"context", NdType::makePtr(NdType::makeVoid())}};
  Hint.Parameters[2].TheRole = SourceParameterTypeHint::Role::SwiftContext;
  std::string Error;
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(Architecture));
    auto Assigned = Hint;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Assigned, Architecture, Error))
        << Error;
    ASSERT_TRUE(validateSourceABI(Assigned, Error)) << Error;
    const auto &Registers = getTargetRegInfo(Architecture);
    for (size_t I = 0; I != 2; ++I) {
      EXPECT_EQ(Assigned.Parameters[I].Location.Kind,
                SourceABICarrierKind::FloatingRegister);
      EXPECT_EQ(Assigned.Parameters[I].Location.RegisterOffset,
                Registers.FPParamRegs[I]);
      EXPECT_EQ(Assigned.Parameters[I].Location.ValueBytes, 8U);
    }
    EXPECT_EQ(Assigned.Parameters[2].Location.RegisterOffset,
              Architecture == Arch::AArch64 ? a64reg::X20 : x86reg::R13);
    for (unsigned Mutation = 0; Mutation != 4; ++Mutation) {
      auto Invalid = Assigned;
      if (Mutation == 0)
        Invalid.Parameters[1].Location.RegisterOffset =
            Registers.FPParamRegs[0];
      if (Mutation == 1)
        Invalid.Parameters[0].Location.ValueBytes = 4;
      if (Mutation == 2)
        Invalid.Parameters[2].Location.RegisterOffset =
            Registers.IntParamRegs[0];
      if (Mutation == 3)
        Invalid.Convention = SourceFunctionTypeHint::ConventionKind::C;
      EXPECT_FALSE(validateSourceABI(Invalid, Error)) << Mutation;
    }
  }
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    auto Unsupported = Hint;
    if (Mutation == 0)
      Unsupported.Parameters[0].Type = NdType::makeFloat(4);
    if (Mutation == 1)
      Unsupported.Parameters[1].Type = NdType::makeInt(8);
    if (Mutation == 2)
      Unsupported.Parameters.pop_back();
    if (Mutation == 3)
      Unsupported.Parameters[2].TheRole =
          SourceParameterTypeHint::Role::Ordinary;
    if (Mutation == 4)
      Unsupported.Parameters.push_back({"extra", NdType::makeFloat(8)});
    if (Mutation == 5)
      Unsupported.ReturnType = NdType::makeInt(8);
    if (Mutation == 6)
      Unsupported.Parameters[2].Type = NdType::makePtr(NdType::makeInt(8));
    if (Mutation == 7)
      std::swap(Unsupported.Parameters[0], Unsupported.Parameters[2]);
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Unsupported, Arch::X64, Error))
        << Mutation;
  }
}

TEST(SourceABI, SwiftArm64FloatCallEmitsExecutableSource) {
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeFloat(8);
  Hint.Parameters = {{"left", NdType::makeFloat(8)},
                     {"right", NdType::makeFloat(8)}};
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Arch::AArch64, Error)) << Error;
  const auto &Registers = getTargetRegInfo(Arch::AArch64);
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "swift_fp_sum";
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = Low.Entry + 4;
  auto Add = [&](NdOp Opcode, NdVar Output,
                 std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Addr = Low.Entry;
    Op.Output = Output;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    Block.Ops.push_back(Op);
  };
  Add(NdOp::SUBBYTES, NdVar::tmp(0, 8),
      {NdVar::reg(Registers.FPParamRegs[0], 16), NdVar::cst(0, 4)});
  Add(NdOp::SUBBYTES, NdVar::tmp(1, 8),
      {NdVar::reg(Registers.FPParamRegs[1], 16), NdVar::cst(0, 4)});
  Add(NdOp::FLOAT_ADD, NdVar::tmp(2, 8), {NdVar::tmp(0, 8), NdVar::tmp(1, 8)});
  Add(NdOp::SUBBYTES, NdVar::tmp(3, 8),
      {NdVar::reg(Registers.FPReturnReg, 16), NdVar::cst(8, 4)});
  Add(NdOp::CONCAT, NdVar::reg(Registers.FPReturnReg, 16),
      {NdVar::tmp(3, 8), NdVar::tmp(2, 8)});
  Add(NdOp::RETURN, {}, {NdVar::reg(Registers.IntReturnReg, 8)});
  Low.Blocks.push_back(Block);
  std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, Hint}};
  LowToMedConverter Converter;
  Converter.setSourceCalleeTypeHints(&Hints);
  auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::MachO);
  Med.SourceTypeHint = Hint;
  inferMedTypes(Med, Arch::AArch64);
  ASSERT_TRUE(Med.SourceTypeHint);
  auto High = MedToHighConverter().convert(Med, Arch::AArch64);
  ASSERT_TRUE(High.SourceTypeHint);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
  OS.flush();
  EXPECT_NE(Source.find("swiftcall"), std::string::npos) << Source;
  executeC(Source + R"(
int main(void) {
  for (int i = -16; i <= 16; ++i) {
    double left = (double)i * 0.5;
    double right = (double)(i + 3) * 0.25;
    if (swift_fp_sum(left, right) != left + right) return 1;
  }
  return 0;
}
)",
           false);
}

TEST(SourceABI, SwiftScalarArgumentsKeepNarrowAndStackCarriers) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Word = NdType::makeInt(8, false);
    const auto Byte = NdType::makeInt(1, false);
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"a0", Word},
                       {"a1", Word},
                       {"a2", Byte},
                       {"a3", Word},
                       {"a4", NdType::makePtr(NdType::makeVoid())},
                       {"a5", Word},
                       {"a6", Word},
                       {"a7", Byte},
                       {"a8", Word},
                       {"a9", NdType::makeInt(4, false)}};
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error)) << Error;
    ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
    int64_t StackOffset = Architecture == Arch::X64 ? 8 : 0;
    for (size_t I = 0; I < Hint.Parameters.size(); ++I) {
      const auto &Parameter = Hint.Parameters[I];
      const auto &Location = Parameter.Location;
      EXPECT_EQ(Location.ValueBytes, Parameter.Type->Size) << I;
      if (I < TRI.IntParamRegs.size()) {
        EXPECT_EQ(Location.Kind, SourceABICarrierKind::IntegerRegister) << I;
        EXPECT_EQ(Location.RegisterOffset, TRI.IntParamRegs[I]) << I;
        EXPECT_EQ(Location.ExtendTo32Bits,
                  Parameter.Type->Kind == NdTypeKind::Int &&
                      Parameter.Type->Size < 4)
            << I;
      } else {
        const int64_t Alignment =
            Architecture == Arch::AArch64 ? Parameter.Type->Size : 8;
        StackOffset = (StackOffset + Alignment - 1) & -Alignment;
        EXPECT_EQ(Location.Kind, SourceABICarrierKind::Stack) << I;
        EXPECT_EQ(Location.EntryStackOffset, StackOffset) << I;
        EXPECT_FALSE(Location.ExtendTo32Bits) << I;
        StackOffset += Architecture == Arch::AArch64 ? Parameter.Type->Size : 8;
      }
    }
    for (unsigned Mutation = 0; Mutation != 5; ++Mutation) {
      auto Invalid = Hint;
      if (Mutation == 0)
        ++Invalid.Parameters[2].Location.ValueBytes;
      else if (Mutation == 1)
        Invalid.Parameters[2].Location.ExtendTo32Bits = false;
      else if (Mutation == 2)
        ++Invalid.Parameters.back().Location.EntryStackOffset;
      else if (Mutation == 3)
        Invalid.Parameters.back().Location.Kind =
            SourceABICarrierKind::IntegerRegister;
      else
        Invalid.Parameters[0].Type = NdType::makeFloat(8);
      EXPECT_FALSE(validateSourceABI(Invalid, Error)) << Mutation;
    }
  }
}

TEST(SourceABI, SwiftSpecialParametersUseDedicatedRegistersWithoutBankSlots) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto Pointer = NdType::makePtr(NdType::makeVoid());
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"result", Pointer}, {"object", Pointer}, {"self", Pointer}};
    Hint.Parameters[0].TheRole =
        SourceParameterTypeHint::Role::SwiftIndirectResult;
    Hint.Parameters[2].TheRole = SourceParameterTypeHint::Role::SwiftContext;
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error)) << Error;
    ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
    const auto &TRI = getTargetRegInfo(Architecture);
    EXPECT_EQ(Hint.Parameters[0].Location.RegisterOffset,
              Architecture == Arch::AArch64 ? TRI.indirectResultReg()
                                            : TRI.IntReturnReg);
    EXPECT_EQ(Hint.Parameters[1].Location.RegisterOffset,
              TRI.IntParamRegs.front());
    EXPECT_EQ(Hint.Parameters[2].Location.RegisterOffset,
              Architecture == Arch::AArch64 ? a64reg::X20 : x86reg::R13);
    for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
      auto Bad = Hint;
      if (Mutation == 0)
        Bad.Convention = SourceFunctionTypeHint::ConventionKind::C;
      else if (Mutation == 1)
        Bad.Parameters[0].Type = NdType::makeInt(8, false);
      else if (Mutation == 2)
        std::swap(Bad.Parameters[0], Bad.Parameters[1]);
      else if (Mutation == 3)
        Bad.ReturnType = Pointer;
      else if (Mutation == 4)
        Bad.Parameters[1].TheRole =
            SourceParameterTypeHint::Role::SwiftIndirectResult;
      else if (Mutation == 5)
        Bad.Parameters[1].TheRole = SourceParameterTypeHint::Role::SwiftContext;
      else if (Mutation == 6)
        Bad.Parameters[0].Location.RegisterOffset = TRI.IntParamRegs.front();
      else if (Mutation == 7)
        Bad.Parameters[2].Location.RegisterOffset = TRI.IntParamRegs.front();
      else
        Bad.Parameters[2].TheRole =
            static_cast<SourceParameterTypeHint::Role>(255);
      EXPECT_FALSE(validateSourceABI(Bad, Error)) << Mutation;
    }
    EXPECT_FALSE(assignDarwinFixedSourceABI(Hint, Architecture, Error));
  }
}

TEST(SourceABI, SwiftErrorSlotIsAnInOutValueCarrierNotAnOrdinaryPointer) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    const auto P = NdType::makePtr(NdType::makeVoid());
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"ordinary", P}, {"context", P}, {"error_slot", NdType::makePtr(P)}};
    Hint.Parameters[1].TheRole = SourceParameterTypeHint::Role::SwiftContext;
    Hint.Parameters[2].TheRole =
        SourceParameterTypeHint::Role::SwiftErrorResult;
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Architecture, Error)) << Error;
    EXPECT_TRUE(hasSwiftErrorResult(Hint));
    const auto Physical = sourceABIParameters(Hint);
    ASSERT_EQ(Physical.size(), 3U);
    const auto Output = sourceABIErrorResult(Hint);
    ASSERT_TRUE(Output);
    EXPECT_EQ(Output->ParameterIndex, 2U);
    EXPECT_EQ(Output->Location.RegisterOffset,
              Physical[2].Location.RegisterOffset);
    EXPECT_TRUE(equalSourceTypes(Output->Type, P));
    EXPECT_TRUE(equalSourceTypes(Physical[2].Type, P));
    EXPECT_FALSE(equalSourceTypes(Physical[2].Type, Hint.Parameters[2].Type));
    EXPECT_EQ(Physical[2].Location.RegisterOffset,
              Architecture == Arch::AArch64 ? a64reg::X21 : x86reg::R12);
    EXPECT_EQ(Physical[0].Location.RegisterOffset,
              getTargetRegInfo(Architecture).IntParamRegs[0]);
    for (unsigned Mutation = 0; Mutation != 11; ++Mutation) {
      auto Bad = Hint;
      if (Mutation == 0)
        Bad.Parameters[2].Type = P;
      if (Mutation == 1)
        Bad.Parameters[2].Type = NdType::makePtr(NdType::makeInt(8));
      if (Mutation == 2)
        Bad.Parameters[2].Location.ValueBytes = 4;
      if (Mutation == 3)
        Bad.Parameters[2].Location.RegisterOffset =
            Physical[0].Location.RegisterOffset;
      if (Mutation == 4)
        Bad.Parameters[2].Location.Kind = SourceABICarrierKind::Stack;
      if (Mutation == 5)
        Bad.Parameters[2].Location.ExtendTo32Bits = true;
      if (Mutation == 6)
        Bad.Parameters[1].TheRole = SourceParameterTypeHint::Role::Ordinary;
      if (Mutation == 7)
        Bad.Parameters.push_back({"after", P});
      if (Mutation == 8)
        Bad.Parameters[0] = Bad.Parameters[2];
      if (Mutation == 9)
        Bad.Convention = SourceFunctionTypeHint::ConventionKind::C;
      if (Mutation == 10)
        Bad.Parameters[2].Components = {Bad.Parameters[2].Location};
      EXPECT_FALSE(validateSourceABI(Bad, Error)) << Mutation;
      EXPECT_TRUE(sourceABIParameters(Bad).empty()) << Mutation;
      EXPECT_FALSE(sourceABIErrorResult(Bad)) << Mutation;
      EXPECT_FALSE(equalSourceABIs(Hint, Bad)) << Mutation;
    }
    // A description of a general in/out slot cannot be treated as a normal
    // native call: no projection owns its error output.
    LowFunc Low;
    Low.Entry = 0x1000;
    LowBlock B;
    B.Id = 0;
    B.StartAddr = 0x1000;
    B.EndAddr = 0x1004;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1000;
    Call.addInput(NdVar::cst(0x2000, 8));
    B.Ops.push_back(Call);
    Low.Blocks.push_back(B);
    std::map<va_t, SourceFunctionTypeHint> Callees{{0x2000, Hint}};
    LowToMedConverter Converter;
    Converter.setSourceCalleeTypeHints(&Callees);
    const auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops)
        EXPECT_FALSE(Op.SourceCallHint);
  }
}

std::pair<LowFunc, SourceFunctionTypeHint>
swiftErrorEntryFixture(Arch Architecture) {
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  SourceFunctionTypeHint Signature;
  Signature.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  Signature.ReturnType = NdType::makeInt(8, false);
  Signature.Parameters = {{"flag", NdType::makeInt(8, false)},
                          {"context", Pointer},
                          {"error_slot", NdType::makePtr(Pointer)}};
  Signature.Parameters[1].TheRole = SourceParameterTypeHint::Role::SwiftContext;
  Signature.Parameters[2].TheRole =
      SourceParameterTypeHint::Role::SwiftErrorResult;
  std::string Diagnostic;
  if (!assignDarwinSwiftSourceABI(Signature, Architecture, Diagnostic))
    throw std::invalid_argument(Diagnostic);
  const auto Error = sourceABIErrorResult(Signature);
  if (!Error)
    throw std::invalid_argument("missing Swift error carrier");
  auto Operation = [](NdOp Opcode, NdVar Output,
                      std::initializer_list<NdVar> Inputs, va_t Address) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = Address;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    return Op;
  };
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "error_entry";
  Low.Blocks.resize(3);
  auto &Entry = Low.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = Low.Entry;
  Entry.EndAddr = 0x1010;
  Entry.Succs = {1, 2};
  Entry.Ops = {
      Operation(
          NdOp::LOAD, NdVar::tmp(0, 8),
          {NdVar::reg(Signature.Parameters[1].Location.RegisterOffset, 8)},
          0x1000),
      Operation(NdOp::INT_ADD, NdVar::tmp(1, 8),
                {NdVar::tmp(0, 8), NdVar::cst(1, 8)}, 0x1004),
      Operation(NdOp::STORE, {},
                {NdVar::reg(Signature.Parameters[1].Location.RegisterOffset, 8),
                 NdVar::tmp(1, 8)},
                0x1008),
      Operation(NdOp::COND_BR, {},
                {NdVar::cst(0x1100, 8), NdVar::reg(TRI.IntParamRegs[0], 8)},
                0x100c)};
  for (unsigned I = 1; I != 3; ++I) {
    auto &Block = Low.Blocks[I];
    Block.Id = I;
    Block.StartAddr = 0x1000 + I * 0x100;
    Block.EndAddr = Block.StartAddr + 12;
    Block.Preds = {0};
    if (I == 1)
      Block.Ops.push_back(
          Operation(NdOp::COPY, NdVar::reg(Error->Location.RegisterOffset, 8),
                    {NdVar::cst(0x1234, 8)}, Block.StartAddr));
    Block.Ops.push_back(Operation(NdOp::COPY, NdVar::reg(TRI.IntReturnReg, 8),
                                  {NdVar::cst(I == 1 ? 23 : 17, 8)},
                                  Block.StartAddr + 4));
    Block.Ops.push_back(Operation(NdOp::RETURN, {}, {}, Block.StartAddr + 8));
  }
  return {Low, Signature};
}

TEST(SourceABI, SwiftEntryCapturesAndReturnsTheErrorRegisterOnEveryPath) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto [Low, Signature] = swiftErrorEntryFixture(Architecture);
    const auto Pointer = NdType::makePtr(NdType::makeVoid());
    const std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, Signature}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&Hints);
    auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
    Med.SourceTypeHint = Signature;
    inferMedTypes(Med, Architecture);
    ASSERT_TRUE(Med.SourceParametersBound);
    for (unsigned Mutation = 0; Mutation != 3; ++Mutation) {
      auto Bad = Med;
      unsigned Returns = 0;
      for (auto &Block : Bad.Blocks)
        for (auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::RETURN) {
            ++Returns;
            ASSERT_TRUE(Op.HasSourceErrorResult);
            ASSERT_GT(Op.NumInputs, 0U);
            if (Mutation == 0)
              Op.HasSourceErrorResult = false;
            else if (Mutation == 1)
              Op.Inputs[Op.NumInputs - 1].Size = 4;
            else
              Op.NumInputs = 0;
          }
      ASSERT_EQ(Returns, 2U);
      EXPECT_THROW(MedToHighConverter().convert(Bad, Architecture),
                   std::invalid_argument);
    }
    auto High = MedToHighConverter().convert(Med, Architecture);
    ASSERT_TRUE(isSwiftErrorEntryProjected(High, Architecture));
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    Options.Format = BinaryFormat::MachO;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
    EXPECT_NE(Source.find("swift_error_result"), std::string::npos);
    class EntryDebug final : public NullDebugContext {
    public:
      FunctionSym Entry;
      std::optional<FunctionSym> resolveFunction(va_t Address) const override {
        return Address == Entry.Addr ? std::optional(Entry) : std::nullopt;
      }
    } Debug;
    Debug.Entry.Name = High.Name;
    Debug.Entry.Addr = High.Entry;
    Debug.Entry.ReturnType = NdType::makeFloat(8);
    Debug.Entry.CallConv = DebugCallConv::Cdecl;
    Debug.Entry.Params = {{"flag", Pointer},
                          {"context", NdType::makeInt(4)},
                          {"error_slot", Pointer}};
    std::string WithDebug;
    llvm::raw_string_ostream DebugOS(WithDebug);
    ASSERT_TRUE(HighCEmitter().emit({High}, DebugOS, Options, &Debug));
    EXPECT_NE(WithDebug.find("__attribute__((swiftcall))"), std::string::npos);
    EXPECT_NE(WithDebug.find("swift_context"), std::string::npos);
    EXPECT_NE(WithDebug.find("swift_error_result"), std::string::npos);
    for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
      auto Bad = High;
      if (Mutation == 0)
        Bad.SwiftErrorEntry.reset();
      else if (Mutation == 1)
        Bad.SwiftErrorEntry->Input.Id++;
      else if (Mutation == 2)
        Bad.Body.erase(Bad.Body.begin());
      else if (Mutation == 3)
        Bad.SwiftErrorEntry->Signature.Parameters.back()
            .Location.RegisterOffset++;
      else if (Mutation == 4)
        walkStmts(Bad.Body, [](HighStmt &Stmt) {
          if (Stmt.Kind == StmtKind::Store && Stmt.StoreAddr &&
              Stmt.StoreAddr->Kind == ExprKind::Var &&
              Stmt.StoreAddr->Var.Kind == MedVar::Param &&
              Stmt.StoreAddr->Var.Id == 2)
            Stmt.Kind = StmtKind::Nop;
        });
      else
        Bad.Params.back().Type = Pointer;
      EXPECT_FALSE(isSwiftErrorEntryProjected(Bad, Architecture)) << Mutation;
      std::string Rejected;
      llvm::raw_string_ostream RejectedOS(Rejected);
      EXPECT_THROW(HighCEmitter().emit({Bad}, RejectedOS, Options),
                   std::invalid_argument);
    }
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__aarch64__)
    if (Architecture != Arch::AArch64)
      continue;
#else
    if (Architecture != Arch::X64)
      continue;
#endif
    const std::string Oracle = R"(
int main(void) {
  for (uintptr_t value = 0; value != 257; ++value) {
    void *slot = (void *)(value * 16);
    uintptr_t touched = 0;
    if (error_entry(0, &touched, &slot) != 17 ||
        slot != (void *)(value * 16) || touched != 1) return 1;
    slot = (void *)(value * 16);
    if (error_entry(1, &touched, &slot) != 23 || slot != (void *)0x1234) return 2;
  }
  return 0;
}
)";
    executeC(Source + Oracle, false);
    executeC(WithDebug + Oracle, false);
#endif
  }
}

TEST(SourceABI, NativeSwiftCallsKeepBothResultsAndPostCallErrorBranches) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto [CalleeLow, CalleeABI] = swiftErrorEntryFixture(Architecture);
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Error = sourceABIErrorResult(CalleeABI);
    ASSERT_TRUE(Error);
    SourceFunctionTypeHint CallerABI;
    CallerABI.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
    CallerABI.ReturnType = NdType::makeInt(8, false);
    CallerABI.Parameters = {
        {"nd_error", NdType::makeInt(8, false)},
        {"nd_result", NdType::makePtr(NdType::makeVoid())},
        {"incoming_error", NdType::makePtr(NdType::makeVoid())}};
    std::string Diagnostic;
    ASSERT_TRUE(
        assignDarwinFixedSourceABI(CallerABI, Architecture, Diagnostic));
    auto Operation = [](NdOp Opcode, NdVar Output,
                        std::initializer_list<NdVar> Inputs, va_t Address) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Addr = Address;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      return Op;
    };
    LowFunc CallerLow;
    CallerLow.Entry = 0x2000;
    CallerLow.Name = "error_caller";
    CallerLow.Blocks.resize(3);
    auto &Entry = CallerLow.Blocks[0];
    Entry.Id = 0;
    Entry.StartAddr = 0x2000;
    Entry.EndAddr = 0x2010;
    Entry.Succs = {1, 2};
    Entry.Ops = {
        Operation(
            NdOp::COPY,
            NdVar::reg(CalleeABI.Parameters[1].Location.RegisterOffset, 8),
            {NdVar::reg(TRI.IntParamRegs[1], 8)}, 0x2000),
        Operation(NdOp::COPY, NdVar::reg(Error->Location.RegisterOffset, 8),
                  {NdVar::reg(TRI.IntParamRegs[2], 8)}, 0x2004),
        Operation(NdOp::CALL, {}, {NdVar::cst(CalleeLow.Entry, 8)}, 0x2008),
        Operation(NdOp::COND_BR, {},
                  {NdVar::cst(0x2100, 8),
                   NdVar::reg(Error->Location.RegisterOffset, 8)},
                  0x200c)};
    for (unsigned I = 1; I != 3; ++I) {
      auto &Block = CallerLow.Blocks[I];
      Block.Id = I;
      Block.StartAddr = 0x2000 + I * 0x100;
      Block.EndAddr = Block.StartAddr + 8;
      Block.Preds = {0};
      if (I == 1)
        Block.Ops.push_back(
            Operation(NdOp::INT_XOR, NdVar::reg(TRI.IntReturnReg, 8),
                      {NdVar::reg(TRI.IntReturnReg, 8),
                       NdVar::reg(Error->Location.RegisterOffset, 8)},
                      Block.StartAddr));
      Block.Ops.push_back(Operation(NdOp::RETURN, {}, {}, Block.StartAddr + 4));
    }
    std::map<va_t, SourceFunctionTypeHint> ABIs{{CalleeLow.Entry, CalleeABI},
                                                {CallerLow.Entry, CallerABI}};
    std::map<va_t, const LowFunc *> Functions{{CalleeLow.Entry, &CalleeLow}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&ABIs);
    Converter.setSourceCalleeTypeHints(&ABIs);
    Converter.setSourceCalleeFunctions(&Functions);
    auto Callee =
        Converter.convert(CalleeLow, Architecture, BinaryFormat::MachO);
    Callee.SourceTypeHint = CalleeABI;
    inferMedTypes(Callee, Architecture);
    auto Caller =
        Converter.convert(CallerLow, Architecture, BinaryFormat::MachO);
    Caller.SourceTypeHint = CallerABI;
    recoverCallAbi(Caller, Architecture, {{CalleeLow.Entry, CalleeLow.Name}});
    inferMedTypes(Caller, Architecture);
    ASSERT_TRUE(Caller.SourceParametersBound);
    unsigned Calls = 0;
    for (const auto &Block : Caller.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ++Calls;
          ASSERT_TRUE(Op.SourceCallHint);
          EXPECT_EQ(Op.Output.Size, 16);
        }
    EXPECT_EQ(Calls, 1U);
    MedToHighConverter HighConverter;
    auto CallerHigh = HighConverter.convert(Caller, Architecture);
    auto CalleeHigh = HighConverter.convert(Callee, Architecture);
    ASSERT_TRUE(isSwiftErrorEntryProjected(CalleeHigh, Architecture));
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    Options.Format = BinaryFormat::MachO;
    for (const bool Reverse : {false, true}) {
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(HighCEmitter().emit(
          Reverse ? std::vector<HighFunc>{CalleeHigh, CallerHigh}
                  : std::vector<HighFunc>{CallerHigh, CalleeHigh},
          OS, Options));
      EXPECT_EQ(Source.find("bad source call"), std::string::npos) << Source;
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__aarch64__)
      if (Architecture != Arch::AArch64)
        continue;
#else
      if (Architecture != Arch::X64)
        continue;
#endif
      executeC(Source + R"(
int main(void) {
  for (uintptr_t flag = 0; flag != 2; ++flag) {
    for (uintptr_t error = 0; error != 257; ++error) {
      uintptr_t touched = 0;
      uintptr_t expected_error = flag ? 0x1234 : error * 16;
      uintptr_t expected_value = flag ? 23 : 17;
      if (expected_error) expected_value ^= expected_error;
      if (error_caller(flag, &touched, (void *)(error * 16)) != expected_value ||
          touched != 1) return 1;
    }
  }
  return 0;
}
)",
               false);
#endif
    }
  }
}

TEST(SourceABI, NativeSwiftErrorOutputChangesThePreservedRegister) {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
  executeC(R"(
#include <stdint.h>
#define CTX __attribute__((swift_context))
#define ERR __attribute__((swift_error_result))
#define SWIFT __attribute__((swiftcall))
extern void changed(void * CTX, void ** ERR) SWIFT __asm__("_error_changes");
extern void restored(void * CTX, void ** ERR) SWIFT __asm__("_error_restores");
__attribute__((noinline)) void SWIFT compiler_oracle(void * CTX context,
                                                   void ** ERR error) {
  *error = context;
}
#if defined(__aarch64__)
__asm__(".text\n.p2align 2\n"
        "_replace_error:\n mov x21, x20\n ret\n"
        "_error_changes:\n stp x29, x30, [sp, #-16]!\n"
        " mov x29, sp\n bl _replace_error\n"
        " ldp x29, x30, [sp], #16\n ret\n"
        "_error_restores:\n stp x21, x30, [sp, #-16]!\n"
        " bl _replace_error\n ldp x21, x30, [sp], #16\n ret\n");
#else
__asm__(".text\n"
        "_replace_error:\n movq %r13, %r12\n retq\n"
        "_error_changes:\n pushq %rbp\n movq %rsp, %rbp\n"
        " callq _replace_error\n popq %rbp\n retq\n"
        "_error_restores:\n pushq %r12\n callq _replace_error\n"
        " popq %r12\n retq\n");
#endif
int main(void) {
  for (uintptr_t i = 0; i < 4096; ++i) {
    void *context = (void *)(i * UINT64_C(0x9e3779b97f4a7c15));
    void *incoming = (void *)(~i * UINT64_C(0xd1b54a32d192ed03));
    void *actual = incoming, *expected = incoming, *saved = incoming;
    changed(context, &actual);
    compiler_oracle(context, &expected);
    restored(context, &saved);
    if (actual != expected || actual != context || saved != incoming)
      return 1;
  }
  return 0;
}
)",
           false);
#else
  GTEST_SKIP() << "Native Darwin Swift error-register execution required";
#endif
}

TEST(SourceABI, NativeSwiftMixedResultRetainsEveryFieldAndOneCall) {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__aarch64__)
  const auto Architecture = Arch::AArch64;
#else
  const auto Architecture = Arch::X64;
#endif
  const auto Double = NdType::makeFloat(8);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  SourceFunctionTypeHint Signature;
  Signature.ReturnType = NdType::makeStruct({Double, Double, Double, Pointer});
  Signature.Parameters = {{"a", Double},
                          {"b", Double},
                          {"c", Double},
                          {"code", Pointer},
                          {"context", Pointer}};
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Signature, Architecture, Error))
      << Error;
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "mixed_generated";
  Function.ReturnType = Signature.ReturnType;
  Function.SourceTypeHint = Signature;
  std::vector<ExprPtr> Arguments;
  for (size_t I = 0; I != Signature.Parameters.size(); ++I) {
    const auto &P = Signature.Parameters[I];
    Function.Params.push_back({P.Name, P.Type});
    MedVar V;
    V.Kind = MedVar::Param;
    V.Id = I;
    V.Size = P.Type->Size;
    Arguments.push_back(HighExpr::makeVar(V, P.Type));
  }
  auto Binding = std::make_shared<SourceCallTypeHint>();
  Binding->CallKind = SourceCallTypeHint::Kind::Native;
  Binding->TargetAddress = 0x2000;
  Binding->TargetName = "mixed_fixture";
  Binding->Signature = Signature;
  auto Call = HighExpr::makeCall("mixed_fixture", 0x2000, std::move(Arguments));
  Call->Type = Signature.ReturnType;
  Call->SourceCallHint = Binding;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = Call;
  Function.Body = {Return};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Architecture;
  ASSERT_TRUE(HighCEmitter().emit({Function}, OS, Options));
  OS.flush();
  const auto Record = typeToC(Signature.ReturnType);
  Source += "\ntypedef " + Record + " Mixed;\n";
  Source += R"(
#include <string.h>
#define SWIFT __attribute__((swiftcall))
static unsigned calls;
static uint64_t expected[3];
static void *expected_code, *expected_context;
static uint64_t bits(double value) {
  uint64_t result; memcpy(&result, &value, 8); return result;
}
static double number(uint64_t value) {
  double result; memcpy(&result, &value, 8); return result;
}
__attribute__((noinline)) Mixed SWIFT mixed_fixture(double a, double b,
      double c, void *code, void *context) {
  if (bits(a) != expected[0] || bits(b) != expected[1] ||
      bits(c) != expected[2] || code != expected_code ||
      context != expected_context) __builtin_trap();
  ++calls;
  return (Mixed){b, c, a, context};
}
extern Mixed SWIFT original_mixed(double, double, double, void *, void *);
#if defined(__aarch64__)
__asm__(".text\n.p2align 2\n_original_mixed:\n"
        " stp x29, x30, [sp, #-16]!\n mov x29, sp\n"
        " bl _mixed_fixture\n ldp x29, x30, [sp], #16\n ret\n");
#else
__asm__(".text\n_original_mixed:\n"
        " pushq %rbp\n movq %rsp, %rbp\n"
        " callq _mixed_fixture\n popq %rbp\n retq\n");
#endif
static int check(Mixed m) {
  return bits(m.field_0) == expected[1] && bits(m.field_1) == expected[2] &&
         bits(m.field_2) == expected[0] && m.field_3 == expected_context;
}
int main(void) {
  const uint64_t special[] = {0, UINT64_C(0x8000000000000000), 1,
    UINT64_C(0x7ff0000000000000), UINT64_C(0xfff0000000000000),
    UINT64_C(0x7ff8000000001234), UINT64_C(0x7ff0000000000042),
    UINT64_C(0x0010000000000000), UINT64_MAX};
  for (uintptr_t i = 0; i != 4096; ++i) {
    for (unsigned j = 0; j != 3; ++j)
      expected[j] = i < 64 ? special[(i+j*3)%9] :
          (i+j) * UINT64_C(0x9e3779b97f4a7c15);
    expected_code = (void *)(i * UINT64_C(0xd1b54a32d192ed03));
    expected_context = (void *)(~i * UINT64_C(0x94d049bb133111eb));
    const double a=number(expected[0]), b=number(expected[1]), c=number(expected[2]);
    struct { uint64_t before; Mixed value; uint64_t after; } actual =
      {UINT64_C(0x1234567887654321), {0}, UINT64_C(0xfedcba9876543210)};
    actual.value = mixed_generated(a,b,c,expected_code,expected_context);
    if (calls != 2*i+1 || !check(actual.value) ||
        actual.before != UINT64_C(0x1234567887654321) ||
        actual.after != UINT64_C(0xfedcba9876543210)) return 1;
    actual.value = original_mixed(a,b,c,expected_code,expected_context);
    if (calls != 2*i+2 || !check(actual.value) ||
        actual.before != UINT64_C(0x1234567887654321) ||
        actual.after != UINT64_C(0xfedcba9876543210)) return 2;
  }
  return 0;
}
)";
  executeC(Source, false);
#else
  GTEST_SKIP() << "Native Darwin Swift mixed-register execution required";
#endif
}

TEST(SourceABI, NativeSwiftBooleanTupleUsesI1AndPreservesBothWords) {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__aarch64__)
  const auto Architecture = Arch::AArch64;
#else
  const auto Architecture = Arch::X64;
#endif
  const auto Word = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  const auto Boolean = NdType::makeInt(1, false);
  Boolean->SourceName = kSourceBooleanCType;
  SourceFunctionTypeHint Signature;
  Signature.ReturnType = NdType::makeStruct({Word, Pointer, Boolean});
  Signature.Parameters = {{"word", Word}, {"pointer", Pointer}};
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Signature, Architecture, Error))
      << Error;
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "boolean_tuple_generated";
  Function.ReturnType = Signature.ReturnType;
  Function.SourceTypeHint = Signature;
  std::vector<ExprPtr> Arguments;
  for (unsigned I = 0; I != 2; ++I) {
    const auto &P = Signature.Parameters[I];
    Function.Params.push_back({P.Name, P.Type});
    MedVar V;
    V.Kind = MedVar::Param;
    V.Id = I;
    V.Size = 8;
    Arguments.push_back(HighExpr::makeVar(V, P.Type));
  }
  auto Binding = std::make_shared<SourceCallTypeHint>();
  Binding->CallKind = SourceCallTypeHint::Kind::Native;
  Binding->TargetAddress = 0x2000;
  Binding->TargetName = "boolean_tuple_fixture";
  Binding->Signature = Signature;
  auto Call = HighExpr::makeCall(Binding->TargetName, 0x2000, Arguments);
  Call->Type = Signature.ReturnType;
  Call->SourceCallHint = Binding;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = Call;
  Function.Body = {Return};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Architecture;
  ASSERT_TRUE(HighCEmitter().emit({Function}, OS, Options));
  OS.flush();
  ASSERT_NE(Source.find("_Bool field_2"), std::string::npos) << Source;
  Source += "\ntypedef " + typeToC(Signature.ReturnType) + " Result;\n";
  Source += R"(
#include <stddef.h>
#define SWIFT __attribute__((swiftcall))
_Static_assert(sizeof(Result) == 24 && offsetof(Result, field_2) == 16,
               "Boolean tuple layout");
uint64_t boolean_tuple_calls;
// The fixture deliberately leaves bits 63:1 unspecified, including the seven
// high bits of the Boolean's low byte. A uint8_t declaration fails this test.
#if defined(__aarch64__)
__asm__(".text\n.p2align 2\n_boolean_tuple_fixture:\n"
        " adrp x8, _boolean_tuple_calls@PAGE\n"
        " ldr x9, [x8, _boolean_tuple_calls@PAGEOFF]\n"
        " add x9, x9, #1\n"
        " str x9, [x8, _boolean_tuple_calls@PAGEOFF]\n"
        " mov x2, x0\n eor x0, x0, #1\n ret\n");
#else
__asm__(".text\n_boolean_tuple_fixture:\n"
        " incq _boolean_tuple_calls(%rip)\n"
        " movq %rdi, %rcx\n movq %rsi, %rdx\n"
        " movq %rdi, %rax\n xorq $1, %rax\n retq\n");
#endif
int main(void) {
  unsigned char bytes[257];
  for (uint64_t i = 0; i != 4096; ++i) {
    const uint64_t word = i < 256 ? i : i * UINT64_C(0x9e3779b97f4a7c15);
    void *pointer = i % 7 ? bytes + i % 257 : 0;
    struct { uint64_t before; Result value; uint64_t after; } actual =
        {UINT64_C(0x1234567887654321), {0}, UINT64_C(0xfedcba9876543210)};
    actual.value = boolean_tuple_generated(word, pointer);
    if (actual.value.field_0 != (word ^ 1) ||
        actual.value.field_1 != pointer ||
        (unsigned)actual.value.field_2 != (word & 1) ||
        actual.before != UINT64_C(0x1234567887654321) ||
        actual.after != UINT64_C(0xfedcba9876543210) ||
        boolean_tuple_calls != i + 1) return 1;
  }
  return 0;
}
)";
  executeC(Source, false);
#else
  GTEST_SKIP() << "Native Darwin Swift Boolean tuple execution required";
#endif
}

TEST(SourceABI, SwiftErrorValueAdapterDoesNotShadowItsRuntimeSymbol) {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__aarch64__)
  const auto Architecture = Arch::AArch64;
#else
  const auto Architecture = Arch::X64;
#endif
  const auto Signature = swiftWillThrowSourceSignature(Architecture);
  ASSERT_TRUE(Signature);
  auto Hint = std::make_shared<SourceCallTypeHint>();
  Hint->CallKind = SourceCallTypeHint::Kind::SwiftRuntimeCall;
  Hint->TargetAddress = 0x2000;
  Hint->TargetName = "swift_willThrow";
  Hint->Signature = *Signature;
  auto Call = HighExpr::makeCall(
      "swift_willThrow", 0x1100,
      {HighExpr::makeConst(0x1234, 8), HighExpr::makeConst(0x5678, 8)});
  Call->Type = NdType::makeVoid();
  Call->SourceCallHint = Hint;
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "notify";
  Function.ReturnType = NdType::makeVoid();
  HighStmt Statement;
  Statement.Kind = StmtKind::Call;
  Statement.CallExpr = Call;
  Function.Body = {Statement};
  CEmitterOptions Options;
  Options.TheArch = Architecture;
  Options.Format = BinaryFormat::MachO;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Function}, OS, Options));
  EXPECT_NE(Source.find("neverd_swift_will_throw_value"), std::string::npos);
  EXPECT_EQ(Source.find("static inline void swift_willThrow("),
            std::string::npos);
  executeC(Source + R"(
static unsigned calls;
void runtime(void * __attribute__((swift_context)), void ** __attribute__((swift_error_result))) __asm__("_swift_willThrow") __attribute__((swiftcall));
void __attribute__((swiftcall)) runtime(void * __attribute__((swift_context)) context, void ** __attribute__((swift_error_result)) error) {
  if (context != (void *)0x1234 || *error != (void *)0x5678) __builtin_trap();
  calls++;
}
int main(void) { for (unsigned i=0; i<100; ++i) notify(); return calls != 100; }
)",
           false);
#else
  GTEST_SKIP() << "Native Darwin Swift calling-convention execution required";
#endif
}

TEST(SourceABI, SourceReturnComponentsNeverBecomeRewriteABIEvidence) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    BinaryImage Image;
    Image.Arch = Architecture;
    const auto &TRI = getTargetRegInfo(Architecture);
    PipelineResult Result;
    Result.MedFuncs.resize(2);
    auto &Caller = Result.MedFuncs[0];
    auto &Callee = Result.MedFuncs[1];
    Caller.Entry = 0x1000;
    Callee.Entry = 0x2000;
    Caller.Blocks.resize(1);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Output.Kind = MedVar::Temp;
    Call.Output.Id = 10;
    Call.Output.Size = 16;
    Call.addInput(MedVar::makeConst(Callee.Entry, 8));
    auto Hint = std::make_shared<SourceCallTypeHint>();
    Hint->Signature.ReturnType = NdType::makeInt(16, false);
    std::string Diagnostic;
    ASSERT_TRUE(
        assignDarwinScalarSourceABI(Hint->Signature, Architecture, Diagnostic));
    Call.SourceCallHint = Hint;
    Caller.Blocks[0].Ops.push_back(Call);
    for (unsigned I = 0; I != 2; ++I) {
      MedOp Extract;
      Extract.Opcode = NdOp::SUBBYTES;
      Extract.Output.Kind = MedVar::Reg;
      Extract.Output.Id = 11 + I;
      Extract.Output.Size = 8;
      Extract.Output.RegOff = TRI.IntReturnRegs[I];
      Extract.addInput(Call.Output);
      Extract.addInput(MedVar::makeConst(I * 8, 4));
      Caller.Blocks[0].Ops.push_back(Extract);
    }
    recoverStructReturnFromCallers(Image, Result);
    EXPECT_TRUE(Callee.MultiReturn.empty());
    // Preserve the ordinary aggregate-remodeling path when no source hint
    // supplies the extracts; source annotation must be the deciding boundary.
    Caller.Blocks[0].Ops[0].SourceCallHint.reset();
    recoverStructReturnFromCallers(Image, Result);
    ASSERT_EQ(Callee.MultiReturn.size(), 2U);
    EXPECT_EQ(Callee.MultiReturn[1].RegOff, TRI.IntReturnRegs[1]);
  }
}

TEST(SourceABI, Win64PairNeedsARealHighWordAndAReader) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Register = [&](bool High, int Version) {
    MedVar R;
    R.Kind = MedVar::Reg;
    R.Id = High ? 2 : 1;
    R.SSAVer = Version;
    R.RegOff = High ? TRI.IntReturnReg2 : TRI.IntReturnReg;
    R.TheArch = Image.Arch;
    R.Size = 8;
    return R;
  };
  const auto Make = [](NdOp Code, MedVar Out,
                       std::initializer_list<MedVar> In) {
    MedOp Op;
    Op.Opcode = Code;
    Op.Output = Out;
    for (const auto &V : In)
      Op.addInput(V);
    return Op;
  };
  const auto Word = [](uint64_t Bits) { return MedVar::makeConst(Bits, 8); };
  enum Use { Unused, OnlyNewByte, BothWords };
  for (bool Incoming : {false, true})
    for (Use Read : {Unused, OnlyNewByte, BothWords}) {
      SCOPED_TRACE(Incoming);
      SCOPED_TRACE(Read);
      PipelineResult R;
      R.MedFuncs.resize(2);
      auto &Caller = R.MedFuncs[0];
      auto &Callee = R.MedFuncs[1];
      Caller.Entry = 0x1000;
      Callee.Entry = 0x2000;
      Callee.Blocks.resize(4);
      for (int I = 0; I < 4; ++I) {
        Callee.Blocks[I].Id = I;
        Callee.Blocks[I].StartAddr = Callee.Entry + 16 * I;
      }
      const auto Input = Register(true, 0);
      Callee.Params.push_back(Input);
      auto &Entry = Callee.Blocks[0];
      Entry.Ops.push_back(Make(NdOp::COPY, Input, {Input}));
      Entry.Succs = {1, 2};
      for (int I : {1, 2}) {
        Callee.Blocks[I].Preds = {0};
        Callee.Blocks[I].Succs = {3};
      }
      auto &Last = Callee.Blocks[3];
      Last.Preds = {1, 2};
      auto &High = Last.Phis.emplace_back();
      High.Output = Register(true, 1);
      High.Args = {{1, Word(41)}, {2, Incoming ? Input : Word(42)}};
      Last.Ops = {Make(NdOp::COPY, Register(false, 1), {Word(5)}),
                  Make(NdOp::RETURN, {}, {Word(5)})};
      const MedReturnReg Pair[] = {{TRI.IntReturnReg, 8, false},
                                   {TRI.IntReturnReg2, 8, false}};
      EXPECT_EQ(returnsStructFields(Callee, Pair, Image.Arch, Image.Format,
                                    /*PreservedArguments=*/false),
                !Incoming);

      // A low-byte write after the call reconstructs RDX from the new DL
      // and the old high seven bytes. This is not by itself a consumer.
      auto &Block = Caller.Blocks.emplace_back();
      Block.Id = 0;
      Block.StartAddr = Caller.Entry;
      auto &Call = Block.Ops.emplace_back();
      Call = Make(NdOp::CALL, Register(false, 1), {Word(Callee.Entry)});
      Call.CallSiteId = 1;
      auto &Clobber = Caller.CallClobbers.emplace_back();
      Clobber.CallSiteId = Call.CallSiteId;
      Clobber.Value = Register(true, 1);
      MedVar Keep;
      Keep.Kind = MedVar::Temp;
      Keep.Id = 3;
      Keep.Size = 7;
      Block.Ops.push_back(Make(NdOp::SUBBYTES, Keep, {Clobber.Value, Word(1)}));
      Block.Ops.push_back(Make(NdOp::CONCAT, Register(true, 2),
                               {Keep, MedVar::makeConst(0, 1)}));
      if (Read == OnlyNewByte) {
        auto Byte = Keep;
        Byte.Id = 4;
        Byte.Size = 1;
        Block.Ops.push_back(
            Make(NdOp::SUBBYTES, Byte, {Register(true, 2), Word(0)}));
        Block.Ops.push_back(Make(NdOp::INT_ZEXT, Register(false, 2), {Byte}));
      } else if (Read == BothWords)
        Block.Ops.push_back(Make(NdOp::INT_ADD, Register(false, 2),
                                 {Register(true, 2), Register(false, 1)}));
      Block.Ops.push_back(
          Make(NdOp::RETURN, {}, {Register(false, Read == Unused ? 1 : 2)}));
      recoverStructReturnFromCallers(Image, R);
      EXPECT_EQ(Callee.MultiReturn.size(),
                Read == BothWords && !Incoming ? 2u : 0u);
    }
}

TEST(SourceABI, AArch64CallerFieldReadsDistinguishAnHFAFromAVectorReturn) {
  // `ucvtf v0.4s, v0.4s; mov s1, v0.s[1]; mov s2, v0.s[2]; mov s3, v0.s[3];
  // ret` returns a four-float HFA in s0..s3.  Its last V0 write is a whole
  // vector, which alone reads as a single 16-byte vector return.  A direct
  // caller that reads s0..s3 after the call proves the aggregate.
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  ASSERT_EQ(TRI.FPReturnRegs.size(), 4U);
  constexpr va_t CalleeEntry = 0x2000;
  auto Reg = [](uint64_t Offset, uint16_t Size, int Version) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::AArch64;
    V.RegOff = Offset;
    V.Size = Size;
    V.Id = static_cast<int>(Offset) * 4 + Size;
    V.SSAVer = Version;
    return V;
  };
  for (unsigned WrittenLanes : {4U, 3U})
    for (bool CallerReadsFields : {true, false}) {
      BinaryImage Image;
      Image.Arch = Arch::AArch64;
      PipelineResult Result;
      Result.MedFuncs.resize(2);
      MedFunc &Callee = Result.MedFuncs[0];
      MedFunc &Caller = Result.MedFuncs[1];
      Callee.Entry = CalleeEntry;
      Callee.Blocks.resize(1);
      MedBlock &Body = Callee.Blocks.front();
      const MedVar Vector = Reg(TRI.FPReturnRegs[0], 16, 1);
      MedOp Load;
      Load.Opcode = NdOp::LOAD;
      Load.Addr = CalleeEntry;
      Load.Output = Vector;
      Load.addInput(MedVar::makeConst(0x3000, 8));
      Body.Ops.push_back(Load);
      for (unsigned Lane = 1; Lane < WrittenLanes; ++Lane) {
        MedOp Move;
        Move.Opcode = NdOp::SUBBYTES;
        Move.Addr = CalleeEntry + Lane * 4;
        Move.Output = Reg(TRI.FPReturnRegs[Lane], 4, 1);
        Move.addInput(Vector);
        Move.addInput(MedVar::makeConst(Lane * 4, 8));
        Body.Ops.push_back(Move);
      }
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = CalleeEntry + 0x10;
      Body.Ops.push_back(Return);

      Caller.Entry = 0x1000;
      Caller.Blocks.resize(1);
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = Caller.Entry;
      Call.CallSiteId = 1;
      Call.Output = Reg(TRI.FPReturnRegs[0], 16, 2);
      Call.addInput(MedVar::makeConst(CalleeEntry, 8));
      Caller.Blocks.front().Ops.push_back(Call);
      if (CallerReadsFields) {
        MedStructReturnCandidate Candidate;
        Candidate.CallSiteId = Call.CallSiteId;
        for (uint64_t Field : TRI.FPReturnRegs)
          Candidate.Fields.push_back(Reg(Field, 4, 2));
        Caller.StructReturnCandidates.push_back(Candidate);
      }

      recoverStructReturnFromBody(Image, Result,
                                  StructReturnEvidence::CallersAndBody);
      // A field the callee leaves unwritten is the argument passed in its
      // register (s3 of `return (f4){a, b, c, d};`), so a caller that reads
      // every field proves the aggregate either way.
      if (CallerReadsFields) {
        ASSERT_EQ(Callee.MultiReturn.size(), 4U);
        for (size_t I = 0; I < 4; ++I) {
          EXPECT_EQ(Callee.MultiReturn[I].RegOff, TRI.FPReturnRegs[I]);
          EXPECT_EQ(Callee.MultiReturn[I].Size, 4U);
          EXPECT_TRUE(Callee.MultiReturn[I].IsFP);
        }
      } else {
        // Without a caller that reads every field, the whole-vector V0
        // return stands.
        EXPECT_TRUE(Callee.MultiReturn.empty());
        ASSERT_TRUE(Callee.ReturnType);
        EXPECT_EQ(Callee.ReturnType->Kind, NdTypeKind::Float);
        EXPECT_EQ(Callee.ReturnType->Size, 16U);
      }
    }
}

TEST(SourceABI, StructReturnFieldsNeedTheirLastRealWritesOnEveryReturn) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  auto Reg = [&](unsigned Index, int Version, uint16_t Size = 8) {
    MedVar Value;
    Value.Kind = MedVar::Reg;
    Value.TheArch = Arch::AArch64;
    Value.RegOff = TRI.IntReturnRegs[Index];
    Value.Id = Index;
    Value.SSAVer = Version;
    Value.Size = Size;
    return Value;
  };
  const std::vector<MedReturnReg> Fields = {{TRI.IntReturnRegs[0], 8, false},
                                            {TRI.IntReturnRegs[1], 8, false}};
  for (unsigned Mode = 0; Mode != 8; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    for (unsigned Index = 0; Index != 2; ++Index) {
      MedOp Write;
      Write.Opcode = NdOp::COPY;
      Write.Output = Reg(Index, 1);
      Write.addInput(MedVar::makeConst(7 + Index, 8));
      Block.Ops.push_back(Write);
    }
    if (Mode == 3 || Mode >= 6) {
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Output = Reg(0, 2);
      Call.addInput(MedVar::makeConst(0x2000, 8));
      if (Mode == 7)
        Call.addInput(MedVar::makeUnspecified(8, Arch::AArch64));
      Block.Ops.push_back(Call);
    }
    if (Mode >= 6) {
      MedOp Write;
      Write.Opcode = NdOp::COPY;
      Write.Output = Reg(1, 2);
      Write.addInput(MedVar::makeConst(11, 8));
      Block.Ops.push_back(Write);
    }
    if (Mode >= 1 && Mode <= 4) {
      MedOp Last;
      Last.Opcode = NdOp::COPY;
      Last.Output = Reg(1, 2, Mode == 1 ? 4 : 8);
      Last.addInput(Mode == 2   ? MedVar::makeUnspecified(8, Arch::AArch64)
                    : Mode == 1 ? MedVar::makeConst(9, 4)
                                : Reg(1, 1));
      Block.Ops.push_back(Last);
    }
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Block.Ops.push_back(Return);
    if (Mode == 5) {
      Function.Blocks.emplace_back();
      Function.Blocks.back().Id = 1;
      Function.Blocks.back().Ops.push_back(Return);
    }
    // A copy of X1's earlier value writes it, past a call too: copy
    // propagation leaves one where code kept X1 in a callee-saved register
    // across the call (`mov x21, x1; bl f; mov x1, x21`).
    EXPECT_EQ(
        returnsStructFields(Function, Fields, Arch::AArch64, BinaryFormat::ELF),
        Mode == 0 || Mode == 3 || Mode == 4 || Mode == 6);
  }
}

TEST(SourceABI, StructReturnFieldsPassOnARecordACallReturned) {
  // `bl make; ldp x29, x30, [sp], #16; ret` returns what make returned, and
  // Rust's catch_unwind::cleanup keeps __rust_panic_cleanup's X1 in X20
  // across another call: each proves its record once its callee does.
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  auto Reg = [&](uint64_t Offset, int Id, int Version) {
    MedVar Value;
    Value.Kind = MedVar::Reg;
    Value.TheArch = Arch::AArch64;
    Value.RegOff = Offset;
    Value.Id = Id;
    Value.SSAVer = Version;
    Value.Size = 8;
    return Value;
  };
  const uint64_t X0 = TRI.IntReturnRegs[0], X1 = TRI.IntReturnRegs[1];
  const uint64_t X20 = X1 + 19 * (X1 - X0);
  const std::vector<MedReturnReg> Fields = {{X0, 8, false}, {X1, 8, false}};
  const auto Call = [&](va_t Target, uint32_t Site, MedVar Result) {
    MedOp Op;
    Op.Opcode = NdOp::CALL;
    Op.CallSiteId = Site;
    Op.Output = Result;
    Op.addInput(MedVar::makeConst(Target, 8));
    return Op;
  };
  const auto Copy = [](MedVar To, MedVar From) {
    MedOp Op;
    Op.Opcode = NdOp::COPY;
    Op.Output = To;
    Op.addInput(From);
    return Op;
  };
  for (const bool Held : {false, true}) {
    SCOPED_TRACE(Held);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    Block.Ops.push_back(Call(0x2000, 1, Reg(X0, 0, 1)));
    Function.CallClobbers.push_back({Reg(X1, 1, 1), 1});
    if (Held) {
      Block.Ops.push_back(Copy(Reg(X20, 20, 1), Reg(X1, 1, 1)));
      Block.Ops.push_back(Copy(Reg(X20 + 8, 19, 1), Reg(X0, 0, 1)));
      Block.Ops.push_back(Call(0x3000, 2, Reg(X0, 0, 2)));
      Function.CallClobbers.push_back({Reg(X1, 1, 2), 2});
      Block.Ops.push_back(Copy(Reg(X1, 1, 3), Reg(X20, 20, 1)));
      Block.Ops.push_back(Copy(Reg(X0, 0, 3), Reg(X20 + 8, 19, 1)));
    }
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Block.Ops.push_back(Return);
    // A call's clobber is no field of its own.
    EXPECT_FALSE(returnsStructFields(Function, Fields, Arch::AArch64,
                                     BinaryFormat::ELF));
    // The routine the record comes from, and no other call.
    const std::set<va_t> Forwarded = forwardedRecordCallees(
        Function, Fields, limits::pipeline::kStructReturnForwarderScanOps);
    EXPECT_EQ(Forwarded, (std::set<va_t>{0x2000}));
    EXPECT_TRUE(returnsStructFields(Function, Fields, Arch::AArch64,
                                    BinaryFormat::ELF, true, &Forwarded));
    const std::set<va_t> Other = {0x3000};
    EXPECT_FALSE(returnsStructFields(Function, Fields, Arch::AArch64,
                                     BinaryFormat::ELF, true, &Other));
  }
}

TEST(SourceABI, StructReturnLowViewsKeepTheirWholeDefinition) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  const auto Reg = [&](unsigned Index, uint16_t Bytes) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::AArch64;
    V.RegOff = TRI.IntReturnRegs[Index];
    V.Id = 1 + Index + (Bytes == 4 ? 10 : 0);
    V.SSAVer = 1;
    V.Size = Bytes;
    return V;
  };
  const std::vector<MedReturnReg> Fields = {{TRI.IntReturnRegs[0], 8, false},
                                            {TRI.IntReturnRegs[1], 8, false}};
  for (unsigned Mode = 0; Mode != 4; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Function;
    Function.Entry = 0x1000;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    MedVar Temp;
    Temp.Kind = MedVar::Temp;
    Temp.Id = 20;
    Temp.Size = 8;
    MedOp Define;
    Define.Opcode = NdOp::COPY;
    Define.Output = Temp;
    Define.addInput(Mode == 3 ? MedVar::makeUnspecified(8, Arch::AArch64)
                              : MedVar::makeConst(7, 8));
    Block.Ops.push_back(Define);
    MedOp Whole;
    Whole.Opcode = NdOp::COPY;
    Whole.Output = Reg(0, 8);
    Whole.addInput(Mode == 1 ? MedVar::makeConst(19, 8) : Temp);
    Block.Ops.push_back(Whole);
    // An unrelated register write separates the whole write and low view.
    MedOp Second = Whole;
    Second.Output = Reg(1, 8);
    Second.Inputs[0] = MedVar::makeConst(11, 8);
    Block.Ops.push_back(Second);
    MedOp View;
    View.Opcode = NdOp::SUBBYTES;
    View.Output = Reg(0, 4);
    View.addInput(Temp);
    View.addInput(MedVar::makeConst(Mode == 2 ? 1 : 0, 4));
    Block.Ops.push_back(View);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Block.Ops.push_back(Return);
    EXPECT_EQ(
        returnsStructFields(Function, Fields, Arch::AArch64, BinaryFormat::ELF),
        Mode == 0);
  }
}

TEST(SourceABI, StructReturnFieldsFollowAllPredecessorsAndUnknownInputs) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  const auto Reg = [&](unsigned Index, int Version, uint16_t Size = 8) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::AArch64;
    V.RegOff = TRI.IntReturnRegs[Index];
    V.Id = Index;
    V.SSAVer = Version;
    V.Size = Size;
    return V;
  };
  const auto Copy = [&](MedVar Out, MedVar Input) {
    MedOp Op;
    Op.Opcode = NdOp::COPY;
    Op.Output = Out;
    Op.addInput(Input);
    return Op;
  };
  const std::vector<MedReturnReg> Fields = {{TRI.IntReturnRegs[0], 8, false},
                                            {TRI.IntReturnRegs[1], 8, false}};
  for (unsigned Variant = 0; Variant != 6; ++Variant) {
    SCOPED_TRACE(Variant);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(3);
    for (unsigned I = 0; I != 3; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + I * 0x10;
    }
    F.Blocks[0].Succs = {1};
    F.Blocks[1].Preds = {0, 1};
    F.Blocks[1].Succs = {1, 2};
    F.Blocks[2].Preds = {1};
    F.Blocks[0].Ops.push_back(Copy(Reg(0, 1), MedVar::makeConst(7, 8)));
    if (Variant != 1)
      F.Blocks[0].Ops.push_back(Copy(Reg(1, 1), MedVar::makeConst(11, 8)));
    else
      F.Blocks[0].Ops.push_back(
          Copy(Reg(1, 1), MedVar::makeUnspecified(8, Arch::AArch64)));
    if (Variant == 2) {
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Output = Reg(0, 2);
      Call.addInput(MedVar::makeConst(0x2000, 8));
      F.Blocks[1].Ops.push_back(Call);
    }
    if (Variant == 3)
      F.Blocks[1].Ops.push_back(Copy(Reg(1, 2, 4), MedVar::makeConst(11, 4)));
    if (Variant == 4) {
      MedVar Temp;
      Temp.Kind = MedVar::Temp;
      Temp.Id = 10;
      Temp.Size = 8;
      F.Blocks[1].Ops.push_back(
          Copy(Temp, MedVar::makeUnspecified(8, Arch::AArch64)));
      F.Blocks[1].Ops.push_back(Copy(Reg(1, 2), Temp));
    }
    if (Variant == 5) {
      PhiNode Phi;
      Phi.Output = Reg(1, 2);
      Phi.Args = {{0, MedVar::makeConst(11, 8)}};
      Phi.ExceptionalEntry = MedVar::makeUnspecified(8, Arch::AArch64);
      F.Blocks[1].Phis.push_back(Phi);
      MedVar Temp = Phi.Output;
      Temp.Kind = MedVar::Temp;
      Temp.Id = 10;
      F.Blocks[1].Ops.push_back(Copy(Temp, Phi.Output));
      F.Blocks[1].Ops.push_back(Copy(Reg(1, 3), Temp));
    }
    MedOp Ret;
    Ret.Opcode = NdOp::RETURN;
    F.Blocks[2].Ops.push_back(Ret);
    EXPECT_EQ(returnsStructFields(F, Fields, Arch::AArch64, BinaryFormat::ELF),
              Variant == 0);
  }
}

TEST(SourceABI, StructReturnFieldsUseCompleteConstantPhis) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    for (bool Floating : {false, true}) {
      const auto &Registers = Floating ? TRI.FPReturnRegs : TRI.IntReturnRegs;
      ASSERT_GE(Registers.size(), 2U);
      const uint16_t Bytes = Floating ? 4 : 8;
      const std::vector<MedReturnReg> Fields = {
          {Registers[0], Bytes, Floating}, {Registers[1], Bytes, Floating}};
      for (unsigned Variant = 0; Variant != 12; ++Variant) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Floating);
        SCOPED_TRACE(Variant);
        MedFunc Function;
        Function.Entry = 0x1000;
        Function.Blocks.resize(5);
        for (unsigned I = 0; I != Function.Blocks.size(); ++I) {
          Function.Blocks[I].Id = I;
          Function.Blocks[I].StartAddr = Function.Entry + I * 0x10;
        }
        Function.Blocks[0].Succs = {1, 2};
        for (unsigned I : {1U, 2U}) {
          Function.Blocks[I].Preds = {0};
          Function.Blocks[I].Succs = {3};
        }
        auto &Join = Function.Blocks[3];
        Join.Preds = {1, 2};
        Join.Succs = {4};
        auto &Exit = Function.Blocks[4];
        Exit.Preds = {3};
        // Constant propagation has replaced predecessor writes by literal
        // incoming values. The PHIs are now the complete field definitions.
        for (unsigned I = 0; I != 2; ++I) {
          PhiNode Phi;
          Phi.Output.Kind = MedVar::Reg;
          Phi.Output.TheArch = Architecture;
          Phi.Output.RegOff = Registers[I];
          Phi.Output.Id = I + 1;
          Phi.Output.SSAVer = 1;
          Phi.Output.Size = Bytes;
          Phi.Args = {{1, MedVar::makeConst(7 + I, Bytes)},
                      {2, MedVar::makeConst(13 + I, Bytes)}};
          Join.Phis.push_back(Phi);
        }
        auto &Second = Join.Phis[1];
        if (Variant == 1)
          Second.Args[1].second = MedVar::makeUnspecified(Bytes, Architecture);
        if (Variant == 2)
          Second.Args.pop_back();
        if (Variant == 3)
          Second.Args[1].first = 0;
        if (Variant == 4)
          Second.Args[1].first = 1;
        if (Variant == 5) {
          Join.ExceptionalPreds = {{0, Join.StartAddr}};
          Second.ExceptionalEntry =
              MedVar::makeUnspecified(Bytes, Architecture);
        }
        if (Variant == 6) {
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.Output = Join.Phis[0].Output;
          Call.Output.SSAVer = 2;
          Call.addInput(MedVar::makeConst(0x2000, 8));
          Exit.Ops.push_back(Call);
        }
        if (Variant == 7) {
          MedOp Write;
          Write.Opcode = NdOp::COPY;
          Write.Output = Second.Output;
          Write.Output.SSAVer = 2;
          Write.Output.Size = Bytes / 2;
          Write.addInput(MedVar::makeConst(1, Bytes / 2));
          Exit.Ops.push_back(Write);
        }
        if (Variant == 8)
          Second.Output.Size = Bytes / 2;
        if (Variant == 9 || Variant == 10) {
          PhiNode View = Second;
          View.Output.Id += 10;
          View.Output.Size = Bytes / 2;
          for (auto &[Pred, Input] : View.Args)
            Input = MedVar::makeUnspecified(Bytes / 2, Architecture);
          Join.Phis.push_back(View);
          if (Variant == 10)
            std::reverse(Join.Phis.begin(), Join.Phis.end());
        }
        if (Variant == 11)
          Second.Args[1].second = MedVar::makeConst(1, Bytes / 2);
        MedOp Return;
        Return.Opcode = NdOp::RETURN;
        Exit.Ops.push_back(Return);
        EXPECT_EQ(returnsStructFields(Function, Fields, Architecture,
                                      BinaryFormat::ELF),
                  Variant == 0 || Variant == 9 || Variant == 10);
      }
    }
  }
}

TEST(SourceABI, AArch64BodyReturnUsesPreDCELaterRegisterReads) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  ASSERT_GE(TRI.IntReturnRegs.size(), 2U);
  auto Reg = [](uint64_t Offset, int Version) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::AArch64;
    V.RegOff = Offset;
    V.Size = 8;
    V.Id = static_cast<int>(Offset);
    V.SSAVer = Version;
    return V;
  };
  for (bool LaterRead : {false, true}) {
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    PipelineResult Result;
    Result.MedFuncs.resize(1);
    Result.LowFuncs.resize(1);
    auto &MF = Result.MedFuncs.front();
    auto &LF = Result.LowFuncs.front();
    MF.Entry = LF.Entry = 0x1000;
    MF.Blocks.resize(1);
    LF.Blocks.resize(1);
    auto &MB = MF.Blocks.front();
    auto &LB = LF.Blocks.front();
    MB.Id = LB.Id = 0;
    MB.StartAddr = LB.StartAddr = MF.Entry;
    MB.EndAddr = LB.EndAddr = 0x1010;
    for (unsigned I = 0; I != 2; ++I) {
      const uint64_t RegOff = TRI.IntReturnRegs[I];
      const va_t Addr = MF.Entry + I * 4;
      MedOp Write;
      Write.Opcode = NdOp::INT_ADD;
      Write.Addr = Addr;
      Write.Output = Reg(RegOff, 1);
      Write.addInput(Reg(RegOff, 0));
      Write.addInput(MedVar::makeConst(I + 1, 8));
      MB.Ops.push_back(Write);

      LowOp RawWrite;
      RawWrite.Opcode = NdOp::INT_ADD;
      RawWrite.Addr = Addr;
      RawWrite.Output = NdVar::reg(RegOff, 8);
      RawWrite.addInput(NdVar::reg(RegOff, 8));
      RawWrite.addInput(NdVar::cst(I + 1, 8));
      LB.Ops.push_back(RawWrite);
    }
    // Flag calculations from the X1-producing instruction read X1 at that
    // same address.  They cannot disqualify a genuine two-register return.
    LowOp SameInstructionFlag;
    SameInstructionFlag.Opcode = NdOp::INT_EQUAL;
    SameInstructionFlag.Addr = 0x1004;
    SameInstructionFlag.Output = NdVar::reg(TRI.FlagZF, 1);
    SameInstructionFlag.addInput(NdVar::reg(TRI.IntReturnRegs[1], 8));
    SameInstructionFlag.addInput(NdVar::cst(0, 8));
    LB.Ops.push_back(SameInstructionFlag);

    if (LaterRead) {
      // The later CMP disappears from optimized MedIR when its flags are dead,
      // but its distinct LowIR instruction still consumes W1.
      LowOp Compare;
      Compare.Opcode = NdOp::INT_EQUAL;
      Compare.Addr = 0x1008;
      Compare.Output = NdVar::reg(TRI.FlagZF, 1);
      Compare.addInput(NdVar::reg(TRI.IntReturnRegs[1], 4));
      Compare.addInput(NdVar::cst(0, 4));
      LB.Ops.push_back(Compare);
    }
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = 0x100C;
    Return.addInput(Reg(TRI.IntReturnRegs[0], 1));
    MB.Ops.push_back(Return);
    LowOp RawReturn;
    RawReturn.Opcode = NdOp::RETURN;
    RawReturn.Addr = Return.Addr;
    LB.Ops.push_back(RawReturn);

    // No caller reads W1, so only the body's writes could show a field.
    recoverStructReturnFromBody(Image, Result, StructReturnEvidence::Callers);
    EXPECT_TRUE(MF.MultiReturn.empty());
    recoverStructReturnFromBody(Image, Result,
                                StructReturnEvidence::CallersAndBody);
    if (LaterRead)
      EXPECT_TRUE(MF.MultiReturn.empty());
    else {
      ASSERT_EQ(MF.MultiReturn.size(), 2U);
      EXPECT_EQ(MF.MultiReturn[1].RegOff, TRI.IntReturnRegs[1]);
    }
  }
}

TEST(SourceABI, CallbackTypesKeepTheirSignaturesAndRejectMalformedGraphs) {
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  const auto Callback =
      NdType::makePtr(NdType::makeFunc(NdType::makeVoid(), {Pointer}));
  const auto Other = NdType::makePtr(NdType::makeFunc(
      NdType::makeVoid(), {NdType::makePtr(NdType::makeVoid())}));
  EXPECT_TRUE(equalSourceTypes(Callback, Other));
  EXPECT_FALSE(equalSourceTypes(Callback, Pointer));
  EXPECT_FALSE(equalSourceTypes(Callback, NdType::makePtr(NdType::makeFunc(
                                              NdType::makeInt(4), {Pointer}))));
  EXPECT_FALSE(equalSourceTypes(
      Callback, NdType::makePtr(NdType::makeFunc(NdType::makeVoid()))));
  // A different callback convention cannot enter an ordinary-C projection,
  // even if its integer and pointer carriers happen to be identical.
  for (auto Convention :
       {types::CallingConvention::Stdcall, types::CallingConvention::Vectorcall,
        types::CallingConvention::Win64}) {
    auto Specialized = NdType::makePtr(
        NdType::makeFunc(NdType::makeVoid(), {Pointer}, Convention));
    EXPECT_FALSE(equalSourceTypes(Specialized, Callback));
    EXPECT_FALSE(equalSourceTypes(Specialized, Specialized));
  }
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = Callback;
    Hint.Parameters = {{"callback", Callback}, {"context", Pointer}};
    std::string Diagnostic;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Diagnostic))
        << Diagnostic;
    EXPECT_EQ(Hint.Parameters[0].Location.RegisterOffset,
              getTargetRegInfo(Architecture).IntParamRegs[0]);
    EXPECT_EQ(Hint.Parameters[0].Location.ValueBytes, 8U);
    for (const auto &Invalid :
         {NdType::makeFunc(nullptr),
          NdType::makeFunc(NdType::makeVoid(), {NdType::makeVoid()}),
          NdType::makeFunc(NdType::makeVoid(), {Callback->Pointee}),
          NdType::makeFunc(Callback->Pointee),
          NdType::makeFunc(NdType::makeVoid(), {Pointer},
                           types::CallingConvention::Unspecified, true),
          NdType::makeFunc(NdType::makeVoid(),
                           std::vector<TypeRef>(65, Pointer))}) {
      Hint.Parameters[0].Type = NdType::makePtr(Invalid);
      EXPECT_FALSE(validateSourceABI(Hint, Diagnostic));
      EXPECT_FALSE(
          equalSourceTypes(Hint.Parameters[0].Type, Hint.Parameters[0].Type));
    }
    auto Cycle = NdType::makePtr();
    Cycle->Pointee = Cycle;
    Hint.Parameters[0].Type = Cycle;
    EXPECT_FALSE(validateSourceABI(Hint, Diagnostic));
    EXPECT_FALSE(equalSourceTypes(Cycle, Cycle));
    Cycle->Pointee.reset();
    auto Recursive = NdType::makeFunc(NdType::makeVoid());
    auto RecursivePointer = NdType::makePtr(Recursive);
    Recursive->ParamTypes.push_back(RecursivePointer);
    Hint.Parameters[0].Type = RecursivePointer;
    EXPECT_FALSE(validateSourceABI(Hint, Diagnostic));
    EXPECT_FALSE(equalSourceTypes(RecursivePointer, RecursivePointer));
    Recursive->ParamTypes.clear();
    auto TooDeep = Pointer;
    for (unsigned I = 0; I < 17; ++I)
      TooDeep = NdType::makePtr(TooDeep);
    EXPECT_FALSE(equalSourceTypes(TooDeep, TooDeep));
  }
}

SourceFunctionTypeHint declaration(TypeRef Result) {
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = std::move(Result);
  Hint.Parameters = {{"objc_self", NdType::makePtr()},
                     {"objc_cmd", NdType::makePtr()}};
  return Hint;
}

TEST(SourceABI, DarwinMixedArgumentsUseIndependentBanks) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto Hint = declaration(NdType::makeFloat(8));
    Hint.Parameters.insert(Hint.Parameters.end(),
                           {{"arg0", NdType::makeInt(4)},
                            {"arg1", NdType::makeFloat(8)},
                            {"arg2", NdType::makeInt(8)},
                            {"arg3", NdType::makeFloat(4)}});
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Architecture, Error)) << Error;
    const auto &TRI = getTargetRegInfo(Architecture);
    EXPECT_EQ(Hint.Parameters[2].Location.RegisterOffset, TRI.IntParamRegs[2]);
    EXPECT_EQ(Hint.Parameters[3].Location.RegisterOffset, TRI.FPParamRegs[0]);
    EXPECT_EQ(Hint.Parameters[4].Location.RegisterOffset, TRI.IntParamRegs[3]);
    EXPECT_EQ(Hint.Parameters[5].Location.RegisterOffset, TRI.FPParamRegs[1]);
    EXPECT_EQ(Hint.Parameters[5].Location.ValueBytes, 4);
    EXPECT_EQ(Hint.ReturnLocation.Kind, SourceABICarrierKind::FloatingRegister);
    EXPECT_EQ(Hint.ReturnLocation.RegisterOffset, TRI.FPReturnReg);
  }
}

TEST(SourceABI, DarwinStackLayoutPreservesNarrowArgumentOffsets) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto Hint = declaration(NdType::makeInt(4));
    const auto Registers = getTargetRegInfo(Architecture).IntParamRegs.size();
    for (size_t I = 2; I < Registers; ++I)
      Hint.Parameters.push_back(
          {"arg" + std::to_string(I - 2), NdType::makeInt(4)});
    Hint.Parameters.insert(Hint.Parameters.end(),
                           {{"byte", NdType::makeInt(1)},
                            {"short_value", NdType::makeInt(2)},
                            {"integer", NdType::makeInt(4)}});
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Architecture, Error)) << Error;
    for (size_t I = 0; I != 3; ++I) {
      const auto &L = Hint.Parameters[Registers + I].Location;
      EXPECT_EQ(L.Kind, SourceABICarrierKind::Stack);
      EXPECT_EQ(L.EntryStackOffset, Architecture == Arch::AArch64
                                        ? int64_t(I * 2)
                                        : int64_t(8 + I * 8));
    }
  }
}

TEST(SourceABI, FloatingBankOverflowDoesNotConsumeIntegerRegisters) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto Hint = declaration(NdType::makeFloat(8));
    for (unsigned I = 0; I != 9; ++I)
      Hint.Parameters.push_back(
          {"arg" + std::to_string(I), NdType::makeFloat(8)});
    Hint.Parameters.push_back({"integer", NdType::makeInt(8)});
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Architecture, Error)) << Error;
    EXPECT_EQ(Hint.Parameters[10].Location.Kind, SourceABICarrierKind::Stack);
    EXPECT_EQ(Hint.Parameters[10].Location.EntryStackOffset,
              Architecture == Arch::X64 ? 8 : 0);
    EXPECT_EQ(Hint.Parameters[11].Location.RegisterOffset,
              getTargetRegInfo(Architecture).IntParamRegs[2]);
  }
}

TEST(SourceABI, RejectsConflictingCarriersAndUnmodelledTypes) {
  auto Hint = declaration(NdType::makeInt(8));
  std::string Error;
  ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Arch::AArch64, Error));
  auto Bad = Hint;
  Bad.Parameters[1].Location = Bad.Parameters[0].Location;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  EXPECT_NE(Error.find("share"), std::string::npos);
  Bad = Hint;
  Bad.ReturnLocation.Kind = SourceABICarrierKind::FloatingRegister;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters[0].Location.ValueBytes = 4;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters[0].Type = NdType::makeFloat(16);
  EXPECT_FALSE(assignDarwinObjCSourceABI(Bad, Arch::AArch64, Error));
  Bad = Hint;
  Bad.Parameters[0].Location = {SourceABICarrierKind::Stack, 0, 0, 8};
  Bad.Parameters[1].Location = {SourceABICarrierKind::Stack, 0, 0, 8};
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  EXPECT_NE(Error.find("Overlapping"), std::string::npos);
}

TEST(SourceABI, NarrowReturnExtensionRequiresAnExplicitDarwinArm64Carrier) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    for (const uint16_t Bytes : {1, 2, 4, 8}) {
      auto Hint = declaration(NdType::makeInt(Bytes));
      std::string Error;
      ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Architecture, Error));
      EXPECT_EQ(Hint.ReturnLocation.ExtendTo32Bits,
                Architecture == Arch::AArch64 && Bytes < 4);
      Hint.ReturnLocation.ExtendTo32Bits = true;
      EXPECT_EQ(validateSourceABI(Hint, Error),
                Architecture == Arch::AArch64 && Bytes < 4);
    }
  }
  auto Hint = declaration(NdType::makeInt(1));
  std::string Error;
  ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Arch::AArch64, Error));
  Hint.Parameters[0].Location.ExtendTo32Bits = true;
  EXPECT_FALSE(validateSourceABI(Hint, Error));
  Hint.Parameters[0].Location.ExtendTo32Bits = false;
  Hint.ReturnType = NdType::makeFloat(4);
  Hint.ReturnLocation = {SourceABICarrierKind::FloatingRegister,
                         getTargetRegInfo(Arch::AArch64).FPReturnReg, 0, 4,
                         true};
  EXPECT_FALSE(validateSourceABI(Hint, Error));
  Hint.ReturnType = NdType::makeVoid();
  Hint.ReturnLocation = {};
  Hint.ReturnLocation.ExtendTo32Bits = true;
  EXPECT_FALSE(validateSourceABI(Hint, Error));
}

TEST(SourceABI, NarrowParameterExtensionRequiresAnIntegerRegisterCarrier) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    for (uint16_t Bytes : {1, 2, 4, 8}) {
      for (bool Signed : {false, true}) {
        SourceFunctionTypeHint Hint;
        Hint.ReturnType = NdType::makeVoid();
        Hint.Parameters.assign(10, {"value", NdType::makeInt(Bytes, Signed)});
        std::string Error;
        ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
        for (auto &Parameter : Hint.Parameters) {
          const bool Extended =
              Bytes < 4 &&
              Parameter.Location.Kind == SourceABICarrierKind::IntegerRegister;
          EXPECT_EQ(Parameter.Location.ExtendTo32Bits, Extended);
          auto Bad = Hint;
          const auto Index = &Parameter - Hint.Parameters.data();
          Bad.Parameters[Index].Location.ExtendTo32Bits = true;
          EXPECT_EQ(validateSourceABI(Bad, Error), Extended);
        }
      }
    }
  }
}

TEST(SourceABI, ExplicitSwiftReceiverCanUseDedicatedCalleeSavedRegister) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.Origin = SourceFunctionTypeHint::OriginKind::SwiftMangled;
    Hint.Architecture = Architecture;
    Hint.HasExplicitABI = true;
    Hint.ReturnType = NdType::makeInt(8);
    const auto &TRI = getTargetRegInfo(Architecture);
    Hint.ReturnLocation = {SourceABICarrierKind::IntegerRegister,
                           TRI.IntReturnReg, 0, 8};
    // Swift class receivers use these dedicated registers; the validator must
    // not impose Objective-C's two hidden leading arguments.
    const auto Dedicated =
        Architecture == Arch::AArch64 ? a64reg::X20 : x86reg::R13;
    Hint.Parameters = {
        {"self",
         NdType::makePtr(),
         {SourceABICarrierKind::IntegerRegister, Dedicated, 0, 8}}};
    std::string Error;
    EXPECT_TRUE(validateSourceABI(Hint, Error)) << Error;
  }
}

TEST(SourceABI, PackedGenericSlotReadsBindToDistinctSourceParameters) {
  auto Hint = declaration(NdType::makeInt(4));
  for (unsigned I = 0; I != 6; ++I)
    Hint.Parameters.push_back({"arg" + std::to_string(I), NdType::makeInt(4)});
  Hint.Parameters.insert(Hint.Parameters.end(), {{"arg6", NdType::makeInt(1)},
                                                 {"arg7", NdType::makeInt(2)},
                                                 {"arg8", NdType::makeInt(4)}});
  MedFunc Func;
  Func.Name = "packed";
  Func.SourceTypeHint = Hint;
  MedBlock Block;
  Block.Id = 0;
  for (unsigned I = 0; I != 3; ++I) {
    MedOp Read;
    Read.Opcode = I ? NdOp::SUBBYTES : NdOp::COPY;
    Read.Output.Kind = MedVar::Temp;
    Read.Output.Id = 20 + I;
    Read.Output.Size = uint16_t(1U << I);
    MedVar Slot;
    Slot.Kind = MedVar::Param;
    Slot.Id = 8;
    Slot.RegOff = kNoParamReg;
    Slot.Size = I ? 8 : 1;
    Read.addInput(Slot);
    if (I)
      Read.addInput(MedVar::makeConst(I * 2, 4));
    Block.Ops.push_back(Read);
  }
  Func.Blocks.push_back(Block);
  inferMedTypes(Func, Arch::AArch64);
  ASSERT_TRUE(Func.SourceTypeHint);
  ASSERT_TRUE(Func.SourceParametersBound);
  ASSERT_EQ(Func.Params.size(), 11U);
  for (unsigned I = 0; I != 3; ++I) {
    const auto &Read = Func.Blocks[0].Ops[I];
    EXPECT_EQ(Read.Inputs[0].Id, 8 + int(I));
    EXPECT_EQ(Read.Inputs[0].Size, 1U << I);
    if (I)
      EXPECT_EQ(Read.Inputs[1].ConstVal, 0U);
  }
  inferMedTypes(Func, Arch::AArch64);
  ASSERT_TRUE(Func.SourceTypeHint);
  EXPECT_EQ(Func.Blocks[0].Ops[2].Inputs[0].Id, 10);
  // An eight-byte read of this packed slot includes independent arguments and
  // padding; reject the projection instead of assigning it to the first one.
  Func.SourceParametersBound = false;
  Func.Blocks[0].Ops.resize(1);
  Func.Blocks[0].Ops[0].Inputs[0].Size = 8;
  Func.Blocks[0].Ops[0].Output.Size = 8;
  inferMedTypes(Func, Arch::AArch64);
  EXPECT_FALSE(Func.SourceTypeHint);
}

TEST(SourceABI, SourceStackExpressionsPreserveExactEntryOffsets) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    auto Hint = declaration(NdType::makeInt(4));
    for (size_t I = 2; I < TRI.IntParamRegs.size(); ++I)
      Hint.Parameters.push_back(
          {"unused" + std::to_string(I), NdType::makeInt(8)});
    Hint.Parameters.insert(Hint.Parameters.end(),
                           {{"byte", NdType::makeInt(1)},
                            {"short_value", NdType::makeInt(2)},
                            {"integer", NdType::makeInt(4)}});
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Architecture, Error)) << Error;
    for (size_t I = 0; I != 3; ++I) {
      const auto Index = TRI.IntParamRegs.size() + I;
      const auto &Location = Hint.Parameters[Index].Location;
      const int64_t BaseOffset = Architecture == Arch::X64 ? 8 : 0;
      const auto SlotOffset = Location.EntryStackOffset - BaseOffset;
      MedFunc Func;
      Func.Name = "stack_parameter";
      Func.SourceTypeHint = Hint;
      Func.SourceTypeHint->ReturnType = Hint.Parameters[Index].Type;
      Func.SourceTypeHint->ReturnLocation.ValueBytes = Location.ValueBytes;
      MedVar Slot;
      Slot.Kind = MedVar::Param;
      Slot.TheArch = Architecture;
      Slot.Id = static_cast<int>(TRI.IntParamRegs.size() + SlotOffset / 8);
      Slot.RegOff = kNoParamReg;
      Slot.Size = SlotOffset % 8 ? 8 : Location.ValueBytes;
      MedOp Read;
      Read.Opcode = SlotOffset % 8 ? NdOp::SUBBYTES : NdOp::COPY;
      Read.Output.Kind = MedVar::Reg;
      Read.Output.TheArch = Architecture;
      Read.Output.Id = 20;
      Read.Output.RegOff = TRI.IntReturnReg;
      Read.Output.Size = Location.ValueBytes;
      Read.addInput(Slot);
      if (SlotOffset % 8)
        Read.addInput(MedVar::makeConst(SlotOffset % 8, 4));
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.addInput(Read.Output);
      MedBlock Block;
      Block.Id = 0;
      Block.Ops = {Read, Return};
      Func.Blocks.push_back(Block);
      inferMedTypes(Func, Architecture);
      ASSERT_TRUE(Func.SourceTypeHint);
      ASSERT_EQ(Func.Params[Index].RegOff, kNoParamReg);
      auto High = MedToHighConverter().convert(Func, Architecture);
      ASSERT_TRUE(High.SourceTypeHint);
      unsigned References = 0;
      auto Check = [&](auto &&Self, const ExprPtr &Expression) -> void {
        if (!Expression)
          return;
        if (Expression->Kind == ExprKind::Var &&
            Expression->Var.Kind == MedVar::Param) {
          ++References;
          EXPECT_EQ(Expression->Var.Id, int(Index));
          EXPECT_EQ(Expression->Var.StackOff, Location.EntryStackOffset);
          EXPECT_NE(Expression->Var.StackOff, -1);
          EXPECT_EQ(Expression->Var.Size, Location.ValueBytes);
        }
        for (const auto &Operand : Expression->Operands)
          Self(Self, Operand);
      };
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        forEachRhsExpr(Statement, [&](const ExprPtr &Expression) {
          Check(Check, Expression);
        });
      });
      EXPECT_GT(References, 0U);
      EXPECT_EQ(Func.Params[Index].RegOff, kNoParamReg);
    }
  }
}

TEST(SourceABI, StoredParametersCannotAliasCallResultIdentities) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (auto Opcode : {NdOp::CALL, NdOp::INDIR_CALL, NdOp::INTRINSIC}) {
      if (Opcode == NdOp::INTRINSIC && Architecture != Arch::X64)
        continue;
      SCOPED_TRACE(testing::Message() << static_cast<int>(Architecture) << ":"
                                      << static_cast<int>(Opcode));
      auto Hint = declaration(NdType::makeVoid());
      for (unsigned I = 0; I != 9; ++I)
        Hint.Parameters.push_back(
            {"value" + std::to_string(I), NdType::makeFloat(8)});
      std::string Error;
      ASSERT_TRUE(assignDarwinObjCSourceABI(Hint, Architecture, Error))
          << Error;
      MedFunc Func;
      Func.Entry = 0x1000;
      Func.Name = "stored_parameter";
      Func.SourceTypeHint = Hint;
      Func.SourceParametersBound = true;
      Func.ReturnType = Hint.ReturnType;
      for (size_t I = 0; I < Hint.Parameters.size(); ++I) {
        const auto &Binding = Hint.Parameters[I];
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.TheArch = Architecture;
        Parameter.Id = static_cast<int>(I);
        Parameter.Size = Binding.Type->Size;
        Parameter.RegOff = Binding.Location.Kind == SourceABICarrierKind::Stack
                               ? kNoParamReg
                               : Binding.Location.RegisterOffset;
        Func.Params.push_back(Parameter);
        Func.TypedParams.push_back({Binding.Name, Binding.Type});
      }
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.Addr = Func.Entry;
      Store.addInput(Func.Params[0]);
      Store.addInput(Func.Params.back());
      MedOp Call;
      Call.Opcode = Opcode;
      Call.Addr = Func.Entry + 4;
      Call.Output = Func.Params.back();
      Call.Output.Kind = MedVar::Temp;
      Call.Output.RegOff = 0;
      Call.Output.Size = 4;
      Call.addInput(Opcode == NdOp::INTRINSIC
                        ? MedVar::makeConst(
                              static_cast<uint64_t>(Intrinsic::X86ReadMXCSR), 4)
                    : Opcode == NdOp::INDIR_CALL
                        ? Func.Params[1]
                        : MedVar::makeConst(0x2000, 8));
      MedOp StoreResult = Store;
      StoreResult.Addr = Func.Entry + 8;
      StoreResult.Inputs[0] = Func.Params[1];
      StoreResult.Inputs[1] = Call.Output;
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Func.Entry + 12;
      MedBlock Block;
      Block.Id = 0;
      Block.StartAddr = Func.Entry;
      Block.Ops = {Store, Call, StoreResult, Return};
      Func.Blocks.push_back(std::move(Block));
      const auto High = MedToHighConverter().convert(Func, Architecture);
      unsigned ParameterStores = 0, ResultStores = 0;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        if (Statement.Kind != StmtKind::Store)
          return;
        if (Statement.Addr == Store.Addr) {
          ++ParameterStores;
          const auto &Bits = Statement.StoreVal;
          ASSERT_TRUE(Bits);
          ASSERT_EQ(Bits->Kind, ExprKind::BitCast);
          ASSERT_EQ(Bits->Operands.size(), 1U);
          const auto &Parameter = Bits->Operands[0];
          ASSERT_EQ(Parameter->Kind, ExprKind::Var);
          EXPECT_EQ(Parameter->Var.Kind, MedVar::Param);
          EXPECT_EQ(Parameter->Var.Id, int(Hint.Parameters.size() - 1));
          EXPECT_EQ(Parameter->Var.StackOff,
                    Hint.Parameters.back().Location.EntryStackOffset);
          EXPECT_TRUE(equalSourceTypes(Parameter->Type, NdType::makeFloat(8)));
        } else if (Statement.Addr == StoreResult.Addr) {
          ++ResultStores;
          ASSERT_TRUE(Statement.StoreVal);
          EXPECT_EQ(Statement.StoreVal->Kind, ExprKind::Var);
          EXPECT_EQ(Statement.StoreVal->Var.Kind, MedVar::Temp);
          EXPECT_EQ(Statement.StoreVal->Var.Id, Call.Output.Id);
          EXPECT_EQ(Statement.StoreVal->Var.Size, Call.Output.Size);
        }
      });
      EXPECT_EQ(ParameterStores, 1U);
      EXPECT_EQ(ResultStores, 1U);
    }
}

TEST(SourceABI, BitCastRejectsMismatchedWidthsAndDistinguishesTargetTypes) {
  auto Bits = HighExpr::makeConst(0x80000000, 4);
  auto Float = HighExpr::makeBitCast(Bits, NdType::makeFloat(4));
  auto Integer = HighExpr::makeBitCast(Bits, NdType::makeInt(4, true));
  EXPECT_EQ(Float->Kind, ExprKind::BitCast);
  EXPECT_FALSE(Float->structuralEq(*Integer));
  EXPECT_EQ(HighExpr::makeBitCast(Bits, NdType::makeFloat(8))->Kind,
            ExprKind::Undef);
  auto RoundTrip = HighExpr::makeBitCast(Float, Bits->Type);
  EXPECT_TRUE(RoundTrip->structuralEq(*Bits));
}

TEST(SourceABI, BitCastRoundTripsKeepMachineScalarTypes) {
  for (uint16_t Bytes : {2u, 4u, 8u, 10u})
    for (bool Floating : {false, true}) {
      SCOPED_TRACE(testing::Message() << Bytes << ':' << Floating);
      const auto Type =
          Floating ? NdType::makeFloat(Bytes) : NdType::makeInt(Bytes, false);
      const auto Carrier =
          Floating ? NdType::makeInt(Bytes, false) : NdType::makeFloat(Bytes);
      MedVar Variable;
      Variable.Size = Bytes;
      auto Value = HighExpr::makeVar(Variable, Type);
      auto Bits = HighExpr::makeBitCast(Value, Carrier);
      // Use a distinct type object: IR representation equality does not
      // depend on interning or on admitting this type to a source-call ABI.
      auto Restored =
          HighExpr::makeBitCast(Bits, Floating ? NdType::makeFloat(Bytes)
                                               : NdType::makeInt(Bytes, false));
      EXPECT_EQ(Restored, Value);
      if (Floating && (Bytes == 2 || Bytes == 10))
        EXPECT_FALSE(equalSourceTypes(Type, Type));
      if (!Floating) {
        auto Signed = HighExpr::makeBitCast(Bits, NdType::makeInt(Bytes));
        EXPECT_EQ(Signed->Kind, ExprKind::BitCast);
      }
    }
}

TEST(SourceABI, BitCastRoundTripsKeepConversionsAndSourceScalarRoles) {
  MedVar Variable;
  Variable.Size = 10;
  auto Extended = HighExpr::makeVar(Variable, NdType::makeFloat(10));
  auto Rounded = HighExpr::makeUnary(NdOp::FLOAT_FLOAT2FLOAT, Extended);
  Rounded->Type = NdType::makeFloat(4);
  auto Widened = HighExpr::makeUnary(NdOp::FLOAT_FLOAT2FLOAT, Rounded);
  Widened->Type = NdType::makeFloat(10);
  auto Bits = HighExpr::makeBitCast(Widened, NdType::makeInt(10, false));
  EXPECT_EQ(HighExpr::makeBitCast(Bits, NdType::makeFloat(10)), Widened);
  EXPECT_EQ(Widened->Operands.front(), Rounded);

  for (const auto &[Bytes, Name] :
       {std::pair{uint16_t{1}, kSourceBooleanCType},
        std::pair{uint16_t{8}, kSourceAArch64Vector64CType}}) {
    auto Type = NdType::makeInt(Bytes, false);
    Type->SourceName = Name;
    Variable.Size = Bytes;
    auto Value = HighExpr::makeVar(Variable, Type);
    auto View = HighExpr::makeBitCast(Value, NdType::makeInt(Bytes));
    auto Plain = HighExpr::makeBitCast(View, NdType::makeInt(Bytes, false));
    EXPECT_EQ(Plain->Kind, ExprKind::BitCast);
  }
}

HighFunc scalarFloatFunction(Arch Architecture, uint16_t Width, bool Add,
                             bool Fused = false) {
  const unsigned InputCount = Fused ? 3 : Add ? 2 : 1;
  MedFunc Func;
  Func.Name = std::string(Architecture == Arch::X64 ? "x64_" : "a64_") +
              (Width == 4 ? "f32_" : "f64_") +
              (Fused ? "fma"
               : Add ? "add"
                     : "identity");
  auto Hint = declaration(NdType::makeFloat(Width));
  Hint.Parameters.push_back({"arg0", NdType::makeFloat(Width)});
  for (unsigned I = 1; I < InputCount; ++I)
    Hint.Parameters.push_back(
        {"arg" + std::to_string(I), NdType::makeFloat(Width)});
  Func.SourceTypeHint = Hint;
  const auto &TRI = getTargetRegInfo(Architecture);
  MedBlock Block;
  Block.Id = 0;
  std::vector<MedVar> Incoming;
  for (unsigned I = 0; I != InputCount; ++I) {
    MedVar Parameter;
    Parameter.Kind = MedVar::Reg;
    Parameter.TheArch = Architecture;
    Parameter.Id = 20 + I;
    Parameter.RegOff = TRI.FPParamRegs[I];
    Parameter.Size = Architecture == Arch::X64 ? 16 : Width;
    MedOp Marker;
    Marker.Opcode = NdOp::COPY;
    Marker.Output = Parameter;
    Marker.addInput(Parameter);
    Block.Ops.push_back(Marker);
    Incoming.push_back(Parameter);
  }
  if (Add || Fused) {
    for (unsigned I = 0; I != InputCount; ++I) {
      MedOp Slice;
      Slice.Opcode = NdOp::SUBBYTES;
      Slice.Output.Kind = MedVar::Temp;
      Slice.Output.Id = 30 + I;
      Slice.Output.Size = Width;
      Slice.addInput(Incoming[I]);
      Slice.addInput(MedVar::makeConst(0, 4));
      Block.Ops.push_back(Slice);
    }
    MedOp Sum;
    Sum.Opcode = Fused ? NdOp::FLOAT_FMA : NdOp::FLOAT_ADD;
    Sum.Output.Kind = MedVar::Temp;
    Sum.Output.Id = 36;
    Sum.Output.Size = Width;
    for (unsigned I = 0; I < InputCount; ++I)
      Sum.addInput(Block.Ops[InputCount + I].Output);
    Block.Ops.push_back(Sum);
    MedOp Widen;
    Widen.Opcode = NdOp::INT_ZEXT;
    Widen.Output.Kind = MedVar::Reg;
    Widen.Output.Id = 37;
    Widen.Output.Size = 16;
    Widen.Output.RegOff = TRI.FPReturnReg;
    Widen.addInput(Sum.Output);
    Block.Ops.push_back(Widen);
  }
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  // On x64 a generic return exposes RAX even when this declaration's result
  // is in XMM0. That unrelated integer carrier must not supply a float result.
  if (Architecture == Arch::X64) {
    MedVar RAX;
    RAX.Kind = MedVar::Reg;
    RAX.Id = 50;
    RAX.Size = 8;
    RAX.RegOff = TRI.IntReturnReg;
    Return.addInput(RAX);
  }
  Block.Ops.push_back(Return);
  Func.Blocks.push_back(Block);
  inferMedTypes(Func, Architecture);
  EXPECT_TRUE(Func.SourceTypeHint);
  auto High = MedToHighConverter().convert(Func, Architecture);
  EXPECT_TRUE(High.SourceTypeHint);
  EXPECT_EQ(High.ReturnType->Kind, NdTypeKind::Float);
  return High;
}

void executeC(const std::string &Source, bool Math = false) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  auto FoundCompiler = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(static_cast<bool>(FoundCompiler)) << "clang is required";
  const std::string Compiler = *FoundCompiler;
#endif
  llvm::SmallString<128> SourcePath, BinaryPath, ErrorPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-source-abi", "c", SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-source-abi", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-source-abi", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(SourcePath, EC);
    ASSERT_FALSE(EC) << EC.message();
    OS << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  for (llvm::StringRef Optimization : {"-O0", "-O2"}) {
    // Decompiled C reads and writes scalars through plain pointer casts and
    // is built as it documents: without strict aliasing.
    llvm::SmallVector<llvm::StringRef, 16> Arguments{Compiler,
                                                     "-std=c11",
                                                     Optimization,
                                                     "-fno-strict-aliasing",
                                                     "-Werror=return-type",
                                                     SourcePath,
                                                     "-o",
                                                     BinaryPath};
    (void)Math;
#ifndef _WIN32
    if (Math)
      Arguments.push_back("-lm");
#endif
    std::string Error;
    int Status = llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt,
                                           Redirects, 30, 0, &Error);
    auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    ASSERT_EQ(Status, 0) << Error
                         << (Errors ? (*Errors)->getBuffer().str() : "") << '\n'
                         << Source;
    llvm::SmallVector<llvm::StringRef, 1> RunArguments{BinaryPath};
    Status = llvm::sys::ExecuteAndWait(BinaryPath, RunArguments, std::nullopt,
                                       Redirects, 30, 0, &Error);
    Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    EXPECT_EQ(Status, 0) << Error
                         << (Errors ? (*Errors)->getBuffer().str() : "") << '\n'
                         << Source;
  }
}

TEST(SourceABI, NestedInitializersUseTheDeclaredAnonymousMemberType) {
  const auto Member = NdType::makeStruct({NdType::makeInt(4, false)});
  const auto Array = NdType::makeArray(Member, 2, 8);
  const auto Outer = NdType::makeStruct({Member, Array});
  ASSERT_TRUE(Outer);
  Outer->SourceName = "nested_records";
  HighFunc Function;
  Function.Name = "build_nested";
  Function.Entry = 0x1000;
  Function.ReturnType = Outer;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeRecord(Outer, {HighExpr::makeConst(11, 4),
                                               HighExpr::makeConst(22, 4),
                                               HighExpr::makeConst(33, 4)});
  ASSERT_EQ(Return.RetVal->Kind, ExprKind::Record);
  Function.Body.push_back(std::move(Return));

  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(getArchName(Target));
    CEmitterOptions Options;
    Options.TheArch = Target;
    Options.Format = BinaryFormat::ELF;
    std::string Source = R"(
typedef struct nested_records {
    struct { unsigned x; } first;
    struct { unsigned y; } rest[2];
} nested_records;
)";
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options));
    Out.flush();
    ASSERT_NO_FATAL_FAILURE(executeC(Source + R"(
int main(void) {
    nested_records result = build_nested();
    return result.first.x != 11 || result.rest[0].y != 22 ||
           result.rest[1].y != 33;
}
)"));
  }
}

TEST(SourceABI, AnonymousFieldNamesFollowTheObjectBeingRead) {
  const auto Word = NdType::makeInt(4, false);
  const auto Member = NdType::makeStruct({Word});
  Member->FieldDisplayNames = {"counter"};
  Member->FieldDisplayOffsets = Member->FieldOffsets;
  Member->FieldDisplayTypes = Member->Fields;
  const auto Outer = NdType::makeStruct({NdType::makeArray(Member, 2, 8)});
  Outer->SourceName = "record_array";
  Outer->FieldDisplayNames = {"items"};
  Outer->FieldDisplayOffsets = Outer->FieldOffsets;
  Outer->FieldDisplayTypes = Outer->Fields;

  for (Arch Target :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(Target));
    std::vector<HighFunc> Functions;
    for (const auto &Type : {Outer, Member}) {
      HighFunc Read;
      Read.Name = Type == Outer ? "read_declared" : "read_generated";
      Read.Entry = Type == Outer ? 0x1000 : 0x1100;
      Read.ReturnType = Word;
      Read.Params.push_back({"value", Type});
      MedVar Parameter;
      Parameter.Kind = MedVar::Param;
      Parameter.TheArch = Target;
      Parameter.Id = 0;
      Parameter.Size = Type->Size;
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeRecordField(
          HighExpr::makeVar(Parameter, Type), Type == Outer ? 4 : 0, 4);
      ASSERT_EQ(Return.RetVal->Kind, ExprKind::Field);
      Read.Body.push_back(std::move(Return));
      Functions.push_back(std::move(Read));
    }
    CEmitterOptions Options;
    Options.TheArch = Target;
    Options.Format = BinaryFormat::ELF;
    std::string Source = R"(
typedef struct record_array {
    struct { unsigned counter; } items[2];
} record_array;
)";
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit(Functions, Out, Options));
    Out.flush();
    ASSERT_NO_FATAL_FAILURE(executeC(
        Source +
        "int main(void) { return read_declared((record_array){.items = "
        "{{13}, {29}}}) != 29 || read_generated((" +
        typeToC(Member) + "){41}) != 41; }\n"));
  }
}

TEST(SourceABI, DistinctWordRecordsCompileAndExecuteInEitherEmissionOrder) {
  const auto Word = NdType::makeInt(8, false);
  const std::vector<TypeRef> Leaves{NdType::makePtr(NdType::makeVoid()),
                                    NdType::makeInt(8, true), Word,
                                    NdType::makePtr(Word)};
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (unsigned I = 0; I != Leaves.size(); ++I) {
    const auto Record = NdType::makeStruct({Leaves[I], Word});
    HighFunc Function;
    Function.Name = "make_record_" + std::to_string(I);
    Function.Entry = 0x1000 + I * 16;
    Function.ReturnType = Record;
    std::vector<ExprPtr> Values;
    for (unsigned J = 0; J != 2; ++J) {
      auto Type = Record->Fields[J];
      Function.Params.push_back({"value" + std::to_string(J), Type});
      MedVar Parameter;
      Parameter.Kind = MedVar::Param;
      Parameter.Id = J;
      Parameter.Size = 8;
      Parameter.TheArch = Arch::AArch64;
      Values.push_back(HighExpr::makeVar(Parameter, Type));
    }
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeRecord(Record, std::move(Values));
    Function.Body.push_back(std::move(Return));
    Functions.push_back(std::move(Function));
    // Assert the compiler's actual field type, not just the formatter's tag.
    Checks += "_Static_assert(_Generic(((" + typeToC(Record) +
              "*)0)->field_0, " + typeToC(Leaves[I]) +
              ": 1, default: 0), \"field type\");\n";
  }
  Checks += R"(
int main(void) {
    uint64_t value = UINT64_C(0xfedcba9876543210);
    for (uint64_t i = 0; i != 257; ++i) {
        if (make_record_0(&value, i).field_0 != &value) return 1;
        if (make_record_0(&value, i).field_1 != i) return 2;
        if (make_record_1(-1 - (int64_t)i, i).field_0 >= 0) return 3;
        if (make_record_1(-1 - (int64_t)i, i).field_1 != i) return 4;
        if (make_record_2(UINT64_MAX - i, i).field_0 != UINT64_MAX - i) return 5;
        if (make_record_2(UINT64_MAX - i, i).field_1 != i) return 6;
        if (*make_record_3(&value, i).field_0 != value) return 7;
        if (make_record_3(&value, i).field_1 != i) return 8;
    }
    return 0;
}
)";
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::reverse(Functions.begin(), Functions.end());
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::AArch64;
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    ASSERT_NO_FATAL_FAILURE(executeC(Source + Checks));
  }
}

TEST(SourceABI, IndirectRecordCallInitializesAllFieldsAndKeepsReturnClobbers) {
  const auto Architecture = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto Word = NdType::makeInt(8, false);
  const auto SignedWord = NdType::makeInt(8, true);
  const auto Record = NdType::makeStruct({SignedWord, SignedWord, SignedWord});
  SourceFunctionTypeHint Entry;
  Entry.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Entry.ReturnType = Word;
  Entry.Parameters = {{"value", Word}, {"output", NdType::makePtr(Word)}};
  SourceFunctionTypeHint Callee;
  Callee.ReturnType = Record;
  Callee.Parameters = {{"value", Word}};
  std::string Error;
  ASSERT_TRUE(assignDarwinScalarSourceABI(Entry, Architecture, Error));
  ASSERT_TRUE(assignDarwinFixedSourceABI(Callee, Architecture, Error));
  for (bool ReadUnspecifiedResult : {false, true}) {
    LowFunc Low;
    Low.Entry = 0x1000;
    Low.Name = "indirect_record";
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    auto Add = [&](NdOp Opcode, NdVar Output,
                   std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Addr = Low.Entry + Block.Ops.size() * 4;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Block.Ops.push_back(Op);
    };
    const auto X0 = NdVar::reg(TRI.IntReturnReg, 8);
    const auto X8 = NdVar::reg(TRI.indirectResultReg(), 8);
    const auto Buffer = NdVar::reg(a64reg::X19, 8);
    Add(NdOp::COPY, Buffer, {NdVar::reg(TRI.IntParamRegs[1], 8)});
    Add(NdOp::COPY, X8, {Buffer});
    Add(NdOp::CALL, {}, {NdVar::cst(0x2000, 8)});
    // The hidden pointer is caller-saved. Post-call stores must retain the
    // pre-call address even after this register is overwritten.
    Add(NdOp::COPY, X8, {NdVar::cst(0, 8)});
    if (!ReadUnspecifiedResult) {
      Add(NdOp::LOAD, NdVar::tmp(0, 8), {Buffer});
      Add(NdOp::INT_ADD, NdVar::tmp(1, 8), {Buffer, NdVar::cst(8, 8)});
      Add(NdOp::LOAD, NdVar::tmp(2, 8), {NdVar::tmp(1, 8)});
      Add(NdOp::INT_ADD, NdVar::tmp(3, 8), {Buffer, NdVar::cst(16, 8)});
      Add(NdOp::LOAD, NdVar::tmp(4, 8), {NdVar::tmp(3, 8)});
      Add(NdOp::INT_ADD, NdVar::tmp(5, 8),
          {NdVar::tmp(0, 8), NdVar::tmp(2, 8)});
      Add(NdOp::INT_ADD, X0, {NdVar::tmp(5, 8), NdVar::tmp(4, 8)});
    }
    Add(NdOp::RETURN, {}, {X0});
    Block.EndAddr = Low.Entry + Block.Ops.size() * 4;
    Low.Blocks.push_back(Block);
    std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, Entry},
                                                 {0x2000, Callee}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceCalleeTypeHints(&Hints);
    auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
    Med.SourceTypeHint = Entry;
    const std::map<va_t, std::string> Names{{0x2000, "make_three"}};
    recoverCallAbi(Med, Architecture, Names);
    inferMedTypes(Med, Architecture);
    MedToHighConverter HighConverter;
    HighConverter.setFuncNames(&Names);
    auto High = HighConverter.convert(Med, Architecture);
    unsigned Unknown = 0;
    walkStmts(High.Body, [&](const HighStmt &Statement) {
      forEachExpr(Statement, [&](const ExprPtr &Expression) {
        Unknown += Expression && Expression->Kind == ExprKind::Undef;
      });
    });
    if (ReadUnspecifiedResult) {
      EXPECT_GT(Unknown, 0U);
      continue;
    }
    EXPECT_EQ(Unknown, 0U);
    ASSERT_TRUE(High.SourceTypeHint);
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
    Source += "\n#include <string.h>\nstatic unsigned calls;\n" +
              typeToC(Record) + " make_three(uint64_t value) { ++calls; " +
              typeToC(Record) +
              " result; uint64_t words[] = {value, value + 7, value * 3}; "
              "memcpy(&result, words, sizeof(result)); return result; }\n";
    executeC(Source + R"(
int main(void) {
    const uint64_t inputs[] = {0, 1, 17, UINT64_MAX, UINT64_C(0x8000000000000000)};
    for (unsigned i = 0; i != 5; ++i) {
        uint64_t output[] = {101, 102, 103, 104};
        uint64_t value = inputs[i];
        unsigned before = calls;
        if (indirect_record(value, output) != value + (value + 7) + value * 3) return 1;
        if (output[0] != value || output[1] != value + 7 || output[2] != value * 3) return 2;
        if (output[3] != 104 || calls != before + 1) return 3;
    }
    return 0;
}
)");
  }
}

TEST(SourceABI, SixDoubleIndirectCallWritesEveryField) {
  const auto Architecture = Arch::AArch64;
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto Word = NdType::makeInt(8, false);
  const auto Double = NdType::makeFloat(8);
  const auto Record =
      NdType::makeStruct({Double, Double, Double, Double, Double, Double});
  SourceFunctionTypeHint Entry;
  Entry.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Entry.ReturnType = Word;
  Entry.Parameters = {{"angle", Double}, {"output", NdType::makePtr(Double)}};
  SourceFunctionTypeHint Callee;
  Callee.ReturnType = Record;
  Callee.Parameters = {{"angle", Double}};
  std::string Error;
  ASSERT_TRUE(assignDarwinScalarSourceABI(Entry, Architecture, Error)) << Error;
  ASSERT_TRUE(assignDarwinFixedSourceABI(Callee, Architecture, Error)) << Error;

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "six_double_indirect";
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  auto Add = [&](NdOp Opcode, NdVar Output,
                 std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Addr = Low.Entry + Block.Ops.size() * 4;
    Op.Output = Output;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    Block.Ops.push_back(Op);
  };
  const auto X0 = NdVar::reg(TRI.IntReturnReg, 8);
  const auto X8 = NdVar::reg(TRI.indirectResultReg(), 8);
  Add(NdOp::COPY, NdVar::reg(a64reg::X19, 8),
      {NdVar::reg(TRI.IntParamRegs[0], 8)});
  Add(NdOp::COPY, X8, {NdVar::reg(a64reg::X19, 8)});
  Add(NdOp::CALL, {}, {NdVar::cst(0x2000, 8)});
  Add(NdOp::COPY, X8, {NdVar::cst(0, 8)});
  Add(NdOp::COPY, X0, {NdVar::cst(0, 8)});
  Add(NdOp::RETURN, {}, {X0});
  Block.EndAddr = Low.Entry + Block.Ops.size() * 4;
  Low.Blocks.push_back(Block);
  std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, Entry},
                                               {0x2000, Callee}};
  LowToMedConverter Converter;
  Converter.setSourceCallHintsEnabled(true);
  Converter.setSourceCalleeTypeHints(&Hints);
  auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
  Med.SourceTypeHint = Entry;
  const std::map<va_t, std::string> Names{{0x2000, "make_six"}};
  recoverCallAbi(Med, Architecture, Names);
  inferMedTypes(Med, Architecture);
  MedToHighConverter HighConverter;
  HighConverter.setFuncNames(&Names);
  auto High = HighConverter.convert(Med, Architecture);
  unsigned Unknown = 0;
  walkStmts(High.Body, [&](const HighStmt &Statement) {
    forEachExpr(Statement, [&](const ExprPtr &Expression) {
      Unknown += Expression && Expression->Kind == ExprKind::Undef;
    });
  });
  EXPECT_EQ(Unknown, 0U);
  ASSERT_TRUE(High.SourceTypeHint);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Architecture;
  ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
  Source += "\n#include <string.h>\nstatic unsigned calls;\n" +
            typeToC(Record) + " make_six(double angle) { ++calls; " +
            typeToC(Record) +
            " result; double values[6] = {angle, angle + 1, angle + 2, "
            "angle + 3, angle + 4, angle + 5}; "
            "memcpy(&result, values, sizeof(result)); return result; }\n";
  executeC(Source + R"(
int main(void) {
    for (int i = -3; i != 4; ++i) {
        double output[7] = {-99, -99, -99, -99, -99, -99, -99};
        unsigned before = calls;
        if (six_double_indirect((double)i, output) != 0) return 1;
        for (unsigned j = 0; j != 6; ++j)
            if (output[j] != (double)i + j) return 2;
        if (output[6] != -99 || calls != before + 1) return 3;
    }
    return 0;
}
)");
}

TEST(SourceABI, PartialFPRegisterPreservationDoesNotInventArguments) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    for (bool ObserveUpper : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(ObserveUpper);
      SourceFunctionTypeHint Hint;
      Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
      Hint.ReturnType = NdType::makeFloat(8);
      Hint.Parameters = {{"integer", NdType::makeInt(8)},
                         {"floating", NdType::makeFloat(8)},
                         {"output", NdType::makePtr(NdType::makeInt(8))}};
      std::string Error;
      ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
      LowFunc Low;
      Low.Entry = 0x1200;
      Low.Name = "partial_fp";
      LowBlock Block;
      Block.Id = 0;
      Block.StartAddr = Low.Entry;
      Block.EndAddr = Low.Entry + 4;
      auto Add = [&](NdOp Opcode, NdVar Output,
                     std::initializer_list<NdVar> Inputs) {
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Addr = Low.Entry;
        Op.Output = Output;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        Block.Ops.push_back(Op);
      };
      const auto Return = NdVar::reg(TRI.FPReturnReg, 16);
      const auto Scratch = NdVar::reg(TRI.FPParamRegs[2], 16);
      Add(NdOp::FLOAT_INT2FLOAT, NdVar::tmp(0, 8),
          {NdVar::reg(Hint.Parameters[0].Location.RegisterOffset, 8)});
      Add(NdOp::SUBBYTES, NdVar::tmp(1, 8), {Scratch, NdVar::cst(8, 4)});
      Add(NdOp::CONCAT, Scratch, {NdVar::tmp(1, 8), NdVar::tmp(0, 8)});
      Add(NdOp::SUBBYTES, NdVar::tmp(2, 8), {Scratch, NdVar::cst(0, 4)});
      Add(NdOp::SUBBYTES, NdVar::tmp(3, 8), {Return, NdVar::cst(0, 4)});
      Add(NdOp::FLOAT_ADD, NdVar::tmp(4, 8),
          {NdVar::tmp(3, 8), NdVar::tmp(2, 8)});
      Add(NdOp::SUBBYTES, NdVar::tmp(5, 8), {Return, NdVar::cst(8, 4)});
      Add(NdOp::CONCAT, Return, {NdVar::tmp(5, 8), NdVar::tmp(4, 8)});
      if (ObserveUpper)
        Add(NdOp::STORE, {},
            {NdVar::reg(Hint.Parameters[2].Location.RegisterOffset, 8),
             NdVar::tmp(1, 8)});
      Add(NdOp::RETURN, {}, {NdVar::reg(TRI.IntReturnReg, 8)});
      Low.Blocks.push_back(Block);
      std::map<va_t, SourceFunctionTypeHint> Hints{{Low.Entry, Hint}};
      LowToMedConverter Converter;
      Converter.setSourceCalleeTypeHints(&Hints);
      auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
      Med.SourceTypeHint = Hint;
      inferMedTypes(Med, Architecture);
      if (ObserveUpper) {
        EXPECT_FALSE(Med.SourceTypeHint);
        continue;
      }
      EXPECT_TRUE(Med.SourceTypeHint);
      if (!Med.SourceTypeHint)
        continue;
      auto High = MedToHighConverter().convert(Med, Architecture);
      ASSERT_TRUE(High.SourceTypeHint);
      EXPECT_EQ(High.Params.size(), Hint.Parameters.size());
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
      executeC(Source + R"(
int main(void) {
    for (int64_t i = -512; i < 512; ++i) {
        int64_t output = 1234;
        double input = (double)i * 0.25;
        if (partial_fp(i, input, &output) != (double)i + input) return 1;
        if (output != 1234) return 2;
    }
    return 0;
}
)");
    }
  }
}

TEST(SourceABI, EntryByteDemandsKeepPhiEffectsAndRejectIncompleteGraphs) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    SourceFunctionTypeHint Hint;
    Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
    Hint.ReturnType = NdType::makeInt(8);
    Hint.Parameters = {{"condition", NdType::makeInt(8)},
                       {"output", NdType::makePtr(NdType::makeInt(8))}};
    std::string Error;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
    auto Variable = [&](int Id, unsigned Size,
                        uint64_t Register = kNoParamReg) {
      MedVar V;
      V.Kind = Register == kNoParamReg ? MedVar::Temp : MedVar::Reg;
      V.Id = Id;
      V.Size = Size;
      V.RegOff = Register;
      V.TheArch = Architecture;
      return V;
    };
    auto Operation = [](NdOp Opcode, MedVar Output,
                        std::initializer_list<MedVar> Inputs) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      return Op;
    };
    const auto Unknown = Variable(10, 16, TRI.FPParamRegs[2]);
    const auto Pointer =
        Variable(11, 8, Hint.Parameters[1].Location.RegisterOffset);
    const auto Condition =
        Variable(12, 8, Hint.Parameters[0].Location.RegisterOffset);
    auto Returned = Variable(30, 8, TRI.IntReturnReg);
    Returned.SSAVer = 1;
    for (unsigned Case = 0; Case < 5; ++Case) {
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.Blocks.resize(4);
      for (unsigned I = 0; I < 4; ++I) {
        Function.Blocks[I].Id = I;
        Function.Blocks[I].StartAddr = 0x1000 + I * 16;
      }
      auto &Entry = Function.Blocks[0];
      Entry.Succs = {1, 2};
      Entry.Ops = {Operation(NdOp::COPY, Unknown, {Unknown}),
                   Operation(NdOp::COPY, Pointer, {Pointer}),
                   Operation(NdOp::COPY, Condition, {Condition}),
                   Operation(NdOp::COND_BR, {},
                             {MedVar::makeConst(0x1020, 8), Condition})};
      auto &Left = Function.Blocks[1];
      Left.Preds = {0};
      Left.Succs = {3};
      Left.Ops = {Operation(NdOp::SUBBYTES, Variable(20, 8),
                            {Unknown, MedVar::makeConst(8, 4)}),
                  Operation(NdOp::CONCAT, Variable(21, 16),
                            {Variable(20, 8), MedVar::makeConst(7, 8)})};
      auto &Right = Function.Blocks[2];
      Right.Preds = {0};
      Right.Succs = {3};
      Right.Ops = {
          Operation(NdOp::CONCAT, Variable(22, 16),
                    {MedVar::makeConst(0, 8), MedVar::makeConst(9, 8)})};
      auto &Join = Function.Blocks[3];
      Join.Preds = {1, 2};
      PhiNode Phi;
      Phi.Output = Variable(23, 16);
      Phi.Args = {{1, Variable(21, 16)}, {2, Variable(22, 16)}};
      Join.Phis.push_back(Phi);
      Join.Ops = {Operation(NdOp::SUBBYTES, Returned,
                            {Phi.Output, MedVar::makeConst(0, 4)}),
                  Operation(NdOp::RETURN, {}, {Returned})};
      if (Case == 1) {
        Join.Ops.insert(
            Join.Ops.begin(),
            {Operation(NdOp::SUBBYTES, Variable(24, 8),
                       {Phi.Output, MedVar::makeConst(8, 4)}),
             Operation(NdOp::STORE, {}, {Pointer, Variable(24, 8)})});
      } else if (Case == 2) {
        Join.Phis[0].Args[1].second = Variable(99, 16);
      } else if (Case == 3) {
        Left.Ops.push_back(Left.Ops.back());
      } else if (Case == 4) {
        Join.Ops.pop_back();
      }
      const auto Blocks = Function.Blocks;
      std::vector<unsigned> Order{0, 1, 2, 3};
      do {
        Function.Blocks.clear();
        for (auto Index : Order)
          Function.Blocks.push_back(Blocks[Index]);
        const auto Observed = observedMedSourceEntryRegisters(Function, Hint);
        EXPECT_EQ(bool(Observed), Case < 2);
        if (Observed)
          EXPECT_EQ(Observed->count(Unknown.RegOff), Case == 1 ? 1U : 0U);
      } while (std::next_permutation(Order.begin(), Order.end()));
    }
  }
}

TEST(SourceABI, EntryDemandsDistinguishImplicitCallDefinitionsFromInputs) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeInt(8);
    std::string Error;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
    for (int Version : {0, 3})
      for (bool Used : {false, true}) {
        MedVar Clobbered;
        Clobbered.Kind = MedVar::Reg;
        Clobbered.Id = 10;
        Clobbered.RegOff =
            Architecture == Arch::AArch64 ? a64reg::X8 : x86reg::R10;
        Clobbered.Size = 8;
        Clobbered.SSAVer = Version;
        Clobbered.TheArch = Architecture;
        MedOp Copy;
        Copy.Opcode = NdOp::COPY;
        Copy.Output = Clobbered;
        Copy.Output.Id = 20;
        Copy.Output.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
        Copy.addInput(Used ? Clobbered : MedVar::makeConst(7, 8));
        MedOp Return;
        Return.Opcode = NdOp::RETURN;
        MedFunc Function;
        Function.Blocks.resize(1);
        Function.Blocks[0].Ops = {Copy, Return};
        Function.CallClobbers.push_back({Clobbered, 1});
        const auto Observed = observedMedSourceEntryRegisters(Function, Hint);
        EXPECT_EQ(bool(Observed), !Used);
        if (Observed)
          EXPECT_TRUE(Observed->empty());
      }
  }
}

TEST(SourceABI, EntryDemandsTraceOnlyProvenCallPreservedPrefixes) {
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeInt(8);
  std::string Error;
  ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Arch::AArch64, Error));
  MedVar Before;
  Before.Kind = MedVar::Reg;
  Before.Id = 10;
  Before.RegOff = a64reg::V(8);
  Before.Size = 16;
  Before.TheArch = Arch::AArch64;
  auto After = Before;
  After.SSAVer = 1;
  for (unsigned Offset : {0, 8}) {
    MedOp Extract;
    Extract.Opcode = NdOp::SUBBYTES;
    Extract.Output = Before;
    Extract.Output.Id = 20;
    Extract.Output.RegOff = a64reg::X0;
    Extract.Output.Size = 8;
    Extract.addInput(After);
    Extract.addInput(MedVar::makeConst(Offset, 4));
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    MedFunc Function;
    Function.Blocks.resize(1);
    Function.Blocks[0].Ops = {Extract, Return};
    Function.CallClobbers.push_back({After, 1, Before, 8});
    const auto Observed = observedMedSourceEntryRegisters(Function, Hint);
    EXPECT_EQ(bool(Observed), Offset == 0);
    if (Observed)
      EXPECT_EQ(*Observed, std::set<uint64_t>{Before.RegOff});
    Function.CallClobbers[0].PreservedInput.Size = 4;
    EXPECT_FALSE(observedMedSourceEntryRegisters(Function, Hint));
    Function.CallClobbers[0].PreservedInput = After;
    EXPECT_FALSE(observedMedSourceEntryRegisters(Function, Hint));
  }
}

TEST(SourceABI, EffectEntryDemandsDoNotCertifyUnprovenReturnBytes) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (unsigned Mutation = 0; Mutation != 4; ++Mutation) {
      SCOPED_TRACE(Mutation);
      const auto &TRI = getTargetRegInfo(Architecture);
      SourceFunctionTypeHint Hint;
      Hint.ReturnType = NdType::makeInt(8);
      std::string Error;
      ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
      MedVar Context;
      Context.Kind = MedVar::Reg;
      Context.Id = 10;
      Context.RegOff =
          Architecture == Arch::AArch64 ? a64reg::X20 : x86reg::R13;
      Context.Size = 8;
      Context.TheArch = Architecture;
      auto Unknown = Context;
      Unknown.Id = 11;
      Unknown.RegOff = TRI.IntReturnReg;
      Unknown.SSAVer = 1;
      MedOp Load;
      Load.Opcode = NdOp::LOAD;
      Load.Output = Context;
      Load.Output.Kind = MedVar::Temp;
      Load.Output.Id = 12;
      Load.addInput(Mutation == 1 ? Unknown : Context);
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      MedFunc Function;
      Function.Blocks.resize(1);
      Function.Blocks[0].Ops = {Load, Return};
      Function.CallClobbers.push_back({Unknown, 1});
      if (Mutation == 2)
        Function.CallClobbers.push_back({Context, 1});
      if (Mutation == 3)
        Function.Blocks[0].Ops.pop_back();
      EXPECT_FALSE(observedMedSourceEntryBytes(Function, Hint));
      const auto Effects = observedMedSourceEntryBytes(
          Function, Hint, SourceEntryDemand::EffectsOnly);
      if (Mutation) {
        EXPECT_FALSE(Effects);
      } else {
        ASSERT_TRUE(Effects);
        EXPECT_EQ(*Effects,
                  (std::map<uint64_t, uint64_t>{{Context.RegOff, 0xff}}));
      }
    }
}

TEST(SourceABI, IntegerPairCallsPreserveBothWordsThroughSSAAndReturns) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto &TRI = getTargetRegInfo(Architecture);
    SourceFunctionTypeHint Pair;
    Pair.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
    Pair.ReturnType = NdType::makeInt(16, false);
    std::string Diagnostic;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Pair, Architecture, Diagnostic));
    std::map<va_t, SourceFunctionTypeHint> Hints{{0x1100, Pair}};
    auto Scalar = Pair;
    Scalar.ReturnType = NdType::makeInt(8, false);
    ASSERT_TRUE(assignDarwinScalarSourceABI(Scalar, Architecture, Diagnostic));
    Hints[0x1150] = Scalar;
    std::vector<HighFunc> Functions;
    auto Operation = [](NdOp Opcode, NdVar Output,
                        std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Addr = 0x1200;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      return Op;
    };
    for (unsigned Mode = 0; Mode != 5; ++Mode) {
      LowFunc Low;
      Low.Entry = 0x1200;
      Low.Name = "pair_mode_" + std::to_string(Mode);
      LowBlock Block;
      Block.Id = 0;
      Block.StartAddr = Low.Entry;
      Block.EndAddr = 0x1220;
      Block.Ops.push_back(Operation(NdOp::CALL, NdVar::reg(TRI.IntReturnReg, 8),
                                    {NdVar::cst(0x1100, 8)}));
      auto Entry = Pair;
      if (Mode == 1) {
        Entry.ReturnType = NdType::makeInt(8, false);
        ASSERT_TRUE(
            assignDarwinScalarSourceABI(Entry, Architecture, Diagnostic));
        Block.Ops.push_back(Operation(NdOp::COPY,
                                      NdVar::reg(TRI.IntReturnReg, 8),
                                      {NdVar::reg(TRI.IntReturnRegs[1], 8)}));
      } else if (Mode == 2) {
        Block.Ops.push_back(Operation(NdOp::COPY,
                                      NdVar::reg(TRI.IntReturnRegs[1], 8),
                                      {NdVar::cst(0x123456789abcdef0ULL, 8)}));
      } else if (Mode == 3) {
        // A later scalar call still destroys the second word. The source
        // declaration of the earlier call cannot make that clobber disappear.
        Block.Ops.push_back(Operation(NdOp::CALL,
                                      NdVar::reg(TRI.IntReturnReg, 8),
                                      {NdVar::cst(0x1150, 8)}));
      }
      Block.Ops.push_back(Operation(NdOp::RETURN, {}, {}));
      Low.Blocks.push_back(Block);
      if (Mode == 4) {
        Low.Blocks.resize(4);
        Low.Blocks[0].Ops.back() =
            Operation(NdOp::COND_BR, {},
                      {NdVar::cst(0x1400, 8), NdVar::reg(TRI.IntReturnReg, 1)});
        Low.Blocks[0].Succs = {1, 2};
        for (unsigned I = 1; I != 4; ++I) {
          auto &B = Low.Blocks[I];
          B.Id = I;
          B.StartAddr = 0x1200 + I * 0x100;
          B.EndAddr = B.StartAddr + 0x10;
          if (I != 3) {
            B.Preds = {0};
            B.Succs = {3};
            if (I == 2)
              B.Ops.push_back(Operation(NdOp::COPY,
                                        NdVar::reg(TRI.IntReturnRegs[1], 8),
                                        {NdVar::cst(17, 8)}));
            B.Ops.push_back(
                Operation(NdOp::BRANCH, {}, {NdVar::cst(0x1500, 8)}));
          } else {
            B.Preds = {1, 2};
            B.Ops.push_back(Operation(NdOp::RETURN, {}, {}));
          }
        }
      }
      Hints[Low.Entry] = Entry;
      LowToMedConverter Converter;
      Converter.setSourceCallHintsEnabled(true);
      Converter.setSourceCalleeTypeHints(&Hints);
      auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
      recoverCallAbi(Med, Architecture, {});
      Med.SourceTypeHint = Entry;
      inferMedTypes(Med, Architecture);
      auto High = MedToHighConverter().convert(Med, Architecture);
      EXPECT_TRUE(Med.MultiReturn.empty());
      if (Mode == 3) {
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        CEmitterOptions Options;
        Options.TheArch = Architecture;
        ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
        EXPECT_EQ(Source.find("caller-saved register clobbered"),
                  std::string::npos)
            << Source;
      } else {
        Functions.push_back(std::move(High));
      }
    }
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    EXPECT_EQ(Source.find("caller-saved register clobbered"), std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("bad source call"), std::string::npos) << Source;
    Source += R"(
static uint64_t low_word, high_word;
static unsigned calls;
unsigned __int128 sub_1100(void) {
  ++calls;
  return ((unsigned __int128)high_word << 64) | low_word;
}
int main(void) {
  for (unsigned i = 0; i != 4096; ++i) {
    low_word = UINT64_C(0x9e3779b97f4a7c15) * i;
    high_word = UINT64_C(0xfedcba9876543210) ^ ~low_word;
    unsigned __int128 expected = ((unsigned __int128)high_word << 64) | low_word;
    calls = 0;
    if (pair_mode_0() != expected || calls != 1) return 1;
    if (pair_mode_1() != high_word || calls != 2) return 2;
    expected = ((unsigned __int128)UINT64_C(0x123456789abcdef0) << 64) | low_word;
    if (pair_mode_2() != expected || calls != 3) return 3;
    expected = ((unsigned __int128)((uint8_t)low_word ? 17 : high_word) << 64) | low_word;
    if (pair_mode_4() != expected || calls != 4) return 4;
  }
  return 0;
}
)";
    ASSERT_NO_FATAL_FAILURE(executeC(Source));
  }
}

TEST(SourceABI, NarrowReturnKeepsEarlierWholeRegisterCopiesIntact) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(Architecture));
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Word = NdVar::reg(TRI.IntReturnReg, 8);
    const auto Saved = NdVar::reg(
        Architecture == Arch::AArch64 ? a64reg::X19 : x86reg::RBX, 8);
    SourceFunctionTypeHint Narrow, Provider;
    Narrow.ReturnType = NdType::makeInt(1, false);
    Provider.ReturnType = NdType::makePtr();
    std::string Error;
    ASSERT_TRUE(assignDarwinScalarSourceABI(Narrow, Architecture, Error));
    ASSERT_TRUE(assignDarwinScalarSourceABI(Provider, Architecture, Error));
    LowFunc Low;
    Low.Entry = 0x1200;
    LowBlock B;
    B.Id = 0;
    B.StartAddr = Low.Entry;
    const auto Append = [&](NdOp Opcode, NdVar Output,
                            std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Addr = B.StartAddr + 4 * B.Ops.size();
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      B.Ops.push_back(std::move(Op));
    };
    Append(NdOp::CALL, Word, {NdVar::cst(0x2000, 8)});
    Append(NdOp::COPY, Saved, {Word});
    Append(NdOp::STORE, {}, {NdVar::cst(0x4000, 8), Saved});
    Append(NdOp::CALL, Word, {NdVar::cst(0x2100, 8)});
    Append(NdOp::COPY, Saved, {Word});
    Append(NdOp::COPY, Word, {Saved});
    Append(NdOp::RETURN, {}, {Word});
    B.EndAddr = B.Ops.back().Addr + 4;
    Low.Blocks.push_back(std::move(B));
    std::map<va_t, SourceFunctionTypeHint> Hints{
        {Low.Entry, Narrow}, {0x2000, Provider}, {0x2100, Narrow}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceCalleeTypeHints(&Hints);
    auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);

    const MedOp *Pointer = nullptr, *Store = nullptr;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode == NdOp::CALL && Op.Addr == Low.Entry)
          Pointer = &Op;
        if (Op.Opcode == NdOp::STORE)
          Store = &Op;
      }
    ASSERT_NE(Pointer, nullptr);
    ASSERT_NE(Store, nullptr);
    ASSERT_EQ(Store->NumInputs, 2u);
    EXPECT_EQ(Store->Inputs[1].Size, 8u);
    EXPECT_EQ(Store->Inputs[1], Pointer->Output);
  }
}

TEST(SourceABI, NarrowDarwinReturnsPreserveWordReadsWithoutInventingHighBits) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    const auto ReturnReg = getTargetRegInfo(Architecture).IntReturnReg;
    const auto SavedReg =
        Architecture == Arch::AArch64 ? a64reg::X19 : x86reg::RBX;
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (const uint16_t Bytes : {1, 2, 4}) {
      for (const bool Signed : {false, true}) {
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(Signed);
        const uint16_t KnownBytes = Architecture == Arch::AArch64 ? 4 : Bytes;
        SourceFunctionTypeHint Callee;
        Callee.ReturnType = NdType::makeInt(Bytes, Signed);
        std::string Error;
        ASSERT_TRUE(assignDarwinScalarSourceABI(Callee, Architecture, Error));
        std::map<va_t, SourceFunctionTypeHint> Hints{{0x1100, Callee}};
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        std::vector<HighFunc> Functions;
        for (const uint16_t ReadBytes : {4, 8, 12, 16}) {
          LowFunc Low;
          Low.Entry = 0x1200;
          Low.Name = "narrow_read_" + std::to_string(ReadBytes);
          LowBlock Block;
          Block.Id = 0;
          Block.StartAddr = 0x1200;
          Block.EndAddr = 0x1208;
          LowOp Call;
          Call.Addr = 0x1200;
          Call.Opcode = NdOp::CALL;
          Call.Output = NdVar::reg(ReturnReg, 8);
          Call.addInput(NdVar::cst(0x1100, 8));
          LowOp Return;
          Return.Addr = 0x1204;
          Return.Opcode = NdOp::RETURN;
          Block.Ops = {Call};
          if (ReadBytes == 8) {
            // A full-register move preserves the known low word even though
            // the call's upper word is not part of the declared result.
            LowOp Copy;
            Copy.Addr = 0x1204;
            Copy.Opcode = NdOp::COPY;
            Copy.Output = NdVar::reg(SavedReg, 8);
            Copy.addInput(NdVar::reg(ReturnReg, 8));
            Block.Ops.push_back(Copy);
            Copy.Output = NdVar::reg(ReturnReg, 8);
            Copy.NumInputs = 0;
            Copy.addInput(NdVar::reg(SavedReg, 8));
            Block.Ops.push_back(Copy);
            Return.addInput(NdVar::reg(ReturnReg, KnownBytes));
          } else {
            Return.addInput(
                NdVar::reg(ReturnReg, ReadBytes == 16 ? 8 : KnownBytes));
          }
          Block.Ops.push_back(Return);
          Low.Blocks.push_back(Block);
          if (ReadBytes == 12) {
            // Merge a full saved register, then move it into the ABI result.
            // The return's low lane must reach back through that copy and
            // merge; its unused upper bits must not poison the source body.
            Low.Blocks.clear();
            Low.Blocks.resize(4);
            for (int I = 0; I < 4; ++I) {
              auto &B = Low.Blocks[I];
              B.Id = I;
              B.StartAddr = 0x1200 + I * 0x100;
              B.EndAddr = B.StartAddr + 0x20;
            }
            LowOp Branch;
            Branch.Opcode = NdOp::COND_BR;
            Branch.Addr = 0x1204;
            Branch.addInput(NdVar::cst(0x1400, 8));
            Branch.addInput(NdVar::reg(ReturnReg, 1));
            Low.Blocks[0].Ops = {Call, Branch};
            Low.Blocks[0].Succs = {1, 2};
            for (int I = 1; I <= 2; ++I) {
              auto &B = Low.Blocks[I];
              B.Preds = {0};
              B.Succs = {3};
              LowOp Copy;
              Copy.Opcode = NdOp::COPY;
              Copy.Addr = B.StartAddr;
              Copy.Output = NdVar::reg(SavedReg, 8);
              Copy.addInput(I == 1 ? NdVar::reg(ReturnReg, 8)
                                   : NdVar::cst(1, 8));
              LowOp Jump;
              Jump.Opcode = NdOp::BRANCH;
              Jump.Addr = B.StartAddr + 4;
              Jump.addInput(NdVar::cst(0x1500, 8));
              B.Ops = {Copy, Jump};
            }
            LowOp Copy;
            Copy.Opcode = NdOp::COPY;
            Copy.Addr = 0x1500;
            Copy.Output = NdVar::reg(ReturnReg, 8);
            Copy.addInput(NdVar::reg(SavedReg, 8));
            Return.Addr = 0x1504;
            Low.Blocks[3].Preds = {1, 2};
            Low.Blocks[3].Ops = {Copy, Return};
          }
          SourceFunctionTypeHint Entry;
          Entry.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
          Entry.ReturnType =
              NdType::makeInt(ReadBytes == 16 ? 8 : KnownBytes,
                              Architecture == Arch::X64 && Signed);
          ASSERT_TRUE(assignDarwinScalarSourceABI(Entry, Architecture, Error));
          Hints[Low.Entry] = Entry;
          LowToMedConverter Converter;
          Converter.setSourceCallHintsEnabled(true);
          Converter.setSourceCalleeTypeHints(&Hints);
          auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
          recoverCallAbi(Med, Architecture, {{0x1100, "narrow_result"}});
          Med.SourceTypeHint = Entry;
          inferMedTypes(Med, Architecture);
          auto High = MedToHighConverter().convert(Med, Architecture);
          if (ReadBytes == 16) {
            std::string Unproven;
            llvm::raw_string_ostream UnprovenOS(Unproven);
            CEmitterOptions Options;
            Options.TheArch = Architecture;
            ASSERT_TRUE(HighCEmitter().emit({High}, UnprovenOS, Options));
            EXPECT_EQ(Unproven.find("caller-saved register clobbered"),
                      std::string::npos)
                << Unproven;
          } else {
            Functions.push_back(std::move(High));
          }
        }
        CEmitterOptions Options;
        Options.TheArch = Architecture;
        ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
        OS.flush();
        EXPECT_EQ(Source.find("caller-saved register clobbered"),
                  std::string::npos)
            << Source;
        const std::string Type = std::string(Signed ? "int" : "uint") +
                                 std::to_string(Bytes * 8) + "_t";
        Source += "\nstatic uint32_t input;\n" + Type +
                  " sub_1100(void) { return (" + Type + ")input; }\n";
        Source += "int main(void) {\n"
                  "const uint32_t edges[] = {0x7fffffffU, 0x80000000U, "
                  "0xfffffffeU, 0xffffffffU};\n"
                  "for (unsigned round = 0; round != 65540; ++round) {\n"
                  "input = round < 65536 ? round : edges[round - 65536];\n"
                  "uint32_t expected = (uint32_t)(" +
                  Type +
                  ")input;\n"
                  "if ((uint32_t)narrow_read_4() != expected) return 1;\n"
                  "if ((uint32_t)narrow_read_8() != expected) return 2;\n"
                  "if ((uint32_t)narrow_read_12() != "
                  "((uint8_t)input ? 1U : expected)) return 3;\n"
                  "}\nreturn 0;\n}\n";
        ASSERT_NO_FATAL_FAILURE(executeC(Source));
      }
    }
  }
}

TEST(SourceABI, NarrowParameterCallArgumentsKeepDeclaredWidths) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    for (uint16_t Bytes : {1, 2}) {
      for (bool Signed : {false, true}) {
        SourceFunctionTypeHint Hint;
        Hint.ReturnType = NdType::makeInt(8, true);
        Hint.Parameters = {{"value", NdType::makeInt(Bytes, Signed)}};
        std::string Error;
        ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
        LowFunc Low;
        Low.Entry = 0x1200;
        Low.Name = "forward_narrow";
        LowBlock Block;
        Block.Id = 0;
        Block.StartAddr = Low.Entry;
        Block.EndAddr = Low.Entry + 8;
        LowOp Call;
        Call.Opcode = NdOp::CALL;
        Call.Addr = Low.Entry;
        Call.addInput(NdVar::cst(0x1100, 8));
        Block.Ops.push_back(Call);
        LowOp Return;
        Return.Opcode = NdOp::RETURN;
        Return.Addr = Low.Entry + 4;
        Return.addInput(
            NdVar::reg(getTargetRegInfo(Architecture).IntReturnReg, 8));
        Block.Ops.push_back(Return);
        Low.Blocks.push_back(Block);
        std::map<va_t, SourceFunctionTypeHint> Hints{{0x1100, Hint},
                                                     {Low.Entry, Hint}};
        LowToMedConverter Converter;
        Converter.setSourceCallHintsEnabled(true);
        Converter.setSourceCalleeTypeHints(&Hints);
        auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
        recoverCallAbi(Med, Architecture, {});
        Med.SourceTypeHint = Hint;
        inferMedTypes(Med, Architecture);
        const auto High = MedToHighConverter().convert(Med, Architecture);
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        CEmitterOptions Options;
        Options.TheArch = Architecture;
        ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
        ASSERT_EQ(Source.find("bad source call"), std::string::npos) << Source;
        const auto Type = std::string(Signed ? "int" : "uint") +
                          std::to_string(Bytes * 8) + "_t";
        Source += "\nstatic unsigned calls;\nint64_t sub_1100(" + Type +
                  " value) { ++calls; return (int64_t)value - 17; }\n"
                  "int main(void) { for (uint32_t i=0;i!=65536;++i) {\n" +
                  Type + " value=(" + Type +
                  ")i;\n"
                  "if (forward_narrow(value) != (int64_t)value-17 || "
                  "calls != i+1) return 1; } return 0; }\n";
        ASSERT_NO_FATAL_FAILURE(executeC(Source));
      }
    }
  }
}

TEST(SourceABI, NarrowParametersPreserveKnownBytesThroughWideCopies) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Argument = NdVar::reg(TRI.IntParamRegs[0], 8);
    const auto Saved = NdVar::reg(TRI.CalleeSaveRegs.front(), 8);
    for (const uint16_t Bytes : {1, 2, 4}) {
      for (const bool Signed : {false, true}) {
        std::vector<HighFunc> Functions;
        for (unsigned Mode = 0; Mode != 5; ++Mode) {
          LowFunc Low;
          Low.Entry = 0x1200;
          Low.Name = "saved_parameter_" + std::to_string(Mode);
          LowBlock Block;
          Block.Id = 0;
          Block.StartAddr = 0x1200;
          Block.EndAddr = 0x1220;
          LowOp Save;
          Save.Opcode = NdOp::COPY;
          Save.Addr = 0x1200;
          Save.Output = Saved;
          Save.addInput(Argument);
          Block.Ops.push_back(Save);
          if (Mode != 0) {
            LowOp Call;
            Call.Opcode = NdOp::CALL;
            Call.Addr = 0x1204;
            Call.addInput(NdVar::cst(0x1100, 8));
            Block.Ops.push_back(Call);
          }
          LowOp Slice;
          Slice.Opcode = NdOp::SUBBYTES;
          Slice.Addr = 0x1208;
          Slice.Output = NdVar::reg(TRI.IntReturnReg, Mode == 4 ? 8 : 4);
          Slice.addInput(Mode == 2 ? Argument : Saved);
          Slice.addInput(NdVar::cst(Mode == 3 ? 4 : 0, 4));
          Block.Ops.push_back(Slice);
          LowOp Return;
          Return.Opcode = NdOp::RETURN;
          Return.Addr = 0x120c;
          Return.addInput(NdVar::reg(TRI.IntReturnReg, Mode == 4   ? 8
                                                       : Mode == 3 ? 1
                                                                   : 4));
          Block.Ops.push_back(Return);
          Low.Blocks.push_back(Block);
          SourceFunctionTypeHint Entry, Callee;
          Entry.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
          Entry.ReturnType = NdType::makeInt(Mode == 4   ? 8
                                             : Mode == 3 ? 1
                                                         : 4,
                                             Signed);
          Entry.Parameters = {{"value", NdType::makeInt(Bytes, Signed)}};
          Callee.ReturnType = NdType::makeVoid();
          std::string Error;
          ASSERT_TRUE(assignDarwinScalarSourceABI(Entry, Architecture, Error));
          ASSERT_TRUE(assignDarwinScalarSourceABI(Callee, Architecture, Error));
          std::map<va_t, SourceFunctionTypeHint> Hints{{0x1100, Callee},
                                                       {Low.Entry, Entry}};
          LowToMedConverter Converter;
          Converter.setSourceCallHintsEnabled(true);
          Converter.setSourceCalleeTypeHints(&Hints);
          auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
          recoverCallAbi(Med, Architecture, {});
          Med.SourceTypeHint = Entry;
          inferMedTypes(Med, Architecture);
          auto High = MedToHighConverter().convert(Med, Architecture);
          if (Mode < 2) {
            Functions.push_back(std::move(High));
          } else {
            std::string Source;
            llvm::raw_string_ostream OS(Source);
            CEmitterOptions Options;
            Options.TheArch = Architecture;
            ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
            EXPECT_TRUE(Source.find("no recovered semantics") !=
                            std::string::npos ||
                        Source.find("incoming register has no definition") !=
                            std::string::npos ||
                        Source.find("no recovered result") != std::string::npos)
                << Source;
            EXPECT_EQ(Source.find("unknown register"), std::string::npos)
                << Source;
            EXPECT_EQ(Source.find("unknown value"), std::string::npos)
                << Source;
            EXPECT_EQ(Source.find("unknown return value"), std::string::npos)
                << Source;
          }
        }
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        CEmitterOptions Options;
        Options.TheArch = Architecture;
        ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
        EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
        const auto Type = std::string(Signed ? "int" : "uint") +
                          std::to_string(Bytes * 8) + "_t";
        Source +=
            "\nstatic unsigned calls;\n"
            "void sub_1100(void) { ++calls; }\n"
            "int main(void) {\n"
            "for (uint32_t i = 0; i != 65536; ++i) {\n" +
            Type + " value = (" + Type +
            ")(i * UINT32_C(65537));\n"
            "if (saved_parameter_0(value) != value || calls != i) return 1;\n"
            "if (saved_parameter_1(value) != value || calls != i + 1) return "
            "2;\n"
            "}\nreturn 0;\n}\n";
        ASSERT_NO_FATAL_FAILURE(executeC(Source));
      }
    }
  }
}

TEST(SourceABI, PhysicalStoresPreserveUnknownParameterCarrierBytes) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64})
    for (const uint16_t ParameterBytes : {1, 2, 4, 8})
      for (const bool Signed : {false, true})
        for (const bool Saved : {false, true})
          for (const uint16_t StoreBytes : {1, 4, 8}) {
            SCOPED_TRACE(static_cast<unsigned>(Architecture));
            SCOPED_TRACE(ParameterBytes);
            SCOPED_TRACE(Signed);
            SCOPED_TRACE(Saved);
            SCOPED_TRACE(StoreBytes);
            const auto &TRI = getTargetRegInfo(Architecture);
            LowFunc Low;
            Low.Entry = 0x1200;
            Low.Name = "store_parameter";
            LowBlock Block;
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 12;
            uint64_t ValueRegister = TRI.IntParamRegs[0];
            if (Saved) {
              LowOp Copy;
              Copy.Opcode = NdOp::COPY;
              Copy.Addr = Low.Entry;
              Copy.Output = NdVar::reg(TRI.CalleeSaveRegs.front(), 8);
              Copy.addInput(NdVar::reg(ValueRegister, 8));
              Block.Ops.push_back(Copy);
              ValueRegister = Copy.Output.Offset;
            }
            LowOp Store;
            Store.Opcode = NdOp::STORE;
            Store.Addr = Low.Entry + 4;
            Store.addInput(NdVar::reg(TRI.IntParamRegs[1], 8));
            Store.addInput(NdVar::reg(ValueRegister, StoreBytes));
            Block.Ops.push_back(Store);
            LowOp Return;
            Return.Opcode = NdOp::RETURN;
            Return.Addr = Low.Entry + 8;
            Block.Ops.push_back(Return);
            Low.Blocks.push_back(Block);
            SourceFunctionTypeHint Hint;
            Hint.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
            Hint.ReturnType = NdType::makeVoid();
            Hint.Parameters = {
                {"value", NdType::makeInt(ParameterBytes, Signed)},
                {"destination", NdType::makePtr(NdType::makeInt(StoreBytes))}};
            std::string Error;
            ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
            LowToMedConverter Converter;
            auto Med =
                Converter.convert(Low, Architecture, BinaryFormat::MachO);
            recoverCallAbi(Med, Architecture, {});
            Med.SourceTypeHint = Hint;
            inferMedTypes(Med, Architecture);
            ASSERT_TRUE(Med.SourceTypeHint);
            const auto High = MedToHighConverter().convert(Med, Architecture);
            unsigned Stores = 0;
            bool Unknown = false;
            auto ContainsUnknown = [&](auto &&Self, const ExprPtr &E) -> bool {
              if (!E)
                return false;
              if (E->Kind == ExprKind::Undef)
                return true;
              return std::any_of(
                  E->Operands.begin(), E->Operands.end(),
                  [&](const auto &Input) { return Self(Self, Input); });
            };
            walkStmts(High.Body, [&](const HighStmt &Statement) {
              if (Statement.Kind != StmtKind::Store)
                return;
              ++Stores;
              ASSERT_TRUE(Statement.StoreVal && Statement.StoreVal->Type);
              EXPECT_EQ(Statement.StoreVal->Type->Size, StoreBytes);
              Unknown |= ContainsUnknown(ContainsUnknown, Statement.StoreVal);
            });
            EXPECT_EQ(Stores, 1U);
            EXPECT_EQ(Unknown,
                      StoreBytes > std::max<uint16_t>(4, ParameterBytes));
          }
}

TEST(SourceABI, PhysicalParameterReadsKeepUnknownBytesAcrossPhiEdges) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64})
    for (const bool Floating : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Floating);
      SourceFunctionTypeHint Hint;
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters = {{"value", Floating ? NdType::makeFloat(4)
                                            : NdType::makeInt(4, false)},
                         {"condition", NdType::makeInt(8, false)},
                         {"destination", NdType::makePtr(NdType::makeInt(8))}};
      std::string Error;
      ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
      auto Parameter = [&](unsigned Index) {
        MedVar V;
        V.Kind = MedVar::Param;
        V.Id = Index;
        V.Size = 8;
        V.RegOff = Hint.Parameters[Index].Location.RegisterOffset;
        V.TheArch = Architecture;
        return V;
      };
      auto Operation = [](NdOp Opcode, MedVar Output,
                          std::initializer_list<MedVar> Inputs) {
        MedOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        return Op;
      };
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.SourceTypeHint = Hint;
      Function.SourceParametersBound = true;
      for (unsigned I = 0; I != 3; ++I) {
        Function.Params.push_back(Parameter(I));
        Function.TypedParams.push_back(
            {Hint.Parameters[I].Name, Hint.Parameters[I].Type});
      }
      Function.Blocks.resize(4);
      for (unsigned I = 0; I != 4; ++I) {
        Function.Blocks[I].Id = I;
        Function.Blocks[I].StartAddr = 0x1000 + I * 16;
      }
      Function.Blocks[0].Succs = {1, 2};
      Function.Blocks[0].Ops = {Operation(
          NdOp::COND_BR, {}, {MedVar::makeConst(0x1020, 8), Parameter(1)})};
      for (unsigned I : {1, 2}) {
        Function.Blocks[I].Preds = {0};
        Function.Blocks[I].Succs = {3};
        Function.Blocks[I].Ops = {
            Operation(NdOp::BRANCH, {}, {MedVar::makeConst(0x1030, 8)})};
      }
      PhiNode Phi;
      Phi.Output.Kind = MedVar::Temp;
      Phi.Output.Id = 10;
      Phi.Output.Size = 8;
      Phi.Args = {{1, Parameter(0)}, {2, MedVar::makeConst(42, 8)}};
      auto &Join = Function.Blocks[3];
      Join.Preds = {1, 2};
      Join.Phis = {Phi};
      Join.Ops = {Operation(NdOp::STORE, {}, {Parameter(2), Phi.Output}),
                  Operation(NdOp::RETURN, {}, {})};
      const auto High = MedToHighConverter().convert(Function, Architecture);
      unsigned PhiCopies = 0, UnknownEdges = 0;
      // A small return tail may be copied to each jump into it; count each
      // distinct store once.
      std::set<std::string> Stores;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        if (Statement.Kind == StmtKind::Store) {
          ASSERT_TRUE(Statement.StoreAddr && Statement.StoreVal &&
                      Statement.StoreVal->Type);
          Stores.insert(Statement.StoreAddr->str() + " = " +
                        Statement.StoreVal->str());
          EXPECT_EQ(Statement.StoreVal->Type->Size, 8U);
        }
        if (!Statement.IsPhiCopy)
          return;
        ++PhiCopies;
        EXPECT_TRUE(Statement.Val && Statement.Val->Type &&
                    Statement.Val->Type->Size == 8);
        auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
          if (!E)
            return;
          if (E->Kind == ExprKind::Undef)
            ++UnknownEdges;
          for (const auto &Input : E->Operands)
            Self(Self, Input);
        };
        Visit(Visit, Statement.Val);
      });
      EXPECT_EQ(PhiCopies, 2U);
      EXPECT_EQ(Stores.size(), 1U);
      EXPECT_GT(UnknownEdges, 0U);
    }
}

TEST(SourceABI, OnlyUnobservedParameterPhiCarrierBytesCanBeDiscarded) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64})
    for (const bool FullWidthRead : {false, true}) {
      constexpr bool Floating = false;
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(FullWidthRead);
      SourceFunctionTypeHint Hint;
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters = {{"value", Floating ? NdType::makeFloat(4)
                                            : NdType::makeInt(4, false)},
                         {"condition", NdType::makeInt(8, false)},
                         {"destination", NdType::makePtr(NdType::makeInt(8))}};
      std::string Error;
      ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Architecture, Error));
      auto Parameter = [&](unsigned Index) {
        MedVar V;
        V.Kind = MedVar::Param;
        V.Id = Index;
        V.Size = 8;
        V.RegOff = Hint.Parameters[Index].Location.RegisterOffset;
        V.TheArch = Architecture;
        return V;
      };
      auto Operation = [](NdOp Opcode, MedVar Output,
                          std::initializer_list<MedVar> Inputs) {
        MedOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        return Op;
      };
      MedFunc Function;
      Function.Entry = 0x1000;
      Function.SourceTypeHint = Hint;
      Function.SourceParametersBound = true;
      for (unsigned I = 0; I != 3; ++I) {
        Function.Params.push_back(Parameter(I));
        Function.TypedParams.push_back(
            {Hint.Parameters[I].Name, Hint.Parameters[I].Type});
      }
      Function.Blocks.resize(4);
      for (unsigned I = 0; I != 4; ++I) {
        Function.Blocks[I].Id = I;
        Function.Blocks[I].StartAddr = 0x1000 + I * 16;
      }
      Function.Blocks[0].Succs = {1, 2};
      Function.Blocks[0].Ops = {Operation(
          NdOp::COND_BR, {}, {MedVar::makeConst(0x1020, 8), Parameter(1)})};
      for (unsigned I : {1, 2}) {
        Function.Blocks[I].Preds = {0};
        Function.Blocks[I].Succs = {3};
        Function.Blocks[I].Ops = {
            Operation(NdOp::BRANCH, {}, {MedVar::makeConst(0x1030, 8)})};
      }
      PhiNode Phi;
      Phi.Output.Kind = MedVar::Temp;
      Phi.Output.Id = 10;
      Phi.Output.Size = 8;
      Phi.Args = {{1, Parameter(0)}, {2, Parameter(0)}};
      auto &Join = Function.Blocks[3];
      Join.Preds = {1, 2};
      Join.Phis = {Phi};
      MedVar Low = Phi.Output;
      Low.Id = 11;
      Low.Size = 4;
      Join.Ops = {
          Operation(NdOp::SUBBYTES, Low, {Phi.Output, MedVar::makeConst(0, 4)}),
          Operation(NdOp::STORE, {}, {Parameter(2), Low})};
      if (FullWidthRead)
        Join.Ops.push_back(
            Operation(NdOp::STORE, {}, {Parameter(2), Phi.Output}));
      Join.Ops.push_back(Operation(NdOp::RETURN, {}, {}));
      auto High = MedToHighConverter().convert(Function, Architecture);
      narrowSourceConcatLocals(High);
      unsigned NarrowCopies = 0, FullCopies = 0, UnknownEdges = 0;
      unsigned NarrowUnknownEdges = 0;
      // The two edges carry the same parameter, so their copies may be one
      // after the join, and a small return tail may be copied to each jump
      // into it; count each distinct store once.
      std::set<std::string> Stores, FullStores;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        if (Statement.Kind == StmtKind::Store) {
          ASSERT_TRUE(Statement.StoreAddr && Statement.StoreVal &&
                      Statement.StoreVal->Type);
          const std::string Text =
              Statement.StoreAddr->str() + " = " + Statement.StoreVal->str();
          Stores.insert(Text);
          if (Statement.StoreVal->Type->Size == 8U)
            FullStores.insert(Text);
          EXPECT_TRUE(Statement.StoreVal->Type->Size == 4U ||
                      (FullWidthRead && Statement.StoreVal->Type->Size == 8U));
        }
        if (!Statement.IsPhiCopy)
          return;
        ASSERT_TRUE(Statement.Val && Statement.Val->Type);
        const auto Bytes = Statement.Val->Type->Size;
        EXPECT_TRUE(Bytes == 4U || (FullWidthRead && Bytes == 8U));
        NarrowCopies += Bytes == 4U;
        FullCopies += Bytes == 8U;
        auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
          if (!E)
            return;
          if (E->Kind == ExprKind::Undef) {
            ++UnknownEdges;
            NarrowUnknownEdges += Bytes == 4U;
          }
          for (const auto &Input : E->Operands)
            Self(Self, Input);
        };
        Visit(Visit, Statement.Val);
      });
      // A full-width use retains its original copies, each with the unknown
      // suffix, while the low store has independent narrow copies that never
      // observe it.
      EXPECT_GE(NarrowCopies, 1U);
      EXPECT_EQ(NarrowUnknownEdges, 0U);
      EXPECT_EQ(FullCopies > 0, FullWidthRead);
      EXPECT_EQ(UnknownEdges, FullCopies);
      EXPECT_EQ(Stores.size(), FullWidthRead ? 2U : 1U);
      EXPECT_EQ(FullStores.size(), FullWidthRead ? 1U : 0U);
    }
}

TEST(SourceABI, UnsupportedArithmeticNeverManufacturesAZeroResult) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64})
    for (unsigned Mutation = 0; Mutation < 4; ++Mutation) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Mutation);
      MedFunc M;
      M.Name = "unknown_arithmetic";
      M.ReturnType = NdType::makeInt(8, false);
      MedOp Arithmetic;
      Arithmetic.Opcode = Mutation == 0 ? NdOp::EXTRACT : NdOp::FLOAT_FMA;
      Arithmetic.Output.Kind = MedVar::Reg;
      Arithmetic.Output.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
      Arithmetic.Output.Id = 30;
      Arithmetic.Output.Size = Mutation == 2 ? 2 : 8;
      Arithmetic.Output.SSAVer = 1;
      // A minimum of 16-byte operands has no C float type to compute in.
      const uint16_t Width = Mutation == 0 ? 16 : 8;
      Arithmetic.addInput(MedVar::makeConst(1, Width));
      Arithmetic.addInput(MedVar::makeConst(2, Mutation == 3 ? 4 : Width));
      if (Mutation >= 2)
        Arithmetic.addInput(MedVar::makeConst(3, 8));
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.addInput(Arithmetic.Output);
      MedBlock Block;
      Block.Id = 0;
      Block.Ops = {Arithmetic, Return};
      M.Blocks.push_back(std::move(Block));
      const auto High = MedToHighConverter().convert(M, Architecture);
      const auto HasUnknown = [](const auto &Self,
                                 const ExprPtr &Expression) -> bool {
        if (!Expression)
          return false;
        if (Expression->Kind == ExprKind::Undef)
          return true;
        for (const auto &Operand : Expression->Operands)
          if (Self(Self, Operand))
            return true;
        return false;
      };
      bool Unknown = false;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        Unknown |= HasUnknown(HasUnknown, Statement.RetVal);
      });
      EXPECT_TRUE(Unknown);
    }
}

TEST(SourceABI, FusedMultiplyAddPreservesSingleRoundingAndAllOperands) {
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  std::string Checks;
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    std::vector<HighFunc> Functions;
    for (uint16_t Width : {4, 8})
      Functions.push_back(
          scalarFloatFunction(Architecture, Width, false, true));
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    const std::string Prefix = Architecture == Arch::X64 ? "x64_" : "a64_";
    Checks += "if (" + Prefix +
              "f32_fma(0, 0, 0x1.000002p0f, 0x1.fffffcp-1f, -1.0f) != "
              "-0x1p-46f) return 1;\n";
    Checks += "if (" + Prefix +
              "f64_fma(0, 0, 0x1.0000000000001p0, 0x1.ffffffffffffep-1, -1.0) "
              "!= -0x1p-104) return 2;\n";
    Checks += "if (" + Prefix +
              "f32_fma(0, 0, -7.5f, 2.0f, 4.25f) != -10.75f) return 3;\n";
    Checks += "if (" + Prefix +
              "f64_fma(0, 0, -7.5, 2.0, 4.25) != -10.75) return 4;\n";
  }
  OS.flush();
  executeC(Source + "\nint main(void) {\n" + Checks + "return 0;\n}\n", true);
}

TEST(SourceABI,
     FloatProjectionExecutesNumericOperationsAndPreservesIdentityBits) {
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  std::string Checks;
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    std::vector<HighFunc> Functions;
    for (uint16_t Width : {4, 8})
      for (bool Add : {false, true})
        Functions.push_back(scalarFloatFunction(Architecture, Width, Add));
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    const std::string Prefix = Architecture == Arch::X64 ? "x64_" : "a64_";
    Checks +=
        "if (" + Prefix + "f32_add(0, 0, -7.5f, 2.25f) != -5.25f) return 1;\n";
    Checks += "if (" + Prefix +
              "f64_add(0, 0, -1024.5, 3.125) != -1021.375) return 2;\n";
    Checks +=
        "for (unsigned i = 0; i < sizeof(fbits)/sizeof(fbits[0]); ++i) {\n"
        "float v; memcpy(&v, &fbits[i], 4); float r = " +
        Prefix +
        "f32_identity(0, 0, v); uint32_t bits; memcpy(&bits, &r, 4);"
        "if (bits != fbits[i]) return 3; }\n";
    Checks +=
        "for (unsigned i = 0; i < sizeof(dbits)/sizeof(dbits[0]); ++i) {\n"
        "double v; memcpy(&v, &dbits[i], 8); double r = " +
        Prefix +
        "f64_identity(0, 0, v); uint64_t bits; memcpy(&bits, &r, 8);"
        "if (bits != dbits[i]) return 4; }\n";
  }
  OS.flush();
  Source += R"(
#include <string.h>
int main(void) {
  const uint32_t fbits[] = {0, 0x80000000U, 0x7f800000U, 0xff800000U,
                           0x7fc12345U, 1, 0xc0f00000U};
  const uint64_t dbits[] = {0, UINT64_C(0x8000000000000000),
                           UINT64_C(0x7ff0000000000000),
                           UINT64_C(0xfff0000000000000),
                           UINT64_C(0x7ff8000000001234), 1,
                           UINT64_C(0xc020800000000000)};
)" + Checks +
            "return 0;\n}\n";
  executeC(Source);
}

} // namespace

TEST(SourceABI, DarwinVariadicArgumentsKeepPromotionsAndStackBoundary) {
  using namespace neverd;
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"format", NdType::makePtr(NdType::makeVoid())},
                       {"integer", NdType::makeInt(4)},
                       {"floating", NdType::makeFloat(8)},
                       {"pointer", NdType::makePtr(NdType::makeVoid())}};
    std::string Error;
    ASSERT_TRUE(assignDarwinVariadicSourceABI(Hint, 1, Architecture, Error));
    const auto &TRI = getTargetRegInfo(Architecture);
    EXPECT_EQ(Hint.Parameters[0].Location.RegisterOffset, TRI.IntParamRegs[0]);
    if (Architecture == Arch::AArch64) {
      for (unsigned I = 1; I < 4; ++I) {
        EXPECT_EQ(Hint.Parameters[I].Location.Kind,
                  SourceABICarrierKind::Stack);
        EXPECT_EQ(Hint.Parameters[I].Location.EntryStackOffset, (I - 1) * 8);
      }
    } else {
      EXPECT_EQ(Hint.Parameters[1].Location.RegisterOffset,
                TRI.IntParamRegs[1]);
      EXPECT_EQ(Hint.Parameters[2].Location.RegisterOffset, TRI.FPParamRegs[0]);
      EXPECT_EQ(Hint.Parameters[3].Location.RegisterOffset,
                TRI.IntParamRegs[2]);
    }
    for (const auto &Bad :
         {NdType::makeInt(1), NdType::makeInt(2), NdType::makeFloat(4)}) {
      Hint.Parameters.back().Type = Bad;
      EXPECT_FALSE(assignDarwinVariadicSourceABI(Hint, 1, Architecture, Error));
    }
  }
  SourceFunctionTypeHint Packed;
  Packed.ReturnType = NdType::makeVoid();
  Packed.Parameters.resize(11, {"value", NdType::makeInt(1, false)});
  Packed.Parameters.back().Type = NdType::makeFloat(8);
  std::string Error;
  ASSERT_TRUE(assignDarwinVariadicSourceABI(Packed, 10, Arch::AArch64, Error));
  EXPECT_EQ(Packed.Parameters[8].Location.EntryStackOffset, 0);
  EXPECT_EQ(Packed.Parameters[9].Location.EntryStackOffset, 1);
  EXPECT_EQ(Packed.Parameters[10].Location.EntryStackOffset, 8);
  EXPECT_FALSE(assignDarwinVariadicSourceABI(Packed, 0, Arch::AArch64, Error));
  EXPECT_FALSE(assignDarwinVariadicSourceABI(Packed, 12, Arch::AArch64, Error));
}

TEST(SourceABI, SixteenDoubleResultsRequireTheCompleteDarwinArm64Contract) {
  const auto Double = NdType::makeFloat(8);
  const auto Matrix = NdType::makeStruct(std::vector<TypeRef>(16, Double));
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = Matrix;
  std::string Error;
  ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Arch::AArch64, Error)) << Error;
  ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    auto Invalid = Hint;
    if (Mutation == 0)
      Invalid.Architecture = Arch::X64;
    else if (Mutation == 1)
      Invalid.Convention = SourceFunctionTypeHint::ConventionKind::Swift;
    else if (Mutation == 2)
      Invalid.ReturnLocation.RegisterOffset = a64reg::X0;
    else if (Mutation == 3)
      Invalid.ReturnLocation.ValueBytes = 16;
    else if (Mutation == 4)
      Invalid.ReturnLocation.EntryStackOffset = 8;
    else if (Mutation == 5)
      Invalid.ReturnLocation.ExtendTo32Bits = true;
    else if (Mutation == 6)
      Invalid.ReturnComponents.push_back(
          {SourceABICarrierKind::FloatingRegister, a64reg::V0, 0, 8});
    else
      Invalid.ReturnLocation.Kind = SourceABICarrierKind::FloatingRegister;
    EXPECT_FALSE(validateSourceABI(Invalid, Error)) << Mutation;
  }
  for (unsigned Count : {5U, 7U, 8U, 15U, 17U}) {
    Hint.ReturnType = NdType::makeStruct(std::vector<TypeRef>(Count, Double));
    EXPECT_TRUE(sourceAggregateMembers(Hint.ReturnType).empty());
    ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Arch::AArch64, Error));
    EXPECT_EQ(Hint.ReturnLocation.Kind,
              SourceABICarrierKind::IndirectResultPointer);
    EXPECT_EQ(Hint.ReturnLocation.RegisterOffset,
              getTargetRegInfo(Arch::AArch64).indirectResultReg());
    EXPECT_TRUE(Hint.ReturnComponents.empty());
  }
  auto Fields = std::vector<TypeRef>(16, Double);
  Fields[5] = NdType::makeFloat(4);
  Hint.ReturnType = NdType::makeStruct(Fields);
  EXPECT_TRUE(sourceAggregateMembers(Hint.ReturnType).empty());
  ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Arch::AArch64, Error));
  EXPECT_EQ(Hint.ReturnLocation.Kind,
            SourceABICarrierKind::IndirectResultPointer);
  Fields[5] = NdType::makeInt(8, false);
  Hint.ReturnType = NdType::makeStruct(Fields);
  EXPECT_TRUE(sourceAggregateMembers(Hint.ReturnType).empty());
  ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Arch::AArch64, Error));
  EXPECT_EQ(Hint.ReturnLocation.Kind,
            SourceABICarrierKind::IndirectResultPointer);
  Hint.ReturnType = Matrix;
  EXPECT_FALSE(assignDarwinFixedSourceABI(Hint, Arch::X64, Error));
  EXPECT_FALSE(assignDarwinSwiftSourceABI(Hint, Arch::AArch64, Error));
  Hint.Origin = SourceFunctionTypeHint::OriginKind::ObjCSDK;
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  Hint.Parameters = {{"self", Pointer}, {"_cmd", Pointer}};
  EXPECT_FALSE(assignDarwinObjCSourceABI(Hint, Arch::AArch64, Error));
  EXPECT_NE(Error.find("nil storage"), std::string::npos);
  Hint.ReturnType = NdType::makeVoid();
  Hint.Parameters.push_back({"value", Matrix});
  EXPECT_TRUE(assignDarwinFixedSourceABI(Hint, Arch::AArch64, Error));
  EXPECT_TRUE(assignDarwinObjCSourceABI(Hint, Arch::AArch64, Error));
  EXPECT_TRUE(Hint.Parameters.back().IndirectByValue);
}
