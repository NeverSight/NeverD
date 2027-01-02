//===- AArch64SVEVectorTests.cpp - Canonical Z storage tests --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Cross-element consumers, whole COPY/PHI transport, and strict admission
/// through production LLVM and HighC paths. Object generation is not native
/// SVE execution; the latter requires a suitable target.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/render/AArch64/AArch64SVECPAC.h"
#include "neverd/backend/c/render/AArch64/AArch64SVEVectorState.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/backend/codegen/CodeGen.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVECount.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/AArch64/AArch64Lifter.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicsAArch64.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace neverd;

namespace {

#define NEVERD_SVE_VECTOR_FIXTURE(Type, Name, Value)                           \
  constexpr Type Name = Value;
#include "AArch64SVEVectorFixtures.def"

#define NEVERD_SVE_CPA_FIXTURE(Type, Name, Value) constexpr Type Name = Value;
#include "AArch64SVECPAFixtures.def"

struct CPACase {
  uint32_t Word;
  Intrinsic Id;
  unsigned Destination;
  unsigned Count;
  unsigned Predicates;
  std::array<unsigned, 3> Sources;
  uint32_t EmittedWord;
};

constexpr CPACase CPACases[] = {
#define NEVERD_SVE_CPA_CASE(Word, Id, Dst, Count, Predicates, First, Second,   \
                            Third, Emitted)                                    \
  {Word,       Intrinsic::Id,          Dst,    Count,                          \
   Predicates, {First, Second, Third}, Emitted},
#include "AArch64SVECPAFixtures.def"
};

constexpr unsigned Widths[] = {
#define NEVERD_SVE_VECTOR_WIDTH(Bytes) Bytes,
#include "AArch64SVEVectorFixtures.def"
};

enum class Transport { Copy, Diamond, Loop };

MedVar temporary(unsigned Id, uint16_t Bytes = kVectorBytes) {
  MedVar Value;
  Value.Kind = MedVar::Temp;
  Value.TheArch = Arch::AArch64;
  Value.Id = Id;
  Value.Size = Bytes;
  return Value;
}

MedVar constant(uint64_t Value, uint16_t Bytes = kScalarBytes) {
  return MedVar::makeConst(Value, Bytes);
}

MedOp operation(NdOp Id, MedVar Output, std::initializer_list<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Id;
  Op.Output = Output;
  for (const auto &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

MedOp intrinsic(Intrinsic Id, MedVar Output,
                std::initializer_list<MedVar> Inputs) {
  auto Op =
      operation(NdOp::INTRINSIC, Output, {constant(static_cast<uint64_t>(Id))});
  for (const auto &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

MedFunc vectorFunction(unsigned Producer, unsigned Consumer, Transport Mode,
                       bool Dup = false, bool Store = false,
                       Intrinsic StoreId = Intrinsic::A64_SveSt1,
                       unsigned StoreBytes = kByteElement) {
  MedFunc F;
  F.Name = llvm::formatv(kNameFormat, Producer, Consumer,
                         static_cast<unsigned>(Mode))
               .str();
  F.Entry = kEntry;
  F.ReturnType = NdType::makeInt(kScalarBytes, false);
  F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsInteger;
  const auto Predicate = temporary(kPredicateId, kPredicateBytes);
  const auto Vector = temporary(kVectorId);
  const auto Copy = temporary(kCopyId);
  const auto Result = temporary(kResultId, kScalarBytes);
  MedVar Condition;
  Condition.Kind = MedVar::Param;
  Condition.TheArch = Arch::AArch64;
  Condition.Size = kScalarBytes;
  F.Params.push_back(Condition);
  const unsigned Blocks = Mode == Transport::Copy      ? 1
                          : Mode == Transport::Diamond ? 4
                                                       : 3;
  F.Blocks.resize(Blocks);
  for (unsigned I = 0; I != Blocks; ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = kEntry + I * kBlockStride;
    F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + kBlockStride;
  }
  auto &Entry = F.Blocks[0];
  Entry.Ops.push_back(intrinsic(
      Intrinsic::A64_SvePtrue, Predicate,
      {constant(kVL2, kPatternBytes), constant(Consumer, kElementBytes)}));
  Entry.Ops.push_back(
      Dup ? intrinsic(
                Intrinsic::A64_SveDup, Vector,
                {constant(kIndexStart), constant(Producer, kElementBytes)})
          : intrinsic(Intrinsic::A64_SveIndex, Vector,
                      {constant(kIndexStart), constant(kIndexStep),
                       constant(Producer, kElementBytes)}));
  MedVar Consumed = Copy;
  if (Mode == Transport::Copy) {
    Entry.Ops.push_back(operation(NdOp::COPY, Copy, {Vector}));
  } else if (Mode == Transport::Diamond) {
    Entry.Succs = {1, 2};
    Entry.Ops.push_back(operation(
        NdOp::COND_BR, {}, {constant(F.Blocks[1].StartAddr), Condition}));
    const auto Alternative = temporary(kAlternateId);
    for (unsigned I : {1u, 2u}) {
      auto &Arm = F.Blocks[I];
      Arm.Preds = {0};
      Arm.Succs = {3};
      if (I == 1)
        Arm.Ops.push_back(operation(NdOp::COPY, Copy, {Vector}));
      else
        Arm.Ops.push_back(
            intrinsic(Intrinsic::A64_SveIndex, Alternative,
                      {constant(kAlternateStart), constant(kIndexStep),
                       constant(Consumer, kElementBytes)}));
      Arm.Ops.push_back(
          operation(NdOp::BRANCH, {}, {constant(F.Blocks[3].StartAddr)}));
    }
    auto &Join = F.Blocks[3];
    Join.Preds = {1, 2};
    Consumed = temporary(kJoinId);
    Join.Phis.push_back({Consumed, {{1, Copy}, {2, Alternative}}, {}});
  } else {
    Entry.Succs = {1};
    Entry.Ops.push_back(
        operation(NdOp::BRANCH, {}, {constant(F.Blocks[1].StartAddr)}));
    auto &Loop = F.Blocks[1];
    Loop.Preds = {0, 1};
    Loop.Succs = {1, 2};
    const auto NextVector = temporary(kLoopVectorId);
    Loop.Phis.push_back({Copy, {{0, Vector}, {1, NextVector}}, {}});
    const auto Counter = temporary(kLoopId, kScalarBytes);
    const auto Next = temporary(kNextId, kScalarBytes);
    const auto Test = temporary(kLoopTestId, kElementBytes);
    Loop.Phis.push_back({Counter, {{0, Condition}, {1, Next}}, {}});
    Loop.Ops.push_back(intrinsic(
        Intrinsic::A64_SveIndex, NextVector,
        {Counter, constant(kIndexStep), constant(Consumer, kElementBytes)}));
    Loop.Ops.push_back(operation(NdOp::INT_SUB, Next, {Counter, constant(1)}));
    Loop.Ops.push_back(
        operation(NdOp::INT_NOTEQUAL, Test, {Next, constant(0)}));
    Loop.Ops.push_back(
        operation(NdOp::COND_BR, {}, {constant(Loop.StartAddr), Test}));
    F.Blocks[2].Preds = {1};
  }
  auto &Exit = F.Blocks.back();
  if (Store)
    Exit.Ops.push_back(intrinsic(StoreId, {},
                                 {Predicate, Consumed, Condition,
                                  constant(Consumer, kElementBytes),
                                  constant(StoreBytes, kElementBytes)}));
  Exit.Ops.push_back(
      intrinsic(Intrinsic::A64_SveLastb, Result,
                {Predicate, Consumed, constant(Consumer, kElementBytes)}));
  Exit.Ops.push_back(operation(NdOp::RETURN, {}, {Result}));
  return F;
}

std::string highSource(const MedFunc &F) {
  const auto High = MedToHighConverter().convert(F, Arch::AArch64);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.EmitComments = false;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  EXPECT_TRUE(HighCEmitter().emit({High}, Out, Options));
  return Source;
}

void expectInstruction(llvm::StringRef Data, uint32_t Word) {
  auto Object = llvm::object::ObjectFile::createObjectFile(
      llvm::MemoryBufferRef(Data, kFunction));
  ASSERT_TRUE(static_cast<bool>(Object)) << llvm::toString(Object.takeError());
  unsigned Count = 0;
  for (const auto &Section : (*Object)->sections()) {
    if (!Section.isText())
      continue;
    auto Bytes = Section.getContents();
    ASSERT_TRUE(static_cast<bool>(Bytes)) << llvm::toString(Bytes.takeError());
    for (size_t I = 0; I + kInstructionBytes <= Bytes->size();
         I += kInstructionBytes)
      Count +=
          readLE<uint32_t>(reinterpret_cast<const uint8_t *>(Bytes->data()) +
                           I) == Word;
  }
  EXPECT_GT(Count, 0u);
}

void expectExactText(llvm::StringRef Data, llvm::ArrayRef<uint32_t> Words) {
  auto Object = llvm::object::ObjectFile::createObjectFile(
      llvm::MemoryBufferRef(Data, kFunction));
  ASSERT_TRUE(static_cast<bool>(Object)) << llvm::toString(Object.takeError());
  for (const auto &Section : (*Object)->sections()) {
    if (!Section.isText() || Section.getSize() == 0)
      continue;
    auto Bytes = Section.getContents();
    ASSERT_TRUE(static_cast<bool>(Bytes)) << llvm::toString(Bytes.takeError());
    ASSERT_EQ(Bytes->size(), Words.size() * sizeof(uint32_t));
    const auto *At = reinterpret_cast<const uint8_t *>(Bytes->data());
    for (uint32_t Word : Words) {
      EXPECT_EQ(readLE<uint32_t>(At), Word);
      At += sizeof(Word);
    }
    return;
  }
  FAIL() << "missing text section";
}

void compileSource(const std::string &Source,
                   llvm::ArrayRef<uint32_t> ExpectedWords = {},
                   bool ExactText = false) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  const auto Found = llvm::sys::findProgramByName(kCompiler);
  if (!Found)
    GTEST_SKIP() << kMissingCompiler;
  const std::string Compiler = *Found;
#endif
  llvm::SmallString<128> SourcePath, ObjectPath, ErrorPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile(kTempPrefix, kSourceExtension,
                                                  SourcePath));
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile(kTempPrefix, kObjectExtension,
                                                  ObjectPath));
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile(kTempPrefix, kErrorExtension,
                                                  ErrorPath));
  std::error_code Error;
  {
    llvm::raw_fd_ostream Out(SourcePath, Error);
    ASSERT_FALSE(Error);
    Out << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  for (const auto *Optimization : {kO0, kO2}) {
    const llvm::StringRef Args[] = {Compiler,       kTargetOption,
                                    kCTarget,       kMarch,
                                    kFreeStanding,  kNoSystemHeaders,
                                    kIncludeOption, NEVERD_SVE_TEST_HEADERS,
                                    kStandard,      Optimization,
                                    kCompileOption, SourcePath,
                                    kOutputOption,  ObjectPath};
    std::string ExecutionError;
    const int Status =
        llvm::sys::ExecuteAndWait(Compiler, Args, std::nullopt, Redirects,
                                  kTimeoutSeconds, 0, &ExecutionError);
    const auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    // Preserve the source, object and stderr on failure for diagnosis.
    ASSERT_EQ(Status, 0) << SourcePath.str().str() << ObjectPath.str().str()
                         << ErrorPath.str().str() << ExecutionError
                         << (Errors ? (*Errors)->getBuffer().str()
                                    : std::string());
    uint64_t ObjectBytes = 0;
    ASSERT_FALSE(llvm::sys::fs::file_size(ObjectPath, ObjectBytes));
    EXPECT_GT(ObjectBytes, 0u);
    if (!ExpectedWords.empty()) {
      auto Bytes = llvm::MemoryBuffer::getFile(ObjectPath);
      ASSERT_TRUE(Bytes);
      if (ExactText)
        expectExactText((*Bytes)->getBuffer(), ExpectedWords);
      else
        for (uint32_t Word : ExpectedWords)
          expectInstruction((*Bytes)->getBuffer(), Word);
    }
  }
  EXPECT_FALSE(llvm::sys::fs::remove(SourcePath));
  EXPECT_FALSE(llvm::sys::fs::remove(ObjectPath));
  EXPECT_FALSE(llvm::sys::fs::remove(ErrorPath));
}

TEST(AArch64SVEVector, IndependentRawWordsPreserveTypedBoundaries) {
  struct Case {
    uint32_t Word;
    Intrinsic Id;
    unsigned Element;
  };
  const Case Cases[] = {
#define NEVERD_SVE_VECTOR_RAW(Word, Id, Element) {Word, Intrinsic::Id, Element},
#include "AArch64SVEVectorFixtures.def"
  };
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Arch::AArch64));
  Decode.setStrict(true);
  for (const auto &Case : Cases)
    for (bool Fast : {false, true}) {
      std::array<uint8_t, kInstructionBytes> Bytes;
      writeLE<uint32_t>(Bytes.data(), Case.Word);
      DecodedInsn Instruction;
      ASSERT_EQ(Fast ? Decode.decodeOneForLift(Bytes.data(), Bytes.size(),
                                               kEntry, Instruction)
                     : Decode.decodeOne(Bytes.data(), Bytes.size(), kEntry,
                                        Instruction),
                Bytes.size());
      std::vector<LowOp> Ops;
      Decode.liftToLow(Instruction, Ops);
      ASSERT_EQ(Ops.size(), 1u);
      ASSERT_TRUE(lowAArch64VectorShapeIsValid(Ops.front()));
      EXPECT_EQ(Ops.front().Inputs[0].Offset, static_cast<uint64_t>(Case.Id));
      EXPECT_EQ(Ops.front().Inputs[Ops.front().NumInputs - 1].Offset,
                Case.Element);
    }
}

TEST(AArch64SVEVector, CrossElementCopyUsesOneCarrierInLLVMAndHighC) {
  for (unsigned Producer : Widths)
    for (unsigned Consumer : Widths) {
      SCOPED_TRACE(testing::Message() << Producer << '/' << Consumer);
      const auto F = vectorFunction(Producer, Consumer, Transport::Copy);
      ASSERT_TRUE(verifyMedFunc(F, kFunction));
      llvm::LLVMContext Context;
      auto Module =
          MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module));
      bool SawIndex = false, SawLast = false;
      for (const auto &Block : *Module->getFunction(F.Name))
        for (const auto &Inst : Block)
          if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
            if (const auto *Callee = Call->getCalledFunction()) {
              if (Callee->getIntrinsicID() ==
                  llvm::Intrinsic::aarch64_sve_index) {
                const auto *Ty =
                    llvm::cast<llvm::ScalableVectorType>(Call->getType());
                EXPECT_EQ(Ty->getElementCount().getKnownMinValue(),
                          kMinimumBytes / Producer);
                SawIndex = true;
              }
              if (Callee->getIntrinsicID() ==
                  llvm::Intrinsic::aarch64_sve_lastb) {
                const auto *Ty = llvm::cast<llvm::ScalableVectorType>(
                    Call->getArgOperand(1)->getType());
                EXPECT_EQ(Ty->getElementCount().getKnownMinValue(),
                          kMinimumBytes / Consumer);
                SawLast = true;
              }
            }
      EXPECT_TRUE(SawIndex);
      EXPECT_TRUE(SawLast);
      const auto Source = highSource(F);
      if (Producer == kByteElement && Consumer == kWideElement)
        EXPECT_NE(Source.find(kFromByteC), std::string::npos);
      compileSource(Source);
    }
}

TEST(AArch64SVEVector, WideIndexByteConsumerCompilesAcrossPhiAndLoop) {
  for (const auto Mode :
       {Transport::Copy, Transport::Diamond, Transport::Loop}) {
    const auto F = vectorFunction(kWideElement, kByteElement, Mode);
    llvm::LLVMContext Context;
    auto Module = MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module));
    std::string IR;
    llvm::raw_string_ostream Out(IR);
    Module->print(Out, nullptr);
    EXPECT_NE(IR.find(kWideIndexIR), std::string::npos);
    EXPECT_NE(IR.find(kByteLastIR), std::string::npos);
    const auto Native =
        Codegen().compile(*Module, Arch::AArch64, BinaryFormat::ELF, kTriple);
    EXPECT_TRUE(Native.Success);
    EXPECT_FALSE(Native.ObjectData.empty());
    const auto Source = highSource(F);
    EXPECT_NE(Source.find(kCanonicalC), std::string::npos);
    EXPECT_NE(Source.find(kToByteC), std::string::npos);
    EXPECT_NE(Source.find(kByteLastC), std::string::npos);
    compileSource(Source);
  }
}

TEST(AArch64SVEVector, DupAndEveryStoreWidthUseCanonicalInput) {
  for (unsigned Producer : Widths)
    for (unsigned Consumer : Widths)
      for (unsigned Stored : Widths) {
        if (Stored > Consumer)
          continue;
        const auto F = vectorFunction(Producer, Consumer, Transport::Copy, true,
                                      true, Intrinsic::A64_SveSt1, Stored);
        compileSource(highSource(F));
        llvm::LLVMContext Context;
        auto Module =
            MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
        ASSERT_TRUE(Module);
        EXPECT_FALSE(llvm::verifyModule(*Module));
      }
  for (unsigned Consumer : Widths) {
    const auto F = vectorFunction(kWideElement, Consumer, Transport::Copy, true,
                                  true, Intrinsic::A64_SveStnt1, Consumer);
    compileSource(highSource(F));
  }
}

TEST(AArch64SVEVector, MalformedVectorMetadataFailsBeforeEmission) {
  const auto Valid =
      vectorFunction(kWideElement, kByteElement, Transport::Copy);
  std::vector<MedFunc> BadFunctions;
  for (uint64_t Width : {uint64_t(kBadElement), kTruncatedElement}) {
    auto Bad = Valid;
    Bad.Blocks[0].Ops[1].Inputs[3] = constant(Width, kElementBytes);
    BadFunctions.push_back(std::move(Bad));
  }
  auto Dynamic = Valid;
  Dynamic.Blocks[0].Ops[1].Inputs[3] = temporary(kResultId, kElementBytes);
  BadFunctions.push_back(std::move(Dynamic));
  auto WrongWidth = Valid;
  WrongWidth.Blocks[0].Ops[1].Inputs[3].Size = kScalarBytes;
  BadFunctions.push_back(std::move(WrongWidth));
  auto Extra = Valid;
  Extra.Blocks[0].Ops[1].addInput(constant(0));
  BadFunctions.push_back(std::move(Extra));
  auto ConstantOutput = Valid;
  ConstantOutput.Blocks[0].Ops[1].Output = constant(0, kVectorBytes);
  BadFunctions.push_back(std::move(ConstantOutput));
  auto Ordered = Valid;
  Ordered.Blocks[0].Ops[1].MemoryOrdering = NdMemoryOrdering::Acquire;
  BadFunctions.push_back(std::move(Ordered));
  auto Auxiliary = Valid;
  Auxiliary.Blocks[0].Ops[1].IntrinsicOutputs.push_back(temporary(kCopyId));
  BadFunctions.push_back(std::move(Auxiliary));
  for (const auto &Bad : BadFunctions) {
    EXPECT_FALSE(aarch64VectorMedShapeIsValid(Bad.Blocks[0].Ops[1]));
    EXPECT_FALSE(verifyMedFunc(Bad, kFunction));
    llvm::LLVMContext Context;
    const std::vector<char> Mask{false};
    EXPECT_THROW(MedLLVMEmitter().emit({Bad}, Context, kFunction, Arch::AArch64,
                                       {}, nullptr, BinaryFormat::ELF, false,
                                       &Mask),
                 std::runtime_error);
  }
  llvm::LLVMContext Context;
  EXPECT_THROW(MedLLVMEmitter().emit({Valid}, Context, kFunction, Arch::X64),
               std::runtime_error);
  auto NarrowNonTemporal =
      vectorFunction(kWideElement, kWideElement, Transport::Copy, false, true,
                     Intrinsic::A64_SveStnt1, kByteElement);
  EXPECT_FALSE(
      aarch64VectorMedShapeIsValid(NarrowNonTemporal.Blocks[0].Ops[3]));
  EXPECT_THROW(MedLLVMEmitter().emit({NarrowNonTemporal}, Context, kFunction,
                                     Arch::AArch64),
               std::runtime_error);
}

ExprPtr highIntrinsic(Intrinsic Id, unsigned Bytes,
                      std::vector<ExprPtr> Operands) {
  auto E = HighExpr::makeCall({}, 0, std::move(Operands));
  E->IntrinsicId = Id;
  E->Type = NdType::makeInt(Bytes, false);
  return E;
}

HighStmt assignment(MedVar Dest, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Dst = HighExpr::makeVar(Dest);
  S.Val = std::move(Value);
  return S;
}

HighFunc localVectorFunction() {
  HighFunc F;
  F.Name = kFunction;
  F.ReturnType = NdType::makeInt(kScalarBytes, false);
  const auto Vector = temporary(kVectorId);
  const auto Copy = temporary(kCopyId);
  const auto Join = temporary(kJoinId);
  F.Body.push_back(assignment(
      Vector,
      highIntrinsic(Intrinsic::A64_SveIndex, kVectorBytes,
                    {HighExpr::makeConst(kIndexStart, kScalarBytes),
                     HighExpr::makeConst(kIndexStep, kScalarBytes),
                     HighExpr::makeConst(kWideElement, kElementBytes)})));
  F.Body.push_back(assignment(Copy, HighExpr::makeVar(Vector)));
  F.Body.push_back(assignment(Join, HighExpr::makeVar(Copy)));
  // A lowered loop backedge can form a whole-register transport cycle.
  F.Body.push_back(assignment(Copy, HighExpr::makeVar(Join)));
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = highIntrinsic(
      Intrinsic::A64_SveLastb, kScalarBytes,
      {HighExpr::makeVar(temporary(kPredicateId, kPredicateBytes)),
       HighExpr::makeVar(Join),
       HighExpr::makeConst(kByteElement, kElementBytes)});
  F.Body.push_back(std::move(Return));
  return F;
}

std::set<std::string> localVectorNames(const HighFunc &F) {
  return aarch64SVEVectorLocalNames(F, Arch::AArch64, [](const MedVar &V) {
    return llvm::formatv(kValueNameFormat, V.Id).str();
  });
}

TEST(AArch64SVEVector, SharedConsumerVisitsItsInputsOnceButChecksEveryUse) {
  auto F = localVectorFunction();
  const auto Consumer = F.Body.back().RetVal;
  unsigned Lookups = 0;
  const auto NameOf = [&](const MedVar &V) {
    ++Lookups;
    return llvm::formatv(kValueNameFormat, V.Id).str();
  };
  const auto Names = aarch64SVEVectorLocalNames(F, Arch::AArch64, NameOf);
  const auto DirectLookups = Lookups;
  Lookups = 0;
  F.Body.back().RetVal = HighExpr::makeBinop(NdOp::INT_ADD, Consumer, Consumer);
  EXPECT_EQ(aarch64SVEVectorLocalNames(F, Arch::AArch64, NameOf), Names);
  EXPECT_EQ(Lookups, DirectLookups);

  // The very same Z input is valid at LASTB and invalid as a return.
  F.Body.back().RetVal = Consumer->Operands[1];
  HighStmt Use;
  Use.Kind = StmtKind::ExprStmt;
  Use.Val = Consumer;
  F.Body.insert(F.Body.end() - 1, std::move(Use));
  EXPECT_THROW(localVectorNames(F), std::invalid_argument);
}

TEST(AArch64SVEVector, LocalClosureRequiresProvenDefinitionsAndWholeTransport) {
  const auto Valid = localVectorFunction();
  const auto Names = localVectorNames(Valid);
  for (unsigned Id : {kVectorId, kCopyId, kJoinId})
    EXPECT_TRUE(Names.count(llvm::formatv(kValueNameFormat, Id).str()));

  auto Unknown = localVectorFunction();
  Unknown.Body.erase(Unknown.Body.begin());
  EXPECT_THROW(localVectorNames(Unknown), std::invalid_argument);
  auto Parameter = localVectorFunction();
  auto Input = temporary(kJoinId);
  Input.Kind = MedVar::Param;
  Parameter.Body.back().RetVal->Operands[1] = HighExpr::makeVar(Input);
  EXPECT_THROW(localVectorNames(Parameter), std::invalid_argument);
  auto Floating = localVectorFunction();
  Floating.Body.front().Val->Operands.front()->Type =
      NdType::makeFloat(kScalarBytes);
  EXPECT_THROW(localVectorNames(Floating), std::invalid_argument);
  auto Integer = localVectorFunction();
  Integer.Body.front().Val = HighExpr::makeConst(0, kVectorBytes);
  EXPECT_THROW(localVectorNames(Integer), std::invalid_argument);
  auto Partial = localVectorFunction();
  Partial.Body[1].Val =
      HighExpr::makeBitCast(HighExpr::makeVar(temporary(kVectorId)),
                            NdType::makeInt(kVectorBytes, false));
  EXPECT_THROW(localVectorNames(Partial), std::invalid_argument);
  auto Returned = localVectorFunction();
  Returned.Body.back().RetVal = HighExpr::makeVar(temporary(kJoinId));
  EXPECT_THROW(localVectorNames(Returned), std::invalid_argument);
  auto AddressEscape = localVectorFunction();
  HighStmt IndirectWrite;
  IndirectWrite.Kind = StmtKind::Assign;
  IndirectWrite.Dst =
      HighExpr::makeLoad(HighExpr::makeVar(temporary(kVectorId)),
                         NdType::makeInt(kScalarBytes, false));
  IndirectWrite.Val = HighExpr::makeConst(0, kScalarBytes);
  AddressEscape.Body.push_back(std::move(IndirectWrite));
  EXPECT_THROW(localVectorNames(AddressEscape), std::invalid_argument);
  auto Mixed = localVectorFunction();
  Mixed.Body.insert(
      Mixed.Body.end() - 1,
      assignment(temporary(kJoinId), HighExpr::makeUndef(kVectorBytes)));
  EXPECT_THROW(localVectorNames(Mixed), std::invalid_argument);

  // A fixed-width value of the same byte size, with no SVE provenance,
  // must not acquire a scalable declaration merely from its size.
  auto Ordinary = localVectorFunction();
  Ordinary.Body.clear();
  Ordinary.Body.push_back(
      assignment(temporary(kVectorId), HighExpr::makeConst(0, kVectorBytes)));
  EXPECT_TRUE(localVectorNames(Ordinary).empty());
}

TEST(AArch64SVEVector, HighAndLowShapesUseTheSharedElementContract) {
  for (const auto Width : {uint64_t(kBadElement), kTruncatedElement}) {
    auto F = localVectorFunction();
    auto &Call = *F.Body.front().Val;
    Call.Operands.back() = HighExpr::makeConst(Width, kElementBytes);
    EXPECT_FALSE(aarch64VectorHighShapeIsValid(Call));
    EXPECT_THROW(localVectorNames(F), std::invalid_argument);
    LowOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.Output = NdVar::tmp(kVectorId, kVectorBytes);
    Op.addInput(NdVar::cst(static_cast<uint64_t>(Intrinsic::A64_SveIndex),
                           kLowIdBytes));
    Op.addInput(NdVar::cst(kIndexStart, kScalarBytes));
    Op.addInput(NdVar::cst(kIndexStep, kScalarBytes));
    Op.addInput(NdVar::cst(Width, kElementBytes));
    EXPECT_FALSE(lowAArch64VectorShapeIsValid(Op));
  }
  auto F = localVectorFunction();
  auto &Call = *F.Body.front().Val;
  Call.Operands.back()->Type = NdType::makeInt(kScalarBytes, false);
  EXPECT_FALSE(aarch64VectorHighShapeIsValid(Call));
  EXPECT_THROW(localVectorNames(F), std::invalid_argument);
}

TEST(AArch64SVEVector, NarrowSignedScalarKeepsItsOriginalBitsWhenWidened) {
  for (bool Dup : {false, true}) {
    auto F = vectorFunction(kWideElement, kWideElement, Transport::Copy, Dup);
    auto &Producer = F.Blocks[0].Ops[1];
    Producer.Inputs[1] = constant(kNarrowScalarBits, kSignedScalarBytes);
    if (!Dup)
      Producer.Inputs[2] = constant(kNarrowScalarBits, kSignedScalarBytes);
    ASSERT_TRUE(aarch64VectorMedShapeIsValid(Producer));
    llvm::LLVMContext Context;
    auto Module = MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module));
    bool Found = false;
    for (const auto &Block : *Module->getFunction(F.Name))
      for (const auto &Inst : Block)
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
          if (const auto *Callee = Call->getCalledFunction())
            if (Callee->getIntrinsicID() ==
                (Dup ? llvm::Intrinsic::aarch64_sve_dup_x
                     : llvm::Intrinsic::aarch64_sve_index)) {
              for (unsigned I = 0; I != Call->arg_size(); ++I) {
                const auto *Bits =
                    llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(I));
                ASSERT_TRUE(Bits);
                EXPECT_EQ(Bits->getZExtValue(), kNarrowScalarBits);
              }
              Found = true;
            }
    EXPECT_TRUE(Found);
    bool UsesIntrinsics = false;
    const std::vector<std::string> Operands =
        Dup ? std::vector<std::string>{kSignedNarrowC, kWideElementC}
            : std::vector<std::string>{kSignedNarrowC, kSignedNarrowC,
                                       kWideElementC};
    const std::vector<uint16_t> OperandBytes =
        Dup ? std::vector<uint16_t>{kSignedScalarBytes, kElementBytes}
            : std::vector<uint16_t>{kSignedScalarBytes, kSignedScalarBytes,
                                    kElementBytes};
    EXPECT_EQ(renderARMIntrinsicCall(
                  Dup ? Intrinsic::A64_SveDup : Intrinsic::A64_SveIndex,
                  Operands, kVectorBytes, UsesIntrinsics, OperandBytes),
              Dup ? kNarrowDupC : kNarrowIndexC);
    EXPECT_TRUE(UsesIntrinsics);
    const auto Source = highSource(F);
    EXPECT_NE(Source.find(kNarrowCastC), std::string::npos);
    compileSource(Source);
    EXPECT_THROW(renderIntrinsicCall(
                     Dup ? Intrinsic::A64_SveDup : Intrinsic::A64_SveIndex,
                     Arch::AArch64, Operands, kVectorBytes, UsesIntrinsics),
                 std::invalid_argument);
  }
}

TEST(AArch64SVEVector, LLVMCRejectsScalableCarrierExplicitly) {
  llvm::LLVMContext Context;
  auto *Vector = llvm::ScalableVectorType::get(llvm::Type::getInt8Ty(Context),
                                               kMinimumBytes);
  EXPECT_THROW(typeToCLLVM(Vector), std::invalid_argument);
}

} // namespace

namespace {

void expectStateRejected(const MedFunc &Function) {
  EXPECT_NE(validateAArch64SVEState(Function, Arch::AArch64), nullptr);
  EXPECT_THROW(MedToHighConverter().convert(Function, Arch::AArch64),
               std::runtime_error);
  for (bool EmitBody : {false, true}) {
    llvm::LLVMContext Context;
    const std::vector<char> Mask{static_cast<char>(EmitBody)};
    EXPECT_THROW(MedLLVMEmitter().emit({Function}, Context, kFunction,
                                       Arch::AArch64, {}, nullptr,
                                       BinaryFormat::ELF, true, &Mask),
                 std::runtime_error);
  }
}

} // namespace

TEST(AArch64SVEVector, SharedStateAdmissionRejectsUnknownAndLateDefinitions) {
  for (unsigned Missing : {kPredicateOperation, kVectorOperation}) {
    auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
    Function.Blocks.front().Ops.erase(Function.Blocks.front().Ops.begin() +
                                      Missing);
    expectStateRejected(Function);
  }
  auto Self = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  auto &Producer = Self.Blocks.front().Ops[kVectorOperation];
  Producer = operation(NdOp::COPY, Producer.Output, {Producer.Output});
  expectStateRejected(Self);
  auto Late = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  std::swap(Late.Blocks.front().Ops[kVectorOperation],
            Late.Blocks.front().Ops[kCopyOperation]);
  expectStateRejected(Late);
  auto Duplicate = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  const auto Extra = Duplicate.Blocks.front().Ops[kVectorOperation];
  Duplicate.Blocks.front().Ops.insert(Duplicate.Blocks.front().Ops.begin(),
                                      Extra);
  expectStateRejected(Duplicate);
  auto Dead = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Dead.Blocks.front().Ops[kVectorOperation].Dead = true;
  expectStateRejected(Dead);
  auto Width = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Width.Blocks.front().Ops[kCopyOperation].Inputs.front().Size = kScalarBytes;
  expectStateRejected(Width);
}

TEST(AArch64SVEVector, SharedStateAdmissionRequiresEveryJoinPath) {
  auto Missing = vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Missing.Blocks[kAlternateBlock].Ops.erase(
      Missing.Blocks[kAlternateBlock].Ops.begin());
  expectStateRejected(Missing);
  auto WrongEdge =
      vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  auto &Phi = WrongEdge.Blocks.back().Phis.front();
  Phi.Args.front().second = Phi.Args.back().second;
  expectStateRejected(WrongEdge);
  auto MissingEdge =
      vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  MissingEdge.Blocks.back().Phis.front().Args.pop_back();
  expectStateRejected(MissingEdge);
  auto DuplicateEdge =
      vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  auto &Args = DuplicateEdge.Blocks.back().Phis.front().Args;
  Args.back().first = Args.front().first;
  expectStateRejected(DuplicateEdge);
  auto Exceptional =
      vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Exceptional.Blocks.back().Phis.front().ExceptionalEntry =
      temporary(kVectorId);
  expectStateRejected(Exceptional);
  auto UnknownLoop =
      vectorFunction(kWideElement, kByteElement, Transport::Loop);
  auto &LoopPhi = UnknownLoop.Blocks[kLoopBlock].Phis.front();
  LoopPhi.Args.front().second = LoopPhi.Output;
  expectStateRejected(UnknownLoop);
}

TEST(AArch64SVEVector, SharedStateAdmissionRejectsCallsAndScalableABI) {
  for (const auto Opcode : {NdOp::CALL, NdOp::INDIR_CALL, NdOp::INDIR_BR}) {
    auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
    auto Call = operation(Opcode, {}, {constant(kEntry)});
    Call.PreservesCallerSaved = true;
    Function.Blocks.front().Ops.insert(
        Function.Blocks.front().Ops.begin() + kCopyOperation, Call);
    expectStateRejected(Function);
  }
  auto System = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  System.Blocks.front().Ops.insert(
      System.Blocks.front().Ops.begin(),
      intrinsic(Intrinsic::Svc, {}, {constant(0)}));
  expectStateRejected(System);
  auto Clobber = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  MedCallClobber Record;
  Record.CallSiteId = kClobberSite;
  Record.Value = temporary(kVectorId);
  Clobber.CallClobbers.push_back(Record);
  expectStateRejected(Clobber);
  auto Parameter = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  MedVar Input = temporary(kParameterId);
  Input.Kind = MedVar::Param;
  Parameter.Params.push_back(Input);
  Parameter.Blocks.front().Ops[kCopyOperation].Inputs.front() = Input;
  expectStateRejected(Parameter);
  auto Returned = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Returned.Blocks.back().Ops.back().Inputs.front() = temporary(kCopyId);
  expectStateRejected(Returned);
  auto ResultType = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  ResultType.ReturnType = NdType::makeInt(kVectorBytes, false);
  expectStateRejected(ResultType);
}

TEST(AArch64SVEVector, LocalStateSurvivesValidatedPointerAuthentication) {
  const auto Result = temporary(kPAuthResultId, kScalarBytes);
  const auto Pointer = constant(kEntry);
  const auto Modifier = constant(kBlockStride);
  const std::vector<MedOp> Operations = {
      intrinsic(Intrinsic::Pacia, Result, {Pointer, Modifier}),
      intrinsic(Intrinsic::Autia, Result, {Pointer, Modifier}),
      intrinsic(Intrinsic::Xpaci, Result, {Pointer}),
      intrinsic(Intrinsic::A64_Pacga, Result, {Pointer, Modifier}),
      intrinsic(Intrinsic::A64_AuthBranch, Result,
                {Pointer, constant(kAArch64PAuthKeyIA, kAArch64PAuthKeyBytes),
                 Modifier}),
      intrinsic(Intrinsic::A64_Pacia2, Result, {Pointer, Modifier, Modifier}),
      intrinsic(Intrinsic::A64_AuthReturnIA2, Result,
                {Pointer, Modifier, Modifier}),
      intrinsic(Intrinsic::A64_PaciaM, Result,
                {Pointer, Modifier, Modifier, constant(kPAuthModeEnabled)}),
      intrinsic(Intrinsic::A64_AuthReturnIAM, Result,
                {Pointer, Modifier, Modifier, constant(kPAuthModeEnabled)})};
  for (const MedOp &Auth : Operations) {
    SCOPED_TRACE(Auth.Inputs.front().ConstVal);
    ASSERT_TRUE(aarch64PAuthMedShapeIsValid(Auth));
    auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
    Function.Blocks.front().Ops.insert(
        Function.Blocks.front().Ops.begin() + kCopyOperation, Auth);
    EXPECT_EQ(validateAArch64SVEState(Function, Arch::AArch64), nullptr);
    EXPECT_FALSE(highSource(Function).empty());
    llvm::LLVMContext Context;
    auto Module =
        MedLLVMEmitter().emit({Function}, Context, kFunction, Arch::AArch64);
    ASSERT_NE(Module, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));

    auto Malformed = Function;
    Malformed.Blocks.front().Ops[kCopyOperation].Output.Size = kPatternBytes;
    expectStateRejected(Malformed);
    auto ExtraOutput = Function;
    ExtraOutput.Blocks.front().Ops[kCopyOperation].IntrinsicOutputs.push_back(
        temporary(kNeonId, kScalarBytes));
    expectStateRejected(ExtraOutput);
  }
}

TEST(AArch64SVEVector, LocalStateSurvivesValidatedOriginalScalarMemory) {
  auto Load = intrinsic(Intrinsic::A64_Load64RegisterOffset,
                        temporary(kPAuthResultId, kScalarBytes),
                        {constant(kEntry), constant(kBlockStride),
                         constant(kAddressMemoryWord, kPatternBytes)});
  Load.Inputs.front().Size = kAddressMemoryIdFixtureBytes;
  ASSERT_TRUE(aarch64AddressMemoryMedShapeIsValid(Load));
  auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Function.Blocks.front().Ops.insert(
      Function.Blocks.front().Ops.begin() + kCopyOperation, Load);
  EXPECT_EQ(validateAArch64SVEState(Function, Arch::AArch64), nullptr);
  EXPECT_FALSE(highSource(Function).empty());
  llvm::LLVMContext Context;
  auto Module =
      MedLLVMEmitter().emit({Function}, Context, kFunction, Arch::AArch64);
  ASSERT_TRUE(Module);
  EXPECT_FALSE(llvm::verifyModule(*Module));
  auto &Malformed = Function.Blocks.front().Ops[kCopyOperation];
  Malformed.Inputs[Malformed.NumInputs - 1].Kind = MedVar::Temp;
  expectStateRejected(Function);
}

TEST(AArch64SVEVector, LocalStateSurvivesIndependentSystemState) {
  constexpr uint64_t FpcrField = 0xDA20;
  constexpr uint64_t SvcrField = 0xDA12;
  constexpr uint64_t PStateField = 0x0283;
  const auto Result = temporary(kPAuthResultId, kScalarBytes);
  const auto admitted = [](const MedOp &Op) {
    auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
    Function.Blocks.front().Ops.insert(
        Function.Blocks.front().Ops.begin() + kCopyOperation, Op);
    return validateAArch64SVEState(Function, Arch::AArch64) == nullptr;
  };
  for (const MedOp &Op :
       {intrinsic(Intrinsic::A64_Setffr, {}, {}),
        intrinsic(Intrinsic::Mrs, Result, {constant(FpcrField)}),
        intrinsic(Intrinsic::Msr, {}, {constant(FpcrField), constant(0)}),
        intrinsic(Intrinsic::A64_GetFPSR, Result, {}),
        intrinsic(Intrinsic::A64_SetFPCR, {}, {constant(0)}),
        intrinsic(Intrinsic::Brk, {}, {constant(0)})}) {
    SCOPED_TRACE(Op.Inputs.front().ConstVal);
    EXPECT_TRUE(admitted(Op));
  }
  // An SVCR write zeroes Z and P, the immediate form writes PSTATE fields
  // such as streaming mode, and an FFR transfer without its predicate is
  // unknown.
  for (const MedOp &Op :
       {intrinsic(Intrinsic::Msr, {}, {constant(SvcrField), constant(0)}),
        intrinsic(Intrinsic::Msr, {}, {constant(PStateField), constant(1)}),
        intrinsic(Intrinsic::A64_Wrffr, {}, {}),
        intrinsic(Intrinsic::A64_Rdffr, {}, {})}) {
    SCOPED_TRACE(Op.NumInputs);
    EXPECT_FALSE(admitted(Op));
  }
}

TEST(AArch64SVEVector, ImplicitRegisterTransfersCannotObserveLocalSSAState) {
  // These instructions name physical Z/P registers, not the scalable SSA
  // values. Admitting them would read stale hardware state or miss a write.
  for (const MedOp &Op :
       {intrinsic(Intrinsic::A64_Wrffr, {}, {constant(0, 1)}),
        intrinsic(Intrinsic::A64_Rdffr, {}, {constant(0, 1)}),
        intrinsic(Intrinsic::A64_SveRegisterTransfer, {},
                  {constant(0xE5804000, 4), constant(kEntry)}),
        intrinsic(Intrinsic::A64_SveRegisterTransfer, {},
                  {constant(0x85804000, 4), constant(kEntry)}),
        intrinsic(Intrinsic::A64_SveScalarCount, temporary(kResultId, 8),
                  {constant(0x25208020, 4)}), // cntp x0, p0, p1.b
        intrinsic(Intrinsic::A64_SveVectorCount, {},
                  {constant(0x25ac8188, 4)})}) {
    SCOPED_TRACE(Op.Inputs.front().ConstVal);
    auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
    Function.Blocks.front().Ops.insert(
        Function.Blocks.front().Ops.begin() + kCopyOperation, Op);
    expectStateRejected(Function);
  }
}

TEST(AArch64SVEVector, OpaqueTransfersCompileWithTheirPhysicalClobbers) {
  MedFunc Function;
  Function.Name = "sve_physical_transfer";
  Function.Entry = kEntry;
  Function.ReturnType = NdType::makeVoid();
  MedVar Base;
  Base.Kind = MedVar::Param;
  Base.TheArch = Arch::AArch64;
  Base.Size = 8;
  Function.Params.push_back(Base);
  Function.Blocks.resize(1);
  Function.Blocks.front().Id = 0;
  Function.Blocks.front().StartAddr = kEntry;
  Function.Blocks.front().Ops = {
      intrinsic(Intrinsic::A64_Setffr, {}, {}),
      intrinsic(Intrinsic::A64_Rdffr, {}, {constant(2, 1)}),
      intrinsic(Intrinsic::A64_Wrffr, {}, {constant(2, 1)}),
      intrinsic(Intrinsic::A64_SveRegisterTransfer, {},
                {constant(0xe5804001, 4), Base}), // str z1, [x0]
      intrinsic(Intrinsic::A64_SveRegisterTransfer, {},
                {constant(0x85804000, 4), Base}),
      operation(NdOp::RETURN, {}, {})};
  llvm::LLVMContext Context;
  auto Module =
      MedLLVMEmitter().emit({Function}, Context, Function.Name, Arch::AArch64);
  ASSERT_TRUE(Module);
  ASSERT_FALSE(llvm::verifyModule(*Module));
  bool SawPredicate = false, SawVector = false;
  for (const auto &Block : *Module->getFunction(Function.Name))
    for (const auto &Inst : Block)
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
        if (const auto *Asm =
                llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand())) {
          SawPredicate |=
              llvm::StringRef(Asm->getConstraintString()).contains("~{p2}");
          SawVector |=
              llvm::StringRef(Asm->getConstraintString()).contains("~{z0}");
        }
  EXPECT_TRUE(SawPredicate);
  EXPECT_TRUE(SawVector);
  const auto Native =
      Codegen().compile(*Module, Arch::AArch64, BinaryFormat::ELF, kTriple);
  ASSERT_TRUE(Native.Success);
  expectInstruction(
      llvm::StringRef(reinterpret_cast<const char *>(Native.ObjectData.data()),
                      Native.ObjectData.size()),
      0x2519F002); // rdffr p2.b
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  std::string LLVMC;
  llvm::raw_string_ostream Out(LLVMC);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
  for (const auto &Source : {highSource(Function), LLVMC}) {
    EXPECT_NE(Source.find("\"p2\""), std::string::npos) << Source;
    EXPECT_NE(Source.find("\"z0\""), std::string::npos) << Source;
    EXPECT_NE(Source.find("str z1, ["), std::string::npos) << Source;
    compileSource(Source, 0x2519F002);
  }
}

TEST(AArch64SVEVector, LLVMCForwardsSMEAndPredicateCounterClobbers) {
  const auto Assembly = renderInlineAsm(Arch::AArch64, "nop", false, "", false,
                                        {}, "~{za},~{zt0},~{pn8},~{p15},~{z31}")
                            .Code;
  for (const char *Register :
       {"\"za\"", "\"zt0\"", "\"pn8\"", "\"p15\"", "\"z31\""})
    EXPECT_NE(Assembly.find(Register), std::string::npos) << Assembly;
  compileSource("void clobber(void) {\n" + Assembly + "}\n");
}

namespace {

BinaryImage sveLeafImage(llvm::ArrayRef<uint32_t> Words) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Text;
  Text.VA = kEntry;
  Text.Size = Text.FileSz = Words.size() * sizeof(uint32_t);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  for (size_t I = 0; I != Words.size(); ++I)
    writeLE<uint32_t>(Text.Data.data() + I * sizeof(uint32_t), Words[I]);
  Image.Segments.push_back(std::move(Text));
  return Image;
}

MedFunc liftSVELeaf(const BinaryImage &Image) {
  Decoder Decode;
  EXPECT_TRUE(Decode.init(Arch::AArch64));
  Decode.setStrict(true);
  LowToMedConverter Converter;
  Converter.setBinaryImage(&Image);
  return Converter.convert(CFGBuilder().build(Image, Decode, kEntry, kFunction),
                           Arch::AArch64, BinaryFormat::ELF);
}

std::string llvmLeafSource(const MedFunc &F,
                           llvm::ArrayRef<uint32_t> NativeText = {}) {
  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
  EXPECT_TRUE(Module);
  if (!Module)
    return {};
  EXPECT_FALSE(llvm::verifyModule(*Module));
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
  if (!NativeText.empty()) {
    const auto Native =
        Codegen().compile(*Module, Arch::AArch64, BinaryFormat::ELF, kTriple);
    EXPECT_TRUE(Native.Success);
    if (Native.Success)
      expectExactText(llvm::StringRef(reinterpret_cast<const char *>(
                                          Native.ObjectData.data()),
                                      Native.ObjectData.size()),
                      NativeText);
  }
  return Source;
}

} // namespace

TEST(AArch64SVEVector, ConditionalUpperResetKeepsItsLocalFFRSource) {
  for (bool GuardFFR : {false, true}) {
    // cbz x2, .+8; mov v9.16b,v9.16b; pfalse p3.b; pfalse p15.b
    std::vector<uint32_t> Words{0xb4000042, 0x4ea91d29, 0x2518e403, 0x2518e40f};
    if (GuardFFR)
      Words.push_back(0x36000040);                       // tbz w0,#0,ret
    Words.insert(Words.end(), {0x25289060, kCPAReturn}); // wrffr p3.b; ret
    const auto F = liftSVELeaf(sveLeafImage(Words));
    ASSERT_TRUE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)})
      compileSource(Source, Words, /*ExactText=*/true);

    // This edge skips the definition of P3. P15 cannot establish its value.
    Words.front() = 0xb4000062;
    expectStateRejected(liftSVELeaf(sveLeafImage(Words)));
    Words.front() = 0xb4000042;
    Words[1] = 0x94000020; // a real call, not an upper-vector reset
    expectStateRejected(liftSVELeaf(sveLeafImage(Words)));
  }
}

TEST(AArch64SVEVector, PhysicalPredicateAndUpperVectorClearsReachBothCSources) {
  constexpr uint32_t ClearZ9 = 0x4EA91D29; // mov v9.16b, v9.16b
  constexpr uint32_t ClearP3 = 0x2518E403;
  constexpr uint32_t ClearP15 = 0x2518E40F;
  constexpr uint32_t WriteP3 = 0x25289060;
  constexpr uint32_t Words[] = {ClearZ9, ClearP3, ClearP15, WriteP3,
                                kCPAReturn};
  auto Image = sveLeafImage(Words);
  const auto Function = liftSVELeaf(Image);
  ASSERT_EQ(validateAArch64SVEState(Function, Arch::AArch64), nullptr);
  for (const auto &Source : {highSource(Function), llvmLeafSource(Function)}) {
    size_t Next = 0;
    for (const char *Instruction :
         {"mov v9.16b, v9.16b", "pfalse p3.b", "pfalse p15.b", "wrffr p3.b"}) {
      const size_t At = Source.find(Instruction, Next);
      ASSERT_NE(At, std::string::npos) << Source;
      Next = At + 1;
    }
    compileSource(Source, Words, /*ExactText=*/true);
  }

  const auto Predicates =
      liftSVELeaf(sveLeafImage(llvm::ArrayRef(Words).drop_front()));
  for (const auto &Source :
       {highSource(Predicates), llvmLeafSource(Predicates)}) {
    EXPECT_NE(Source.find("\"p15\""), std::string::npos) << Source;
    compileSource(Source, {ClearP3, ClearP15, WriteP3});
  }

  // WRFFR now reads a different register from either of the local clears.
  writeLE<uint32_t>(Image.Segments.front().Data.data() + 3 * sizeof(uint32_t),
                    0x25289080); // wrffr p4.b
  expectStateRejected(liftSVELeaf(Image));
  writeLE<uint32_t>(Image.Segments.front().Data.data() + 3 * sizeof(uint32_t),
                    WriteP3);
  writeLE<uint32_t>(Image.Segments.front().Data.data() + 4 * sizeof(uint32_t),
                    0xd65f0060); // ret x3
  expectStateRejected(liftSVELeaf(Image));
}

TEST(AArch64SVEVector, CompleteRegisterFileRestoreRoundTripsBothCSources) {
  // Use X2 as the context pointer. The conditional skips the system write,
  // and the final pre-indexed LDP changes the address of the scalar load.
  std::vector<uint32_t> Words{0xd503245f, 0xd5381200, 0xeb01001f, 0x54000040,
                              0xd5181201};
  constexpr unsigned PairCount = 16;
  const auto FirstPair = Words.size();
  for (unsigned I = 0; I != PairCount; ++I) {
    const bool Writeback = I + 1 == PairCount;
    Words.push_back((Writeback ? 0xadc00000u : 0xad400000u) | (2 * I << 15) |
                    ((2 * I + 1) << 10) | (2u << 5) | (2 * I));
  }
  Words.insert(Words.end(),
               {0xb9402048, 0xd51b4428, 0x2518e409, 0x25289120, kCPAReturn});
  const auto F = liftSVELeaf(sveLeafImage(Words));
  ASSERT_TRUE(F.AArch64SVEContextRestore);
  for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
    EXPECT_NE(Source.find("__attribute__((naked))"), std::string::npos)
        << Source;
    EXPECT_NE(Source.find("ldp q30, q31"), std::string::npos) << Source;
    compileSource(Source, Words, /*ExactText=*/true);
  }
  // A missing pair, or a branch into the restore, invalidates the full-bank
  // contract. Neither may turn a scalar-ABI function into a naked restore.
  const auto Pair = Words[FirstPair];
  Words[FirstPair] = 0xd503201f; // nop
  expectStateRejected(liftSVELeaf(sveLeafImage(Words)));
  Words[FirstPair] = Pair;
  Words[3] = 0x54000060; // b.eq to the second pair
  expectStateRejected(liftSVELeaf(sveLeafImage(Words)));
}

TEST(AArch64SVEVector,
     FixedAndScalableBankTransfersKeepTheirPhysicalRegisters) {
  for (bool Scalable : {false, true}) {
    for (bool Load : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << "scalable=" << Scalable << " load=" << Load);
      // A nonzero context base and a scalar prefix put the bank at a different
      // instruction index from the kernel helpers.
      std::vector<uint32_t> Words{0xd503245f, 0xd503201f};
      for (unsigned Reg = 0; Reg != 32; Reg += Scalable ? 1 : 2) {
        const uint32_t Word = Scalable
                                  ? ((Load ? 0x85804000u : 0xe5804000u) |
                                     ((Reg & 7) << 10) | ((Reg >> 3) << 16))
                                  : ((Load ? 0xad400000u : 0xad000000u) |
                                     (Reg << 15) | ((Reg + 1) << 10));
        Words.push_back(Word | (3u << 5) | Reg);
      }
      Words.push_back(0xd53b4401); // mrs x1, fpcr
      if (Scalable) {
        if (Load)
          Words.insert(Words.end(),
                       {0x85800062, 0x25289040}); // ldr p2; wrffr p2
        else
          Words.insert(Words.end(),
                       {0x2519f002, 0xe5800062}); // rdffr p2; str p2
      }
      Words.push_back(kCPAReturn);
      auto Image = sveLeafImage(Words);
      const auto F = liftSVELeaf(Image);
      ASSERT_TRUE(F.AArch64SVEContextRestore);
      for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
        EXPECT_NE(Source.find("__attribute__((naked))"), std::string::npos)
            << Source;
        EXPECT_EQ(Source.find("__int128 arg"), std::string::npos) << Source;
        compileSource(Source, Words, /*ExactText=*/true);
      }
      // Invert one member's direction. An incomplete bank grants no physical
      // ABI.
      Words[4] ^= Scalable ? 0x40000000u : 0x00400000u;
      EXPECT_FALSE(liftSVELeaf(sveLeafImage(Words)).AArch64SVEContextRestore);
      Words[4] ^= Scalable ? 0x40000000u : 0x00400000u;
      Words[1] = 0x54000040; // b.eq into the second transfer
      EXPECT_FALSE(liftSVELeaf(sveLeafImage(Words)).AArch64SVEContextRestore);
      Image.BaseRelocations.push_back({kEntry + 2 * sizeof(uint32_t), 0});
      EXPECT_FALSE(liftSVELeaf(Image).AArch64SVEContextRestore);
    }
  }
}

TEST(AArch64SVEVector, BankTransferKeepsConditionalFirstFaultRegister) {
  for (bool Load : {false, true}) {
    std::vector<uint32_t> Words{0xd2800024}; // mov x4, #1
    for (unsigned Reg = 0; Reg < 32; ++Reg)
      Words.push_back((Load ? 0x85804000u : 0xe5804000u) | (Reg >> 3) << 16 |
                      (Reg & 7) << 10 | (3u << 5) | Reg);
    Words.push_back(0xb4000064); // cbz x4, .+12
    if (Load)
      Words.insert(Words.end(), {0x85800062, 0x25289040}); // ldr p2; wrffr
    else
      Words.insert(Words.end(), {0x2519f002, 0x14000002, 0x2518e402,
                                 0xe5800062}); // rdffr or pfalse, then str
    Words.insert(Words.end(), {0xd53b4401, kCPAReturn}); // mrs x1, fpcr; ret
    const auto F = liftSVELeaf(sveLeafImage(Words));
    ASSERT_TRUE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)})
      compileSource(Source, Words, /*ExactText=*/true);

    Words[0] = 0xb4000044; // cbz x4 into the bank
    EXPECT_FALSE(liftSVELeaf(sveLeafImage(Words)).AArch64SVEContextRestore);
  }
}

TEST(AArch64SVEVector, MatrixStateTransfersPreserveSelectorsAndTable) {
  // RDSVL; clear W12; advance base by SVL and selector by 1; loop.
  // The optional ZT0 transfer is guarded by an independent live-in.
  for (unsigned Store : {0u, 1u << 21}) {
    const uint32_t ZA = 0xe1000000 | Store;
    const uint32_t ZT = 0xe11f8000 | Store;
    for (const auto &Words : std::vector<std::vector<uint32_t>>{
             {ZA | 0x63efu, kCPAReturn}, // W15 + 15, [SP, #15, mul vl]
             {ZT | 0x120u, kCPAReturn},  // [X9]
             {0xd503245f, 0x04bf5822, 0x5280000c, ZA, 0x8b020000, 0x9100058c,
              0xeb0c005f, 0x54ffff81, 0xb4000041, ZT, kCPAReturn}}) {
      const auto F = liftSVELeaf(sveLeafImage(Words));
      ASSERT_TRUE(F.AArch64SVEContextRestore);
      for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
        EXPECT_NE(Source.find("__attribute__((naked))"), std::string::npos);
        compileSource(Source, Words, /*ExactText=*/true);
      }
    }

    // Never substitute a normal C call ABI for an unproven matrix context.
    for (uint32_t Word : {ZA, ZT}) {
      auto Image = sveLeafImage({Word, kCPAReturn});
      Image.BaseRelocations.push_back({kEntry, 0});
      expectStateRejected(liftSVELeaf(Image));
      expectStateRejected(
          liftSVELeaf(sveLeafImage({Word, 0x94000002u, kCPAReturn})));
    }
  }
}

TEST(AArch64SVEVector, PartialRegisterTransfersPreservePhysicalOutputs) {
  const std::vector<std::vector<uint32_t>> Cases{
      {0x4ea81d08, kCPAReturn}, // mov v8.16b,v8.16b clears upper Z8
      {0x2518e403, kCPAReturn}, // pfalse p3.b publishes the cleared predicate
      {0x25d8e04c, kCPAReturn}, // ptrue p12.d,vl2
      {0x85804008, kCPAReturn}, // ldr z8, [x0]; ret
      {0x3dc0000f, kCPAReturn}, // ldr q15, [x0]; ret
      {0xad402408, 0x3d800029, kCPAReturn}, // ldp q8,q9; str q9
      {0xac402408, 0xac002428, kCPAReturn}, // ldnp q8,q9; stnp q8,q9
      {0x2518e403, 0xe5800003, kCPAReturn}, // pfalse p3.b; str p3
      {0x2558e06c, 0xe580000c, kCPAReturn}, // ptrue p12.h, vl3; str p12
      {0x36200041, 0x3dc0000f, 0xd503201f, kCPAReturn}, // conditional Q15
      {0x36200041, 0x85804008, 0xd503201f, kCPAReturn}, // tbz w1,#4,.+8
  };
  for (const auto &Words : Cases) {
    SCOPED_TRACE(Words.front());
    const auto F = liftSVELeaf(sveLeafImage(Words));
    ASSERT_TRUE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)})
      compileSource(Source, Words, /*ExactText=*/true);
  }
  auto Image = sveLeafImage({0x85804008, kCPAReturn});
  Image.BaseRelocations.push_back({kEntry, 0});
  const auto Unresolved = liftSVELeaf(Image);
  EXPECT_FALSE(Unresolved.AArch64SVEContextRestore);
  expectStateRejected(Unresolved);
  // An address-relative literal, a call, or a different return register
  // cannot inherit the calling convention of a relocatable physical leaf.
  for (uint32_t Word : {0x58000020u, 0x9c000020u, 0x94000002u, 0xd65f0060u}) {
    SCOPED_TRACE(Word);
    EXPECT_FALSE(liftSVELeaf(sveLeafImage({0x85804008, Word, kCPAReturn}))
                     .AArch64SVEContextRestore);
  }
}

TEST(AArch64SVEVector, CountsObserveLocalPredicatesAndVectorLanes) {
  for (const std::vector<uint32_t> &Words : std::vector<std::vector<uint32_t>>{
           {0x2518e080, 0x2518e061, 0x25208020, kCPAReturn}, // CNTP of 3 lanes
           {0x25e07813, 0x25e08360, kCPAReturn}, // PTRUE PN11.D; CNTP VLx2
           {0xb4000060, 0x2598e063, 0x14000002, 0x2518e403, 0x25a08c60,
            kCPAReturn}, // CBZ selects PTRUE or PFALSE before CNTP
           {0x25d8e044, 0x25ec8880, 0x91000c00, 0xf9000020, kCPAReturn},
           {0x85804008, 0x8580002c, 0x25ac8188, 0x04afcbe8, 0xe5804008,
            kCPAReturn}}) { // LDR Z8/P12; INCP; SQDECW; STR Z8
    SCOPED_TRACE(Words.front());
    const auto F = liftSVELeaf(sveLeafImage(Words));
    ASSERT_TRUE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)})
      compileSource(Source, Words, /*ExactText=*/true);
  }
}

TEST(AArch64SVEVector, ScalarCountsKeepWidthPredicateAndTiedInput) {
  for (const auto &[Word, Mnemonic] :
       std::initializer_list<std::pair<uint32_t, const char *>>{
           {0x25e0b560, "cntp"},
           {0x25ac8980, "incp"},
           {0x0432f3e0, "sqincb"},
           {0x04effbe0, "sqdecd"},
           {0x04a1f460, "uqincw"},
           {0x25a88980, "sqincp"},
           {0x25eb8980, "uqdecp"}}) {
    SCOPED_TRACE(Word);
    const auto F = liftSVELeaf(sveLeafImage({Word, kCPAReturn}));
    ASSERT_FALSE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F)}) {
      EXPECT_NE(Source.find(Mnemonic), std::string::npos) << Source;
      if (Word != 0x25e0b560)
        EXPECT_NE(Source.find("\"0\"("), std::string::npos) << Source;
      compileSource(Source);
    }
  }
}

TEST(AArch64SVEVector, CountEncodingDistinguishesPredicateAndCounterForms) {
  using namespace aarch64_sve;
  const auto P = decodeCount(0x2520b565);  // cntp x5,p13,p11.b
  const auto PN = decodeCount(0x25a08746); // cntp x6,pn10.s,vlx4
  ASSERT_TRUE(P && PN);
  EXPECT_EQ(P->assembly(), "cntp $0, p13, p11.b");
  EXPECT_EQ(PN->assembly(), "cntp $0, pn10.s, vlx4");
  EXPECT_TRUE(PN->hasShape(false, 1, 8, 4, 0));
  EXPECT_FALSE(PN->hasShape(true, 1, 0, 4, 0));
  // Vector byte forms, reserved predicate opcodes and non-word encodings.
  for (uint64_t Word :
       {UINT64_C(0x25288187), UINT64_C(0x25ae8987), UINT64_C(0x100000000)})
    EXPECT_FALSE(decodeCount(Word));
}

TEST(AArch64SVEVector, CompleteUpperVectorResetKeepsPhysicalEntryAndReturn) {
  std::vector<uint32_t> Words{0xd503245f}; // bti c
  for (unsigned N = 0; N != 32; ++N)
    Words.push_back(0x4ea01c00 | (N << 16) | (N << 5) | N);
  Words.insert(Words.end(), {0x2518e405, 0x252890a0, kCPAReturn});
  auto F = liftSVELeaf(sveLeafImage(Words));
  // The physical return instruction does not create a scalar result.
  F.ReturnsNoValue = true;
  ASSERT_TRUE(F.AArch64SVEContextRestore);
  for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
    EXPECT_NE(Source.find(std::string("void ") + kFunction + "("),
              std::string::npos)
        << Source;
    compileSource(Source, Words, /*ExactText=*/true);
  }
}

TEST(AArch64PhysicalContext, KernelFFRPathsKeepBothBanksAndRebaseBranches) {
  for (bool Load : {false, true}) {
    SCOPED_TRACE(Load);
    std::vector<uint32_t> Words{0xd503245f}; // bti c
    const auto Transfer = [&](unsigned Reg, bool Vector, int Offset) {
      const uint32_t Imm = static_cast<uint32_t>(Offset) & 511;
      // X3 holds the context. The offsets scale with Z or P width.
      Words.push_back((Load ? 0x85800000u : 0xe5800000u) |
                      (Vector ? 0x4000u : 0u) | ((Imm >> 3) << 16) |
                      ((Imm & 7) << 10) | (3u << 5) | Reg);
    };
    for (int Z = 0; Z != 32; ++Z)
      Transfer(Z, true, Z - 34);
    if (Load)
      Words.insert(Words.end(), {0xb4000062, 0x85800060, 0x25289000});
    const auto Predicates = Words.size();
    for (int P = 0; P != 16; ++P)
      Transfer(P, false, P - 16);
    if (!Load) {
      // Save FFR or zero, then restore P0 from the saved P bank.
      Words.insert(Words.end(), {0xb4000062, 0x2519f000, 0x14000002, 0x2518e400,
                                 0xe5800060, 0x85be0060});
    }
    Words.push_back(kCPAReturn);
    auto Image = sveLeafImage(Words);
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Image.AArch64LinuxKernel = Kernel;
    const auto F = liftSVELeaf(Image);
    ASSERT_TRUE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
      EXPECT_NE(Source.find("cbz x2, .+12"), std::string::npos) << Source;
      EXPECT_NE(Source.find(Load ? "wrffr p0" : "rdffr p0"), std::string::npos);
      compileSource(Source, Words, /*ExactText=*/true);
    }
    const auto Accepted = [&] {
      return bool(recoverAArch64LinuxSVEBank(Image, kEntry, Words.size()));
    };
    ASSERT_TRUE(Accepted());
    auto *Data = Image.Segments.front().Data.data();
    const auto Reject = [&](size_t At, uint32_t Bad) {
      writeLE<uint32_t>(Data + 4 * At, Bad);
      EXPECT_FALSE(Accepted()) << At << " " << Bad;
      writeLE<uint32_t>(Data + 4 * At, Words[At]);
    };
    Reject(9, Words[9] ^ 0x40000000); // switch load/store
    Reject(10, Words[10] ^ 0x20);     // different context base
    Reject(Predicates + 6, Words[Predicates + 5]);
    Reject(Words.size() - 1, 0xd65f0020); // ret x1
    if (Load) {
      Reject(33, 0xb4000082);             // skip the final P0 load
      Reject(Predicates - 2, 0x85800061); // not the P0 scratch load
      Reject(Predicates - 1, 0x25289001); // not a WRFFR encoding
      // A physical leaf may sample an incoming predicate before it
      // reloads the full bank. It must not substitute the loaded P0.
      const auto Original = Words[Predicates - 1];
      Words[Predicates - 1] = 0x252891e0; // wrffr p15.b
      writeLE<uint32_t>(Data + 4 * (Predicates - 1), Words[Predicates - 1]);
      EXPECT_FALSE(Accepted()); // not the canonical restore from memory
      const auto LiveIn = liftSVELeaf(Image);
      ASSERT_TRUE(LiveIn.AArch64SVEContextRestore);
      for (const auto &Source :
           {highSource(LiveIn), llvmLeafSource(LiveIn, Words)}) {
        EXPECT_NE(Source.find("wrffr p15.b"), std::string::npos) << Source;
        compileSource(Source, Words, /*ExactText=*/true);
      }
      Words[Predicates - 1] = Original;
      writeLE<uint32_t>(Data + 4 * (Predicates - 1), Original);
    } else {
      Reject(49, 0x58000008); // literal load
      Reject(49, 0xf940001e); // overwrite LR
      Reject(49, 0xf84087e0); // change SP
      Reject(49, 0x14000000); // backward edge
    }
    Image.DataInCode.insert(kEntry + 12);
    EXPECT_FALSE(Accepted());
    Image.DataInCode.clear();
    Image.BytePatchRanges.emplace_back(kEntry + 7, 1);
    EXPECT_FALSE(Accepted());
    Image.BytePatchRanges.clear();
    Image.UnappliedCodeRelocations[kEntry + 8] = 4;
    EXPECT_FALSE(Accepted());
    Image.UnappliedCodeRelocations.clear();
    Kernel->JumpLabels.push_back({kEntry + 4, kEntry + 12, 0, 0, false});
    EXPECT_FALSE(Accepted());
    Kernel->JumpLabels.clear();
    EXPECT_TRUE(Accepted());
    Image.AArch64LinuxKernel.reset();
    EXPECT_FALSE(Accepted());
  }
}

TEST(AArch64PhysicalContext, KernelOptionalUpperClearJoinsAtFirstPredicate) {
  std::vector<uint32_t> Words{0xd503245f, 0xb4000421}; // bti c; cbz x1, .+132
  for (unsigned N = 0; N != 32; ++N)
    Words.push_back(0x4ea01c00 | (N << 16) | (N << 5) | N);
  for (unsigned N = 0; N != 16; ++N)
    Words.push_back(0x2518e400 | N);
  Words.insert(Words.end(), {0x36000040, 0x25289000, kCPAReturn});
  auto Image = sveLeafImage(Words);
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto F = liftSVELeaf(Image);
  ASSERT_TRUE(F.AArch64SVEContextRestore);
  for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
    EXPECT_NE(Source.find("cbz x1, .+132"), std::string::npos);
    EXPECT_NE(Source.find("tbz w0,"), std::string::npos);
    compileSource(Source, Words, /*ExactText=*/true);
  }
  auto *Data = Image.Segments.front().Data.data();
  for (uint32_t Bad : {0xb4000401u, 0xb4000441u, 0xb4000661u, 0xb4ffffe1u}) {
    writeLE<uint32_t>(Data + 4, Bad);
    EXPECT_FALSE(recoverAArch64LinuxSVEBank(Image, kEntry, Words.size()));
  }
  writeLE<uint32_t>(Data + 4, Words[1]);
  writeLE<uint32_t>(Data + 4 * (Words.size() - 2), 0x25289020); // wrffr p1
  EXPECT_FALSE(recoverAArch64LinuxSVEBank(Image, kEntry, Words.size()));
}

TEST(AArch64PhysicalContext, SavesAndRestoresGeneralRegistersAtMachineWidth) {
  std::vector<uint32_t> Words{0xd503245f, 0x910003e8}; // bti c; mov x8,sp
  for (unsigned Reg = 19; Reg <= 27; Reg += 2)
    Words.push_back(0xa8810000 | ((Reg + 1) << 10) | Reg);
  Words.insert(Words.end(), {0xa881201d, 0xf900001e}); // save x29,sp,lr
  for (unsigned Reg = 19; Reg <= 27; Reg += 2)
    Words.push_back(0xa8c10020 | ((Reg + 1) << 10) | Reg);
  Words.insert(Words.end(), {0xa8c1203d, 0xf940003e, 0x9100011f, kCPAReturn});
  const auto F = liftSVELeaf(sveLeafImage(Words));
  ASSERT_TRUE(F.AArch64SVEContextRestore);
  for (const auto &Source : {highSource(F), llvmLeafSource(F, Words)}) {
    EXPECT_NE(Source.find("mov sp, x8"), std::string::npos);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos);
    compileSource(Source, Words, /*ExactText=*/true);
  }
  Words[2] = Words[9] = 0xd503201f; // skip x19/x20 in both banks
  EXPECT_FALSE(liftSVELeaf(sveLeafImage(Words)).AArch64SVEContextRestore);
}

TEST(AArch64PhysicalContext, ReservedRegisterLoadKeepsBothLinuxPatchArms) {
  constexpr uint32_t LoadX18 = 0xf9400012, ReadTagFaults = 0xd5385622;
  constexpr uint32_t PatchedRead = 0xd53cd082, Nop = 0xd503201f;
  constexpr unsigned Word = sizeof(uint32_t);
  constexpr auto Patch = kEntry + 2 * Word;
  constexpr auto Replacement = kEntry + 4 * Word;
  constexpr auto Table = Replacement + Word;
  auto Image = sveLeafImage(
      {LoadX18, Nop, ReadTagFaults, kCPAReturn, PatchedRead,
       static_cast<uint32_t>(Patch - Table),
       static_cast<uint32_t>(Replacement - (Table + Word)), 0x04040025});
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->TableStart = Table;
  Kernel->TableSize = 3 * Word;
  Image.AArch64LinuxKernel = Kernel;
  const auto F = liftSVELeaf(Image);
  ASSERT_TRUE(F.AArch64SVEContextRestore);
  const uint32_t Text[]{LoadX18, Nop, ReadTagFaults, kCPAReturn, PatchedRead};
  for (const auto &Source : {highSource(F), llvmLeafSource(F, Text)}) {
    EXPECT_NE(Source.find("ldr x18, [x0]"), std::string::npos);
    EXPECT_NE(Source.find(".inst 0xd5385622 // mrs x2, TFSRE0_EL1"),
              std::string::npos);
    EXPECT_NE(Source.find(".altinstructions"), std::string::npos);
    EXPECT_NE(Source.find(".hword 37"), std::string::npos);
    compileSource(Source, Text, /*ExactText=*/true);
  }
  writeLE<uint32_t>(
      Image.Segments.front().Data.data() + 4 * Word,
      0x58000020); // Linux replacements cannot copy literal loads.
  EXPECT_FALSE(liftSVELeaf(Image).AArch64SVEContextRestore);
  writeLE<uint32_t>(Image.Segments.front().Data.data() + 4 * Word, kCPAReturn);
  writeLE<uint32_t>(Image.Segments.front().Data.data() + 7 * Word, 0x0004004c);
  const auto Callback = liftSVELeaf(Image);
  ASSERT_TRUE(Callback.AArch64SVEContextRestore);
  for (const auto &Source : {highSource(Callback), llvmLeafSource(Callback)}) {
    EXPECT_NE(Source.find(".long __neverd_aarch64_code_"), std::string::npos);
    EXPECT_NE(Source.find(".byte 4, 0"), std::string::npos);
    compileSource(Source);
  }
  auto *Data = Image.Segments.front().Data.data();
  writeLE<uint32_t>(Data + 4 * Word, Nop);
  writeLE<uint32_t>(Data + 5 * Word,
                    static_cast<uint32_t>(Patch + Word - Table));
  writeLE<uint32_t>(Data + 7 * Word, 0x04040025);
  const auto PatchedReturn = liftSVELeaf(Image);
  ASSERT_TRUE(PatchedReturn.AArch64SVEContextRestore);
  for (const auto &Source :
       {highSource(PatchedReturn), llvmLeafSource(PatchedReturn)}) {
    EXPECT_NE(Source.find("b __neverd_aarch64_code_"), std::string::npos);
    compileSource(Source);
  }
}

TEST(AArch64PhysicalContext, KernelMatrixFrameKeepsCallsAndBackwardExit) {
  constexpr unsigned Word = sizeof(uint32_t);
  for (uint32_t Transfer :
       {0xe1000000u, 0xe1200000u, 0xe11f8000u, 0xe13f8000u}) {
    // The first RET is not the end, nor does the following type hash belong
    // to this frame. The machine call must not acquire a C matrix ABI.
    const uint32_t Text[]{0xa9bf7bfd, 0xb4000080, 0x94000006,
                          0xa8c17bfd, kCPAReturn, Transfer,
                          0x17fffffc, 0xdeadbeef, kCPAReturn};
    auto Image = sveLeafImage(Text);
    Image.addSymbol("matrix_context", kEntry, 8 * Word, true);
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Image.AArch64LinuxKernel = Kernel;
    EXPECT_FALSE(liftSVELeaf(Image).AArch64SVEContextRestore);
    Kernel->RoutineABIs.emplace(kEntry, AArch64LinuxRoutineABI::VoidFunction);
    const auto F = liftSVELeaf(Image);
    ASSERT_TRUE(F.AArch64SVEContextRestore);
    for (const auto &Source : {highSource(F), llvmLeafSource(F)}) {
      EXPECT_NE(Source.find("bl __neverd_aarch64_code_"), std::string::npos);
      EXPECT_NE(Source.find("b .-16"), std::string::npos);
      EXPECT_EQ(Source.find("deadbeef"), std::string::npos);
      compileSource(Source);
    }
    Kernel->JumpLabels.push_back(
        {kEntry + Word, kEntry + 5 * Word, 0, 0, false});
    EXPECT_FALSE(liftSVELeaf(Image).AArch64SVEContextRestore);
    Kernel->JumpLabels.clear();
    Image.BaseRelocations.push_back({kEntry + 5 * Word, 0});
    EXPECT_FALSE(liftSVELeaf(Image).AArch64SVEContextRestore);
  }
}

TEST(AArch64PhysicalContext, ForkContinuationPreservesPhysicalCallInputs) {
  constexpr unsigned Word = sizeof(uint32_t);
  const uint32_t Words[]{0x94000006, // bl entry+24
                         0xb4000073, // cbz x19, entry+16
                         0xaa1403e0, // mov x0,x20
                         0xd63f0260, // blr x19
                         0x14000004, // b entry+32
                         0,          kCPAReturn, 0, kCPAReturn};
  auto Image = sveLeafImage(Words);
  Image.addSymbol("ret_from_fork", kEntry, 5 * Word, true);
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->RoutineABIs.emplace(kEntry,
                              AArch64LinuxRoutineABI::TailBranchContinuation);
  Image.AArch64LinuxKernel = Kernel;
  const auto F = liftSVELeaf(Image);
  ASSERT_TRUE(F.AArch64SVEContextRestore);
  for (const auto &Source : {highSource(F), llvmLeafSource(F)}) {
    EXPECT_NE(Source.find("cbz x19, .+12"), std::string::npos);
    EXPECT_NE(Source.find("mov x0, x20"), std::string::npos);
    EXPECT_NE(Source.find("blr x19"), std::string::npos);
    EXPECT_NE(Source.find("bl __neverd_aarch64_code_"), std::string::npos);
    EXPECT_NE(Source.find("b __neverd_aarch64_code_"), std::string::npos);
    compileSource(Source);
  }
  Image.AArch64LinuxKernel.reset();
  EXPECT_FALSE(liftSVELeaf(Image).AArch64SVEContextRestore);
}

TEST(AArch64PhysicalContext, NonlocalCallDoesNotDonateTheCallersResult) {
  auto Image = sveLeafImage({kCPAReturn});
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Arch::AArch64));
  const auto Low = CFGBuilder().build(Image, Decode, kEntry, kFunction);
  const auto Ordinary = localRegisterEffect(Image, Low);
  ASSERT_FALSE(Ordinary.Unknown);
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->RoutineABIs.emplace(kEntry,
                              AArch64LinuxRoutineABI::TaskContextSwitch);
  Image.AArch64LinuxKernel = Kernel;
  const auto Switch = localRegisterEffect(Image, Low);
  EXPECT_TRUE(Switch.Unknown);
  EXPECT_TRUE(Switch.BodyUnknown);
  EXPECT_TRUE(Switch.ExitConstants.empty());
}

TEST(AArch64PhysicalContext, ParkedVectorKeepsOnlyItsOwnInstruction) {
  constexpr uint32_t BranchToEntry = 0x14000000;
  auto Image = sveLeafImage({BranchToEntry, 0});
  Image.addSymbol("el1_error_invalid", kEntry, 2 * sizeof(uint32_t), true);
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->RoutineABIs.emplace(kEntry,
                              AArch64LinuxRoutineABI::MachineContinuation);
  Image.AArch64LinuxKernel = Kernel;
  const auto Function = liftSVELeaf(Image);
  ASSERT_TRUE(Function.AArch64SVEContextRestore);
  const uint32_t Text[]{BranchToEntry};
  for (const auto &Source :
       {highSource(Function), llvmLeafSource(Function, Text)})
    compileSource(Source, Text, /*ExactText=*/true);
}

TEST(AArch64SVEVector, ConstantCopyDefinesTheWholePredicate) {
  auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  auto &Producer = Function.Blocks.front().Ops[kPredicateOperation];
  Producer = operation(NdOp::COPY, Producer.Output,
                       {constant(0, Producer.Output.Size)});
  EXPECT_EQ(validateAArch64SVEState(Function, Arch::AArch64), nullptr);
}

TEST(AArch64SVEVector, UnresolvedPACMCannotPreserveLocalState) {
  auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Function.Blocks.front().Ops.insert(
      Function.Blocks.front().Ops.begin() + kCopyOperation,
      intrinsic(Intrinsic::A64_PACMPending,
                temporary(kPAuthResultId, kScalarBytes),
                {constant(kEntry), constant(kBlockStride)}));
  expectStateRejected(Function);
}

TEST(AArch64SVEVector, SharedStateAdmissionRejectsUntypedTransport) {
  auto Loaded = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Loaded.Blocks.front().Ops[kVectorOperation] =
      operation(NdOp::LOAD, temporary(kVectorId), {Loaded.Params.front()});
  expectStateRejected(Loaded);
  auto Stored = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Stored.Blocks.front().Ops.insert(
      Stored.Blocks.front().Ops.end() - 1,
      operation(NdOp::STORE, {}, {Stored.Params.front(), temporary(kCopyId)}));
  expectStateRejected(Stored);
  auto Partial = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Partial.Blocks.front().Ops.insert(
      Partial.Blocks.front().Ops.end() - 1,
      operation(NdOp::SUBBYTES, temporary(kPartialId, kScalarBytes),
                {temporary(kCopyId), constant(0)}));
  expectStateRejected(Partial);
  auto Unspecified =
      vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Unspecified.Blocks.front().Ops[kCopyOperation].Inputs.front() =
      MedVar::makeUnspecified(kVectorBytes, Arch::AArch64);
  expectStateRejected(Unspecified);
  auto Mutable = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Mutable.SkippedSSA = true;
  expectStateRejected(Mutable);
}

TEST(AArch64SVEVector, MixedPhysicalAliasesWaitForExplicitBridge) {
  auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  MedVar Vector = temporary(kVectorId);
  Vector.Kind = MedVar::Reg;
  Vector.RegOff = kPhysicalZ0;
  Function.Blocks.front().Ops[kVectorOperation].Output = Vector;
  Function.Blocks.front().Ops[kCopyOperation].Inputs.front() = Vector;
  MedVar Neon = temporary(kNeonId, kNeonBytes);
  Neon.Kind = MedVar::Reg;
  Neon.RegOff = kPhysicalV0;
  Function.Blocks.front().Ops.insert(
      Function.Blocks.front().Ops.begin(),
      operation(NdOp::COPY, Neon, {constant(kIndexStart, kNeonBytes)}));
  expectStateRejected(Function);

  MedFunc Ordinary;
  Ordinary.Name = kFunction;
  Ordinary.ReturnType = NdType::makeInt(kScalarBytes, false);
  Ordinary.Blocks.emplace_back();
  Ordinary.Blocks.front().Id = 0;
  Ordinary.Blocks.front().Ops.push_back(
      operation(NdOp::COPY, Neon, {constant(kIndexStart, kNeonBytes)}));
  Ordinary.Blocks.front().Ops.push_back(
      operation(NdOp::RETURN, {}, {constant(kIndexStart)}));
  EXPECT_EQ(validateAArch64SVEState(Ordinary, Arch::AArch64), nullptr);
  llvm::LLVMContext Context;
  const auto Module =
      MedLLVMEmitter().emit({Ordinary}, Context, kFunction, Arch::AArch64);
  ASSERT_TRUE(Module);
  EXPECT_FALSE(llvm::verifyModule(*Module));
}

TEST(AArch64SVEVector, SharedStateAdmissionAllowsClosedCopiesAndLoopPhis) {
  for (const auto Mode :
       {Transport::Copy, Transport::Diamond, Transport::Loop}) {
    const auto Function = vectorFunction(kWideElement, kByteElement, Mode);
    EXPECT_EQ(validateAArch64SVEState(Function, Arch::AArch64), nullptr);
    EXPECT_NE(validateAArch64SVEState(Function, Arch::X64), nullptr);
  }
}

TEST(AArch64SVEVector, SharedStateAdmissionRejectsUnexecutedDefinitions) {
  for (const auto Opcode : {NdOp::BRANCH, NdOp::COND_BR, NdOp::RETURN}) {
    auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
    Function.Blocks.resize(kTwoBlocks);
    auto &Entry = Function.Blocks.front();
    auto &Exit = Function.Blocks.back();
    Exit.Id = kExitBlock;
    Exit.StartAddr = kEntry + kBlockStride;
    Exit.EndAddr = Exit.StartAddr + kBlockStride;
    Exit.Preds = {0};
    Entry.Succs = {kExitBlock};
    Exit.Ops.assign(Entry.Ops.end() - kConsumerAndReturn, Entry.Ops.end());
    Entry.Ops.erase(Entry.Ops.end() - kConsumerAndReturn, Entry.Ops.end());
    auto Early = operation(Opcode, {}, {constant(Exit.StartAddr)});
    if (Opcode == NdOp::COND_BR)
      Early.addInput(Function.Params.front());
    Entry.Ops.insert(Entry.Ops.begin(), Early);
    expectStateRejected(Function);
  }
  auto WrongSuccessors =
      vectorFunction(kWideElement, kByteElement, Transport::Copy);
  WrongSuccessors.Blocks.front().Succs.push_back(0);
  expectStateRejected(WrongSuccessors);
  auto Fallthrough =
      vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Fallthrough.Blocks.front().Ops.pop_back();
  expectStateRejected(Fallthrough);
}

TEST(AArch64SVEVector, SharedStateAdmissionBoundsProofResources) {
  auto Function = vectorFunction(kWideElement, kByteElement, Transport::Copy);
  Function.Blocks.resize(kExcessiveBlocks);
  EXPECT_STREQ(validateAArch64SVEState(Function, Arch::AArch64),
               kStateLimitText);
  expectStateRejected(Function);
}

TEST(AArch64SVEVector, SharedStateAdmissionRequiresActualBranchTarget) {
  auto Wrong = vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Wrong.Blocks.front().Ops.back().Inputs.front() = constant(kUnlistedTarget);
  expectStateRejected(Wrong);
  auto Dynamic = vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Dynamic.Blocks.front().Ops.back().Inputs.front() = Dynamic.Params.front();
  expectStateRejected(Dynamic);
  auto Branch = vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Branch.Blocks[kLoopBlock].Ops.back().Inputs.front() =
      constant(kUnlistedTarget);
  expectStateRejected(Branch);
  auto Zero = vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Zero.Blocks[kLoopBlock].StartAddr = 0;
  Zero.Blocks.front().Ops.back().Inputs.front() = constant(0);
  expectStateRejected(Zero);
  auto Duplicate =
      vectorFunction(kWideElement, kByteElement, Transport::Diamond);
  Duplicate.Blocks[kAlternateBlock].StartAddr =
      Duplicate.Blocks[kLoopBlock].StartAddr;
  expectStateRejected(Duplicate);
}

namespace {
MedFunc checkedVectorFunction(const CPACase &Case, bool Discard = false,
                              unsigned PredicateElement = kWideElement) {
  MedFunc F;
  F.Name = kCPAFunction;
  F.Entry = kEntry;
  F.ReturnType = NdType::makeInt(kScalarBytes, false);
  F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsInteger;
  F.Blocks.resize(1);
  auto &Block = F.Blocks.front();
  Block.Id = 0;
  Block.StartAddr = kEntry;
  Block.EndAddr = kEntry + kBlockStride;
  const auto Predicate = temporary(kPredicateId, kPredicateBytes);
  Block.Ops.push_back(intrinsic(Intrinsic::A64_SvePtrue, Predicate,
                                {constant(kVL2, kPatternBytes),
                                 constant(PredicateElement, kElementBytes)}));
  for (unsigned I = 0; I != 3; ++I)
    Block.Ops.push_back(
        intrinsic(Intrinsic::A64_SveIndex, temporary(kCPAInitialId + I),
                  {constant(kIndexStart + I), constant(kIndexStep),
                   constant(kWideElement, kElementBytes)}));
  const auto Checked = temporary(kCPAResultId);
  auto CPA = intrinsic(Case.Id, Checked, {});
  for (unsigned I = 0; I != Case.Count; ++I)
    CPA.addInput(Case.Predicates & (1u << I) ? Predicate
                                             : temporary(kCPAInitialId + I));
  CPA.addInput(constant(kWideElement, kElementBytes));
  Block.Ops.push_back(CPA);
  const auto Result = temporary(kResultId, kScalarBytes);
  Block.Ops.push_back(
      intrinsic(Intrinsic::A64_SveLastb, Result,
                {Predicate, Discard ? temporary(kCPAInitialId) : Checked,
                 constant(kWideElement, kElementBytes)}));
  Block.Ops.push_back(operation(NdOp::RETURN, {}, {Result}));
  return F;
}

void optimizeCheckedVectors(llvm::Module &Module) {
  llvm::LoopAnalysisManager Loops;
  llvm::FunctionAnalysisManager Functions;
  llvm::CGSCCAnalysisManager SCCs;
  llvm::ModuleAnalysisManager Modules;
  llvm::PassBuilder Builder;
  Builder.registerModuleAnalyses(Modules);
  Builder.registerCGSCCAnalyses(SCCs);
  Builder.registerFunctionAnalyses(Functions);
  Builder.registerLoopAnalyses(Loops);
  Builder.crossRegisterProxies(Loops, Functions, SCCs, Modules);
  auto Passes =
      Builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2);
  Passes.run(Module, Modules);
}
} // namespace

TEST(AArch64SVECPA, SixRawFormsRetainEveryOperandIncludingAliases) {
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Arch::AArch64));
  Decode.setStrict(true);
  for (const auto &Case : CPACases)
    for (bool Fast : {false, true}) {
      SCOPED_TRACE(Case.Word);
      std::array<uint8_t, kInstructionBytes> Bytes;
      writeLE<uint32_t>(Bytes.data(), Case.Word);
      DecodedInsn Instruction;
      ASSERT_EQ(Fast ? Decode.decodeOneForLift(Bytes.data(), Bytes.size(),
                                               kEntry, Instruction)
                     : Decode.decodeOne(Bytes.data(), Bytes.size(), kEntry,
                                        Instruction),
                Bytes.size());
      std::vector<LowOp> Ops;
      ASSERT_NO_THROW(Decode.liftToLow(Instruction, Ops));
      ASSERT_EQ(Ops.size(), 1u);
      const auto &Op = Ops.front();
      ASSERT_TRUE(lowAArch64SVECPAShapeIsValid(Op));
      EXPECT_EQ(Op.Inputs[0].Offset, static_cast<uint64_t>(Case.Id));
      EXPECT_EQ(Op.Output,
                NdVar::reg(a64reg::Z(Case.Destination), kVectorBytes));
      ASSERT_EQ(Op.NumInputs, Case.Count + 2);
      for (unsigned I = 0; I != Case.Count; ++I) {
        const bool Predicate = Case.Predicates & (1u << I);
        EXPECT_EQ(Op.Inputs[I + 1],
                  NdVar::reg(Predicate ? a64reg::P(Case.Sources[I])
                                       : a64reg::Z(Case.Sources[I]),
                             Predicate ? kPredicateBytes : kVectorBytes));
      }
      EXPECT_EQ(Op.Inputs[Op.NumInputs - 1],
                NdVar::cst(kWideElement, kElementBytes));
      EXPECT_TRUE(isSideeffectIntrinsic(Case.Id));
      for (unsigned I = 1; I <= Case.Count; ++I) {
        auto Bad = Op;
        Bad.Inputs[I] = NdVar::cst(0, Bad.Inputs[I].Size);
        EXPECT_FALSE(lowAArch64SVECPAShapeIsValid(Bad));
        Bad = Op;
        Bad.Inputs[I].Size = kCPANeonBytes;
        EXPECT_FALSE(lowAArch64SVECPAShapeIsValid(Bad));
      }
    }
}

TEST(AArch64SVECPA, LLVMAndHighCKeepRealInstructionsWithDeadResults) {
  for (unsigned C = 0; C != kCPAFormCount; ++C)
    for (bool Discard : {false, true}) {
      const auto &Case = CPACases[C];
      SCOPED_TRACE(Case.Word);
      const auto F = checkedVectorFunction(Case, Discard, kByteElement);
      ASSERT_EQ(validateAArch64SVEState(F, Arch::AArch64), nullptr);
      ASSERT_TRUE(verifyMedFunc(F, kFunction));
      for (bool Optimize : {false, true}) {
        llvm::LLVMContext Context;
        auto Module =
            MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
        ASSERT_TRUE(Module);
        ASSERT_FALSE(llvm::verifyModule(*Module));
        if (Optimize)
          optimizeCheckedVectors(*Module);
        bool Found = false;
        for (const auto &Block : *Module->getFunction(F.Name))
          for (const auto &Inst : Block)
            if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
              if (const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(
                      Call->getCalledOperand())) {
                Found = true;
                EXPECT_TRUE(Asm->hasSideEffects());
                EXPECT_EQ(Call->arg_size(), Case.Count);
                EXPECT_EQ(Asm->getConstraintString(),
                          Case.Predicates   ? kCPAMergingConstraints
                          : Case.Count == 2 ? kCPABinaryConstraints
                                            : kCPAMultiplyConstraints);
                EXPECT_EQ(Asm->getAsmString(),
                          llvm::formatv(kCPAAsmFormat, Case.EmittedWord).str());
                const auto *Type =
                    llvm::dyn_cast<llvm::ScalableVectorType>(Call->getType());
                ASSERT_TRUE(Type);
                EXPECT_EQ(Type->getElementCount().getKnownMinValue(),
                          kMinimumBytes / kWideElement);
                for (unsigned I = 0; I != Case.Count; ++I) {
                  const auto *Input = llvm::dyn_cast<llvm::ScalableVectorType>(
                      Call->getArgOperand(I)->getType());
                  ASSERT_TRUE(Input);
                  EXPECT_EQ(Input->getElementCount().getKnownMinValue(),
                            Case.Predicates & (1u << I)
                                ? kMinimumBytes
                                : kMinimumBytes / kWideElement);
                }
              }
        EXPECT_TRUE(Found);
        auto Object = Codegen().compile(*Module, Arch::AArch64,
                                        BinaryFormat::ELF, kTriple);
        ASSERT_TRUE(Object.Success);
        expectInstruction(llvm::StringRef(reinterpret_cast<const char *>(
                                              Object.ObjectData.data()),
                                          Object.ObjectData.size()),
                          Case.EmittedWord);
      }
      const auto Source = highSource(F);
      compileSource(Source, Case.EmittedWord);
    }
}

TEST(AArch64SVECPA, EveryStateInputNeedsCompleteLocalProvenance) {
  for (unsigned C = 0; C != kCPAFormCount; ++C) {
    const auto &Case = CPACases[C];
    const auto F = checkedVectorFunction(Case);
    const auto &Op = F.Blocks[0].Ops[kCPAInstructionIndex];
    ASSERT_TRUE(aarch64SVECPAMedShapeIsValid(Op));
    EXPECT_FALSE(endsCallArgumentSetup(Op));
    for (unsigned I = 1; I <= Case.Count; ++I) {
      auto Missing = F;
      Missing.Blocks[0].Ops[kCPAInstructionIndex].Inputs[I].Id += kCPAInitialId;
      expectStateRejected(Missing);
      auto BadWidth = F;
      auto &Bad = BadWidth.Blocks[0].Ops[kCPAInstructionIndex];
      Bad.Inputs[I].Size = kScalarBytes;
      EXPECT_FALSE(aarch64SVECPAMedShapeIsValid(Bad));
      EXPECT_TRUE(endsCallArgumentSetup(Bad));
      expectStateRejected(BadWidth);
      auto Literal = F;
      auto &Input = Literal.Blocks[0].Ops[kCPAInstructionIndex].Inputs[I];
      Input = constant(0, Input.Size);
      expectStateRejected(Literal);
    }
    auto BadElement = F;
    BadElement.Blocks[0].Ops[kCPAInstructionIndex].Inputs[Op.NumInputs - 1] =
        constant(kByteElement, kElementBytes);
    expectStateRejected(BadElement);
    auto Extra = F;
    Extra.Blocks[0].Ops[kCPAInstructionIndex].addInput(constant(0));
    expectStateRejected(Extra);
    auto MissingOutput = F;
    MissingOutput.Blocks[0].Ops[kCPAInstructionIndex].Output = {};
    expectStateRejected(MissingOutput);
  }
}

TEST(AArch64SVECPA, HighCAssemblyTemporariesCannotCaptureInputs) {
  for (unsigned C = 0; C != kCPAFormCount; ++C) {
    const auto &Case = CPACases[C];
    const auto CPA = aarch64_sve::cpaOperation(Case.Id);
    ASSERT_TRUE(CPA);
    std::vector<std::string> Args = {kCPAFirstArg, kCPASecondArg};
    if (Case.Count == 3)
      Args.push_back(kCPAThirdArg);
    if (Case.Predicates)
      Args = {kCPAPredicateArg, kCPAFirstArg, kCPASecondArg};
    const auto Text = aarch64SVECPAC(*CPA, Args);
    compileSource(llvm::formatv(kCPAStandaloneSource, Text).str(),
                  Case.EmittedWord);
  }
}

TEST(AArch64SVECPA, RawLocalFunctionsSurviveCFGAndSSA) {
  for (unsigned C = 0; C != kCPAFormCount; ++C) {
    const auto &Case = CPACases[C];
    const uint32_t Words[] = {
#define NEVERD_SVE_CPA_SETUP(Word) Word,
#include "AArch64SVECPAFixtures.def"
        Case.Word,
        Case.Destination == kCPAMaximumRegister ? kCPALastFinal : kCPALastFirst,
        kCPAReturn};
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Segment Text;
    Text.VA = kEntry;
    Text.Size = Text.FileSz = sizeof(Words);
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.resize(sizeof(Words));
    for (size_t I = 0; I != std::size(Words); ++I)
      writeLE<uint32_t>(Text.Data.data() + I * kInstructionBytes, Words[I]);
    Image.Segments.push_back(std::move(Text));
    Decoder Decode;
    ASSERT_TRUE(Decode.init(Arch::AArch64));
    Decode.setStrict(true);
    auto Low = CFGBuilder().build(Image, Decode, kEntry, kCPAFunction);
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::ELF);
    ASSERT_EQ(validateAArch64SVEState(Med, Arch::AArch64), nullptr);
    llvm::LLVMContext Context;
    auto Module =
        MedLLVMEmitter().emit({Med}, Context, kFunction, Arch::AArch64);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module));
    optimizeCheckedVectors(*Module);
    const auto Object =
        Codegen().compile(*Module, Arch::AArch64, BinaryFormat::ELF, kTriple);
    ASSERT_TRUE(Object.Success);
    expectInstruction(llvm::StringRef(reinterpret_cast<const char *>(
                                          Object.ObjectData.data()),
                                      Object.ObjectData.size()),
                      Case.EmittedWord);
    compileSource(highSource(Med), Case.EmittedWord);
  }
}

TEST(AArch64SVECPA, CheckedResultsRetainWholeCopyDiamondAndLoopTransport) {
  for (unsigned C = 0; C != kCPAFormCount; ++C)
    for (auto Mode : {Transport::Copy, Transport::Diamond, Transport::Loop}) {
      const auto &Case = CPACases[C];
      auto F = vectorFunction(kWideElement, kWideElement, Mode);
      auto &Block = F.Blocks[Mode == Transport::Loop ? kLoopBlock : 0];
      const unsigned Producer = Mode == Transport::Loop ? 0 : kVectorOperation;
      auto &Seed = Block.Ops[Producer];
      const auto Output = Seed.Output;
      Seed.Output = temporary(kCPAInitialId);
      auto CPA = intrinsic(Case.Id, Output, {});
      for (unsigned I = 0; I != Case.Count; ++I)
        CPA.addInput(Case.Predicates & (1u << I)
                         ? temporary(kPredicateId, kPredicateBytes)
                     : Mode == Transport::Loop && I == 0 ? temporary(kCopyId)
                                                         : Seed.Output);
      CPA.addInput(constant(kWideElement, kElementBytes));
      Block.Ops.insert(Block.Ops.begin() + Producer + 1, CPA);
      ASSERT_EQ(validateAArch64SVEState(F, Arch::AArch64), nullptr);
      llvm::LLVMContext Context;
      auto Module =
          MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module));
      compileSource(highSource(F), Case.EmittedWord);
    }
}

TEST(AArch64SVECPA, RenderersRejectMalformedAndCrossTargetContracts) {
  for (unsigned C = 0; C != kCPAFormCount; ++C) {
    const auto &Case = CPACases[C];
    std::vector<std::string> Args(Case.Count, kCPAFirstArg);
    std::vector<uint16_t> Widths(Case.Count, kVectorBytes);
    for (unsigned I = 0; I != Case.Count; ++I)
      if (Case.Predicates & (1u << I)) {
        Args[I] = kCPAPredicateArg;
        Widths[I] = kPredicateBytes;
      }
    Args.emplace_back(kWideElementC);
    Widths.push_back(kElementBytes);
    bool Intrinsics = false;
    EXPECT_FALSE(renderIntrinsicCall(Case.Id, Arch::AArch64, Args, kVectorBytes,
                                     Intrinsics, true, Widths)
                     .empty());
    EXPECT_THROW(renderIntrinsicCall(Case.Id, Arch::X64, Args, kVectorBytes,
                                     Intrinsics, true, Widths),
                 std::invalid_argument);
    for (unsigned I = 0; I != Widths.size(); ++I) {
      auto Invalid = Widths;
      Invalid[I] = kCPANeonBytes;
      EXPECT_THROW(renderIntrinsicCall(Case.Id, Arch::AArch64, Args,
                                       kVectorBytes, Intrinsics, true, Invalid),
                   std::invalid_argument);
    }
    EXPECT_THROW(renderIntrinsicCall(Case.Id, Arch::AArch64, Args, 0,
                                     Intrinsics, true, Widths),
                 std::invalid_argument);
  }
}

TEST(AArch64SVECPA, DiscardedHighIRCallsStillExecuteTheCheck) {
  for (unsigned C = 0; C != kCPAFormCount; ++C) {
    const auto &Case = CPACases[C];
    auto High = MedToHighConverter().convert(checkedVectorFunction(Case, true),
                                             Arch::AArch64);
    bool Found = false;
    walkStmts(High.Body, [&](HighStmt &Statement) {
      if (!Statement.Val || Statement.Val->Kind != ExprKind::Call ||
          Statement.Val->IntrinsicId != Case.Id)
        return;
      Found = true;
      Statement.Kind = StmtKind::ExprStmt;
      Statement.Dst.reset();
    });
    ASSERT_TRUE(Found);
    CEmitterOptions Options;
    Options.TheArch = Arch::AArch64;
    Options.EmitComments = false;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({High}, Out, Options));
    compileSource(Source, Case.EmittedWord);
  }
}

namespace {
#define NEVERD_SVE_PREFIX_FIXTURE(Type, Name, Value)                           \
  constexpr Type Name = Value;
#include "AArch64SVEPrefixFixtures.def"

struct PrefixCase {
  uint32_t Word;
  uint32_t Follower;
  Intrinsic Id;
  unsigned Destination;
  unsigned Source;
  unsigned Predicate;
  uint32_t MachineWord;
};

constexpr PrefixCase PrefixCases[] = {
#define NEVERD_SVE_PREFIX_PAIR(Word, Follower, Id, Dst, Src, Pred, Machine)    \
  {Word, Follower, Intrinsic::Id, Dst, Src, Pred, Machine},
#include "AArch64SVEPrefixFixtures.def"
};

enum class PrefixDecodeMode { Full, Fast, Light };

int decodePrefix(Decoder &Decode, PrefixDecodeMode Mode, const uint8_t *Bytes,
                 size_t Length, va_t Address, DecodedInsn &Instruction) {
  switch (Mode) {
  case PrefixDecodeMode::Full:
    return Decode.decodeOne(Bytes, Length, Address, Instruction);
  case PrefixDecodeMode::Fast:
    return Decode.decodeOneForLift(Bytes, Length, Address, Instruction);
  case PrefixDecodeMode::Light:
    return Decode.decodeOneLight(Bytes, Length, Address, Instruction);
  }
  return 0;
}

MedFunc prefixedVectorFunction(Intrinsic Id, unsigned PredicateElement) {
  auto F = checkedVectorFunction(CPACases[kPrefixTestPredCPA], false,
                                 PredicateElement);
  F.Name = kPrefixTestFunction;
  auto &Ops = F.Blocks.front().Ops;
  auto &Consumer = Ops[kCPAInstructionIndex];
  const auto Result = temporary(kPrefixTestValueId);
  auto Prefix =
      intrinsic(Id, Result, {Consumer.Inputs[1], temporary(kCPAInitialId)});
  if (Id == Intrinsic::A64_SveMovprfxMerge)
    Prefix.addInput(Consumer.Inputs[kPrefixTestMergeIndex]);
  Prefix.addInput(constant(kWideElement, kElementBytes));
  Consumer.Inputs[kPrefixTestMergeIndex] = Result;
  Ops.insert(Ops.begin() + kCPAInstructionIndex, Prefix);
  return F;
}

BinaryImage prefixImage(const PrefixCase &Case, bool BranchIntoConsumer) {
  std::vector<uint32_t> Words = {
#define NEVERD_SVE_CPA_SETUP(Word) Word,
#include "AArch64SVECPAFixtures.def"
#define NEVERD_SVE_PREFIX_SETUP(Word) Word,
#include "AArch64SVEPrefixFixtures.def"
  };
  if (BranchIntoConsumer)
    Words.push_back(kPrefixTestDirectBranch);
  Words.insert(
      Words.end(),
      {Case.Word, Case.Follower,
       Case.Destination == kCPAMaximumRegister ? kCPALastFinal : kCPALastFirst,
       kCPAReturn});
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Text;
  Text.VA = kEntry;
  Text.Size = Text.FileSz = Words.size() * kInstructionBytes;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.FileSz);
  for (size_t I = 0; I != Words.size(); ++I)
    writeLE<uint32_t>(Text.Data.data() + I * kInstructionBytes, Words[I]);
  Image.Segments.push_back(std::move(Text));
  return Image;
}
} // namespace

TEST(AArch64SVEPrefix, ThreeFormsKeepIndependentCopyAndInactiveOperands) {
  for (const auto &Case : PrefixCases)
    for (const auto Mode : {PrefixDecodeMode::Full, PrefixDecodeMode::Fast,
                            PrefixDecodeMode::Light}) {
      SCOPED_TRACE(Case.Word);
      SCOPED_TRACE(Case.Follower);
      Decoder Decode;
      ASSERT_TRUE(Decode.init(Arch::AArch64));
      std::array<uint8_t, kPrefixTestPairBytes> Bytes;
      writeLE<uint32_t>(Bytes.data(), Case.Word);
      writeLE<uint32_t>(Bytes.data() + kInstructionBytes, Case.Follower);
      DecodedInsn Instruction;
      ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), kEntry,
                             Instruction),
                kInstructionBytes);
      ASSERT_TRUE(Instruction.AArch64Prefix);
      EXPECT_EQ(Instruction.AArch64Prefix->Prefix, Case.Word);
      EXPECT_EQ(Instruction.AArch64Prefix->Follower, Case.Follower);
      std::vector<LowOp> Ops;
      ASSERT_NO_THROW(Decode.liftToLow(Instruction, Ops));
      ASSERT_EQ(Ops.size(), 1u);
      const auto &Op = Ops.front();
      const auto Destination =
          NdVar::reg(a64reg::Z(Case.Destination), kVectorBytes);
      const auto Source = NdVar::reg(a64reg::Z(Case.Source), kVectorBytes);
      EXPECT_EQ(Op.Addr, kEntry);
      EXPECT_EQ(Op.Output, Destination);
      if (Case.Id == Intrinsic::_Count) {
        EXPECT_EQ(Op.Opcode, NdOp::COPY);
        ASSERT_EQ(Op.NumInputs, 1u);
        EXPECT_EQ(Op.Inputs[0], Source);
      } else {
        ASSERT_TRUE(lowAArch64SVEPrefixShapeIsValid(Op));
        EXPECT_EQ(Op.Inputs[0].Offset, static_cast<uint64_t>(Case.Id));
        EXPECT_EQ(Op.Inputs[1],
                  NdVar::reg(a64reg::P(Case.Predicate), kPredicateBytes));
        EXPECT_EQ(Op.Inputs[2], Source);
        if (Case.Id == Intrinsic::A64_SveMovprfxMerge)
          EXPECT_EQ(Op.Inputs[3], Destination);
        EXPECT_EQ(Op.Inputs[Op.NumInputs - 1],
                  NdVar::cst(kWideElement, kElementBytes));
        for (unsigned I = 1; I + 1 < Op.NumInputs; ++I) {
          auto Bad = Op;
          Bad.Inputs[I].Size = kCPANeonBytes;
          EXPECT_FALSE(lowAArch64SVEPrefixShapeIsValid(Bad));
          Bad = Op;
          Bad.Inputs[I] = NdVar::cst(0, Bad.Inputs[I].Size);
          EXPECT_FALSE(lowAArch64SVEPrefixShapeIsValid(Bad));
        }
      }
    }
}

TEST(AArch64SVEPrefix, InvalidPairsFailBeforePublishingEvenInPermissiveMode) {
  const std::array<uint32_t, 2> Cases[] = {
#define NEVERD_SVE_PREFIX_REJECT(Word, Follower) {Word, Follower},
#include "AArch64SVEPrefixFixtures.def"
  };
  for (const auto &Case : Cases)
    for (const auto Mode : {PrefixDecodeMode::Full, PrefixDecodeMode::Fast,
                            PrefixDecodeMode::Light})
      for (bool Strict : {false, true}) {
        SCOPED_TRACE(Case[0]);
        SCOPED_TRACE(Case[1]);
        Decoder Decode;
        ASSERT_TRUE(Decode.init(Arch::AArch64));
        Decode.setStrict(Strict);
        std::array<uint8_t, kPrefixTestPairBytes> Bytes;
        for (size_t I = 0; I != Case.size(); ++I)
          writeLE<uint32_t>(Bytes.data() + I * kInstructionBytes, Case[I]);
        DecodedInsn Instruction;
        ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), kEntry,
                               Instruction),
                  kInstructionBytes);
        std::vector<LowOp> Ops(1);
        Ops.front().Opcode = NdOp::RETURN;
        EXPECT_THROW(Decode.liftToLow(Instruction, Ops), UnliftedInstruction);
        ASSERT_EQ(Ops.size(), 1u);
        EXPECT_EQ(Ops.front().Opcode, NdOp::RETURN);
      }
}

TEST(AArch64SVEPrefix, FollowerEvidenceBelongsOnlyToTheDecodedOccurrence) {
  const auto &Case = PrefixCases[0];
  std::array<uint8_t, kPrefixTestPairBytes> Bytes;
  writeLE<uint32_t>(Bytes.data(), Case.Word);
  writeLE<uint32_t>(Bytes.data() + kInstructionBytes, Case.Follower);
  for (const auto Mode : {PrefixDecodeMode::Full, PrefixDecodeMode::Fast,
                          PrefixDecodeMode::Light}) {
    Decoder Decode;
    ASSERT_TRUE(Decode.init(Arch::AArch64));
    DecodedInsn Instruction;
    for (size_t Length = kInstructionBytes; Length < Bytes.size(); ++Length) {
      ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), kEntry,
                             Instruction),
                kInstructionBytes);
      ASSERT_TRUE(Instruction.AArch64Prefix);
      ASSERT_EQ(
          decodePrefix(Decode, Mode, Bytes.data(), Length, kEntry, Instruction),
          kInstructionBytes);
      EXPECT_FALSE(Instruction.AArch64Prefix);
      std::vector<LowOp> Ops;
      EXPECT_THROW(Decode.liftToLow(Instruction, Ops), UnliftedInstruction);
      EXPECT_TRUE(Ops.empty());
    }
    ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), kEntry,
                           Instruction),
              kInstructionBytes);
    ASSERT_TRUE(Instruction.AArch64Prefix);
    EXPECT_EQ(decodePrefix(Decode, Mode, Bytes.data(), 0, kEntry, Instruction),
              0);
    EXPECT_FALSE(Instruction.AArch64Prefix);
    for (va_t Address : {kEntry + 1, kPrefixTestOverflowPC}) {
      ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), Address,
                             Instruction),
                kInstructionBytes);
      std::vector<LowOp> Ops;
      EXPECT_THROW(Decode.liftToLow(Instruction, Ops), UnliftedInstruction);
      EXPECT_TRUE(Ops.empty());
    }
  }
}

TEST(AArch64SVEPrefix, PredicatedDataflowSelectsCanonicalDoublewordLanes) {
  for (const auto Id :
       {Intrinsic::A64_SveMovprfxZero, Intrinsic::A64_SveMovprfxMerge})
    for (const auto Element : Widths) {
      const auto F = prefixedVectorFunction(Id, Element);
      const auto &Prefix = F.Blocks.front().Ops[kCPAInstructionIndex];
      ASSERT_TRUE(aarch64SVEPrefixMedShapeIsValid(Prefix));
      EXPECT_FALSE(endsCallArgumentSetup(Prefix));
      ASSERT_EQ(validateAArch64SVEState(F, Arch::AArch64), nullptr);
      llvm::LLVMContext Context;
      auto Module =
          MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module));
      bool Found = false;
      for (const auto &Block : *Module->getFunction(F.Name))
        for (const auto &Inst : Block)
          if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Inst)) {
            if (!Select->getName().starts_with(kPrefixTestSelectName))
              continue;
            Found = true;
            const auto *Type =
                llvm::dyn_cast<llvm::ScalableVectorType>(Select->getType());
            ASSERT_TRUE(Type);
            EXPECT_EQ(Type->getElementCount().getKnownMinValue(),
                      kMinimumBytes / kWideElement);
            EXPECT_TRUE(Type->getElementType()->isIntegerTy(kWideElement * 8));
            const auto *Inactive =
                llvm::dyn_cast<llvm::Constant>(Select->getFalseValue());
            EXPECT_EQ(Inactive && Inactive->isNullValue(),
                      Id == Intrinsic::A64_SveMovprfxZero);
          }
      EXPECT_TRUE(Found);
      optimizeCheckedVectors(*Module);
      const auto Object =
          Codegen().compile(*Module, Arch::AArch64, BinaryFormat::ELF, kTriple);
      ASSERT_TRUE(Object.Success);
      expectInstruction(llvm::StringRef(reinterpret_cast<const char *>(
                                            Object.ObjectData.data()),
                                        Object.ObjectData.size()),
                        CPACases[kPrefixTestPredCPA].EmittedWord);
      const auto Source = highSource(F);
      EXPECT_NE(Source.find(kPrefixTestSelectC), std::string::npos);
      EXPECT_EQ(Source.find(kPrefixTestZeroC) != std::string::npos,
                Id == Intrinsic::A64_SveMovprfxZero);
      compileSource(Source, CPACases[kPrefixTestPredCPA].EmittedWord);
    }
}

TEST(AArch64SVEPrefix, EveryPredicatedInputRequiresWholeLocalProvenance) {
  for (const auto Id :
       {Intrinsic::A64_SveMovprfxZero, Intrinsic::A64_SveMovprfxMerge}) {
    const auto F = prefixedVectorFunction(Id, kByteElement);
    const auto &Op = F.Blocks[0].Ops[kCPAInstructionIndex];
    for (unsigned I = 1; I + 1 < Op.NumInputs; ++I) {
      auto Missing = F;
      Missing.Blocks[0].Ops[kCPAInstructionIndex].Inputs[I].Id +=
          kPrefixTestValueId;
      expectStateRejected(Missing);
      auto BadWidth = F;
      auto &Bad = BadWidth.Blocks[0].Ops[kCPAInstructionIndex];
      Bad.Inputs[I].Size = kCPANeonBytes;
      EXPECT_FALSE(aarch64SVEPrefixMedShapeIsValid(Bad));
      EXPECT_TRUE(endsCallArgumentSetup(Bad));
      expectStateRejected(BadWidth);
      auto Literal = F;
      auto &Input = Literal.Blocks[0].Ops[kCPAInstructionIndex].Inputs[I];
      Input = constant(0, Input.Size);
      expectStateRejected(Literal);
    }
    auto Element = F;
    Element.Blocks[0].Ops[kCPAInstructionIndex].Inputs[Op.NumInputs - 1] =
        constant(kByteElement, kElementBytes);
    expectStateRejected(Element);
    auto Arity = F;
    Arity.Blocks[0].Ops[kCPAInstructionIndex].addInput(constant(0));
    expectStateRejected(Arity);
    auto Output = F;
    Output.Blocks[0].Ops[kCPAInstructionIndex].Output = {};
    expectStateRejected(Output);
  }
}

TEST(AArch64SVEPrefix, RawPairsSurviveCFGAndDirectEntryToTheirConsumer) {
  for (const auto &Case : PrefixCases)
    for (bool Branch : {false, true}) {
      if (Branch && Case.Source == Case.Destination)
        continue;
      SCOPED_TRACE(Case.Word);
      SCOPED_TRACE(Case.Follower);
      const auto Image = prefixImage(Case, Branch);
      Decoder Decode;
      ASSERT_TRUE(Decode.init(Arch::AArch64));
      const auto Low =
          CFGBuilder().build(Image, Decode, kEntry, kPrefixTestFunction);
      ASSERT_TRUE(Low.UnsupportedInstructionAddresses.empty());
      LowToMedConverter Converter;
      Converter.setBinaryImage(&Image);
      const auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::ELF);
      ASSERT_EQ(validateAArch64SVEState(Med, Arch::AArch64), nullptr);
      if (Branch) {
        bool DistinctInputs = false;
        for (const auto &Block : Med.Blocks)
          for (const auto &Phi : Block.Phis)
            if (Phi.Output.Size == kVectorBytes && Phi.Args.size() == 2)
              DistinctInputs |= Phi.Args[0].second != Phi.Args[1].second;
        EXPECT_TRUE(DistinctInputs);
      }
      llvm::LLVMContext Context;
      auto Module =
          MedLLVMEmitter().emit({Med}, Context, kFunction, Arch::AArch64);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module));
      optimizeCheckedVectors(*Module);
      const auto Object =
          Codegen().compile(*Module, Arch::AArch64, BinaryFormat::ELF, kTriple);
      ASSERT_TRUE(Object.Success);
      expectInstruction(llvm::StringRef(reinterpret_cast<const char *>(
                                            Object.ObjectData.data()),
                                        Object.ObjectData.size()),
                        Case.MachineWord);
      compileSource(highSource(Med), Case.MachineWord);
    }
}

TEST(AArch64SVEPrefix, IsolatedLiftersAndTruncatedFunctionsDoNotInventPairs) {
  for (const auto &Case : PrefixCases) {
    auto Image = prefixImage(Case, false);
    auto &Text = Image.Segments.front();
    const size_t PrefixOffset = Text.Data.size() - 2 * kPrefixTestPairBytes;
    Decoder Decode;
    ASSERT_TRUE(Decode.init(Arch::AArch64));
    DecodedInsn Instruction;
    ASSERT_EQ(Decode.decodeOne(Text.Data.data() + PrefixOffset,
                               kPrefixTestPairBytes, kEntry + PrefixOffset,
                               Instruction),
              kInstructionBytes);
    std::vector<LowOp> Ops;
    AArch64Lifter Lifter(Arch::AArch64);
    EXPECT_THROW(Lifter.lift(Instruction.Raw, Ops), UnliftedInstruction);
    EXPECT_TRUE(Ops.empty());

    Text.Data.resize(PrefixOffset + kInstructionBytes);
    Text.Size = Text.FileSz = Text.Data.size();
    const auto Low =
        CFGBuilder().build(Image, Decode, kEntry, kPrefixTestFunction);
    ASSERT_EQ(Low.UnsupportedInstructionAddresses.size(), 1u);
    EXPECT_EQ(Low.UnsupportedInstructionAddresses.front(),
              kEntry + PrefixOffset);
  }
}

TEST(AArch64SVEPrefix, CRenderersRejectMalformedAndCrossTargetContracts) {
  for (const auto Id :
       {Intrinsic::A64_SveMovprfxZero, Intrinsic::A64_SveMovprfxMerge}) {
    std::vector<std::string> Args{kCPAPredicateArg, kCPAFirstArg};
    std::vector<uint16_t> Widths{kPredicateBytes, kVectorBytes};
    if (Id == Intrinsic::A64_SveMovprfxMerge) {
      Args.emplace_back(kCPASecondArg);
      Widths.push_back(kVectorBytes);
    }
    Args.emplace_back(kWideElementC);
    Widths.push_back(kElementBytes);
    bool Intrinsics = false;
    EXPECT_FALSE(renderIntrinsicCall(Id, Arch::AArch64, Args, kVectorBytes,
                                     Intrinsics, true, Widths)
                     .empty());
    EXPECT_TRUE(Intrinsics);
    EXPECT_THROW(renderIntrinsicCall(Id, Arch::X64, Args, kVectorBytes,
                                     Intrinsics, true, Widths),
                 std::invalid_argument);
    for (unsigned I = 0; I != Widths.size(); ++I) {
      auto Invalid = Widths;
      Invalid[I] = kCPANeonBytes;
      EXPECT_THROW(renderIntrinsicCall(Id, Arch::AArch64, Args, kVectorBytes,
                                       Intrinsics, true, Invalid),
                   std::invalid_argument);
    }
    EXPECT_THROW(renderIntrinsicCall(Id, Arch::AArch64, Args, 0, Intrinsics,
                                     true, Widths),
                 std::invalid_argument);
  }
}

TEST(AArch64SVEPrefix, PredicatedCopiesRetainWholeCopyDiamondAndLoopTransport) {
  for (const auto Id :
       {Intrinsic::A64_SveMovprfxZero, Intrinsic::A64_SveMovprfxMerge})
    for (auto Mode : {Transport::Copy, Transport::Diamond, Transport::Loop}) {
      auto F = vectorFunction(kWideElement, kWideElement, Mode);
      auto &Block = F.Blocks[Mode == Transport::Loop ? kLoopBlock : 0];
      const unsigned Producer = Mode == Transport::Loop ? 0 : kVectorOperation;
      auto &Seed = Block.Ops[Producer];
      const auto Output = Seed.Output;
      Seed.Output = temporary(kPrefixTestValueId);
      auto Prefix = intrinsic(
          Id, Output, {temporary(kPredicateId, kPredicateBytes), Seed.Output});
      if (Id == Intrinsic::A64_SveMovprfxMerge)
        Prefix.addInput(Mode == Transport::Loop ? temporary(kCopyId)
                                                : Seed.Output);
      Prefix.addInput(constant(kWideElement, kElementBytes));
      Block.Ops.insert(Block.Ops.begin() + Producer + 1, Prefix);
      ASSERT_EQ(validateAArch64SVEState(F, Arch::AArch64), nullptr);
      llvm::LLVMContext Context;
      auto Module =
          MedLLVMEmitter().emit({F}, Context, kFunction, Arch::AArch64);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module));
      compileSource(highSource(F));
    }
}

TEST(AArch64SVEPrefix, CopiedDecodeRecordsCannotBorrowAReusedInstruction) {
  enum class Replacement { Address, Word, Opcode };
  for (const auto Mode : {PrefixDecodeMode::Full, PrefixDecodeMode::Fast,
                          PrefixDecodeMode::Light})
    for (const auto Change :
         {Replacement::Address, Replacement::Word, Replacement::Opcode}) {
      const auto &Case = PrefixCases[0];
      std::array<uint8_t, kPrefixTestPairBytes> Bytes;
      writeLE<uint32_t>(Bytes.data(), Case.Word);
      writeLE<uint32_t>(Bytes.data() + kInstructionBytes, Case.Follower);
      Decoder Decode;
      ASSERT_TRUE(Decode.init(Arch::AArch64));
      DecodedInsn Original, New;
      ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), kEntry,
                             Original),
                kInstructionBytes);
      ASSERT_TRUE(Original.AArch64Prefix);
      va_t Address = kEntry;
      if (Change == Replacement::Address)
        Address += kInstructionBytes;
      else if (Change == Replacement::Word)
        writeLE<uint32_t>(Bytes.data(),
                          PrefixCases[std::size(PrefixCases) - 1].Word);
      else
        writeLE<uint32_t>(Bytes.data(), Case.Follower);
      ASSERT_EQ(
          decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), Address, New),
          kInstructionBytes);
      std::vector<LowOp> Ops;
      EXPECT_THROW(Decode.liftToLow(Original, Ops), UnliftedInstruction);
      EXPECT_TRUE(Ops.empty());
      EXPECT_NO_THROW(Decode.liftToLow(New, Ops));
      EXPECT_FALSE(Ops.empty());
    }
}

TEST(AArch64SVEPrefix, MissingDetailFailsBeforePublishing) {
  for (const auto &Case : PrefixCases)
    for (const auto Mode : {PrefixDecodeMode::Full, PrefixDecodeMode::Fast,
                            PrefixDecodeMode::Light})
      for (bool Strict : {false, true}) {
        SCOPED_TRACE(Case.Word);
        Decoder Decode;
        ASSERT_TRUE(Decode.init(Arch::AArch64));
        Decode.setStrict(Strict);
        std::array<uint8_t, kPrefixTestPairBytes> Bytes;
        writeLE<uint32_t>(Bytes.data(), Case.Word);
        writeLE<uint32_t>(Bytes.data() + kInstructionBytes, Case.Follower);
        DecodedInsn Instruction;
        ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(), kEntry,
                               Instruction),
                  kInstructionBytes);
        ASSERT_TRUE(Instruction.AArch64Prefix);
        auto Raw = *Instruction.Raw;
        Raw.detail = nullptr;
        auto Missing = Instruction;
        Missing.Raw = &Raw;
        std::vector<LowOp> Ops(1);
        Ops.front().Opcode = NdOp::RETURN;
        EXPECT_THROW(Decode.liftToLow(Missing, Ops), UnliftedInstruction);
        ASSERT_EQ(Ops.size(), 1u);
        EXPECT_EQ(Ops.front().Opcode, NdOp::RETURN);
        AArch64Lifter Lifter(Arch::AArch64);
        Lifter.setStrict(Strict);
        EXPECT_THROW(Lifter.lift(&Raw, Ops, false, Case.Follower),
                     UnliftedInstruction);
        ASSERT_EQ(Ops.size(), 1u);
        EXPECT_EQ(Ops.front().Opcode, NdOp::RETURN);
        for (bool Detail : {false, true}) {
          Decode.setDetail(Detail);
          Decode.setText(!Detail);
          ASSERT_EQ(decodePrefix(Decode, Mode, Bytes.data(), Bytes.size(),
                                 kEntry, Instruction),
                    kInstructionBytes);
          EXPECT_FALSE(Instruction.AArch64Prefix);
          EXPECT_THROW(Decode.liftToLow(Instruction, Ops), UnliftedInstruction);
          ASSERT_EQ(Ops.size(), 1u);
          EXPECT_EQ(Ops.front().Opcode, NdOp::RETURN);
        }
      }
}
