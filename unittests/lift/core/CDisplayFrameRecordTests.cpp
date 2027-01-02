//===- CDisplayFrameRecordTests.cpp - Source pointer types ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Source pointer and C record display regression cases.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/HighC/HighCWriter.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionEncoding.h"

#include "llvm/IR/IRBuilder.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"

#include <limits>
#include <map>

namespace {
using namespace neverd;

class RecordContext : public NullDebugContext {
public:
  TypeRef Record;
  explicit RecordContext(bool MissingFieldTypes = false,
                         std::string Name = "DISPLAY_RECORD",
                         uint16_t Size = 16, uint16_t Alignment = 8)
      : Record(NdType::makeNamedRecord(std::move(Name), Size)) {
    Record->FieldDisplayNames = {"first", "second"};
    Record->FieldDisplayOffsets = {0, 8};
    Record->FieldDisplayTypes = {NdType::makeInt(8, false),
                                 NdType::makeInt(8, false)};
    Record->FieldDisplayAlignment = Alignment;
    if (MissingFieldTypes)
      Record->FieldDisplayTypes = {nullptr, nullptr};
  }
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    if (Name != "borrow_record" && Name != "opaque_frame")
      return std::nullopt;
    FunctionSym F;
    F.Name = Name.str();
    F.ReturnType = NdType::makeVoid();
    F.Params = {{"value", Name == "borrow_record" ? NdType::makePtr(Record)
                                                  : NdType::makeInt(8, false)}};
    F.PrototypeFromHeader = true;
    F.PrototypeLibrary = "frame-record-fixture";
    F.PlatformConvention = true;
    return F;
  }
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    const char *Name = Address == 0x2000   ? "opaque_frame"
                       : Address == 0x3000 ? "borrow_record"
                                           : nullptr;
    if (!Name)
      return std::nullopt;
    auto F = resolvePrototype(Name);
    F->Addr = Address;
    return F;
  }
  bool hasInfo() const override { return true; }
};

void executeView(llvm::StringRef Text) {
  const auto Compiler = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(Compiler) << "clang is required for C layout execution";
  llvm::SmallString<128> Source, Program, Errors;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-frame-record", "c", Source));
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-frame-record", "exe",
                                                  Program));
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-frame-record", "err", Errors));
  llvm::FileRemover RemoveSource(Source), RemoveProgram(Program),
      RemoveErrors(Errors);
  std::error_code EC;
  llvm::raw_fd_ostream Out(Source, EC);
  ASSERT_FALSE(EC);
  Out << "#include <stdint.h>\n"
         "typedef struct DISPLAY_RECORD { uint64_t first,second; } "
         "DISPLAY_RECORD;\n"
         "void opaque_frame(uint64_t); void borrow_record(DISPLAY_RECORD *);\n"
      << Text << R"(
static uintptr_t base_seen;
static int layout_ok;
void opaque_frame(uint64_t base) { base_seen=(uintptr_t)base; }
void borrow_record(DISPLAY_RECORD *p) {
  layout_ok=((uintptr_t)p+16==base_seen && (uintptr_t)p%8==0);
  p->first=7; p->second=11;
}
int main(void) { record_view(); return !layout_ok; }
)";
  Out.close();
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, Errors.str()};
  for (const char *Optimization : {"-O0", "-O2"}) {
    llvm::SmallVector<llvm::StringRef, 12> Args{*Compiler,
                                                "-std=c11",
                                                Optimization,
                                                "-fno-strict-aliasing",
                                                "-fsanitize=undefined",
                                                "-fsanitize-trap=undefined",
                                                Source,
                                                "-o",
                                                Program};
    auto Result =
        llvm::sys::ExecuteAndWait(*Compiler, Args, std::nullopt, Redirects, 30);
    auto Diagnostic = llvm::MemoryBuffer::getFile(Errors);
    ASSERT_EQ(Result, 0) << (Diagnostic ? (*Diagnostic)->getBuffer().str() : "")
                         << Text.str();
    EXPECT_EQ(llvm::sys::ExecuteAndWait(Program, {Program}, std::nullopt,
                                        Redirects, 10),
              0)
        << Text.str();
  }
}

/// The C either writer gives a function that passes the frame address
/// \p Distance bytes below its entry stack pointer to borrow_record. A
/// nonzero \p FrameAlignment aligns the LLVM frame as MedLLVMFuncBody does.
std::string renderView(bool LLVM, RecordContext &Debug, uint64_t Distance,
                       uint64_t FrameAlignment = 0) {
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.EmitIncludes = false;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  if (LLVM) {
    llvm::LLVMContext C;
    llvm::Module M("record-view", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), false),
        llvm::GlobalValue::ExternalLinkage, "record_view", M);
    rewrite_source::setOriginalVA(*F, 0x1000);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 152),
                                 nullptr, "frame");
    if (FrameAlignment)
      Frame->setAlignment(llvm::Align(FrameAlignment));
    auto *Base = B.CreatePtrToInt(
        B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72), "frame_end"),
        B.getInt64Ty(), "rsp_init");
    auto Opaque =
        M.getOrInsertFunction("opaque_frame", B.getVoidTy(), B.getInt64Ty());
    auto Borrow =
        M.getOrInsertFunction("borrow_record", B.getVoidTy(), B.getPtrTy());
    rewrite_source::setOriginalVA(
        *llvm::cast<llvm::Function>(Opaque.getCallee()), 0x2000);
    rewrite_source::setOriginalVA(
        *llvm::cast<llvm::Function>(Borrow.getCallee()), 0x3000);
    B.CreateCall(Opaque, {Base});
    B.CreateCall(Borrow,
                 {B.CreateIntToPtr(B.CreateSub(Base, B.getInt64(Distance)),
                                   B.getPtrTy())});
    B.CreateRet(B.getInt64(0));
    EXPECT_TRUE(LLVMCEmitter().emit(M, OS, Options, &Debug, nullptr, F));
  } else {
    HighFunc F;
    F.Name = "record_view";
    F.Entry = 0x1000;
    F.FrameSize = 64;
    F.ReturnType = NdType::makeInt(8, false);
    MedVar SP;
    SP.Kind = MedVar::Reg;
    SP.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
    SP.Size = 8;
    SP.TheArch = Arch::X64;
    auto Base = HighExpr::makeVar(SP, NdType::makeInt(8, false));
    HighStmt Opaque, Borrow, Return;
    Opaque.Kind = Borrow.Kind = StmtKind::Call;
    Opaque.CallExpr = HighExpr::makeCall("opaque_frame", 0x2000, {Base});
    Borrow.CallExpr = HighExpr::makeCall(
        "borrow_record", 0x3000,
        {HighExpr::makeBinop(NdOp::INT_SUB, Base,
                             HighExpr::makeConst(Distance, 8))});
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeConst(0, 8);
    F.Body = {Opaque, Borrow, Return};
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options, &Debug));
  }
  OS.flush();
  return Text;
}

TEST(CDisplayFrameRecord, BothWritersKeepRecordAddressAndFrameOffsets) {
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    const bool LLVM = Variant & 1;
    SCOPED_TRACE(LLVM);
    SCOPED_TRACE(Variant);
    RecordContext Debug(Variant & 2);
    EXPECT_TRUE(sourceAggregateMembers(Debug.Record).empty());
    EXPECT_EQ(Debug.Record->Alignment, 0u);
    const std::string Text = renderView(LLVM, Debug, 16);
    EXPECT_NE(Text.find("DISPLAY_RECORD var_"), std::string::npos) << Text;
    executeView(Text);
  }
}

TEST(CDisplayFrameRecord, OveralignedRecordKeepsFrameBytes) {
  // The frame storage is declared with the 16-byte synthetic stack alignment;
  // C rejects that declaration around a member aligned to 32. The record's
  // aligned bytes stay part of the frame's own storage in both writers.
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    RecordContext Debug(false, "ALIGNED_RECORD", 32, 32);
    const std::string Text = renderView(LLVM, Debug, 40, 16);
    EXPECT_EQ(Text.find("ALIGNED_RECORD var_"), std::string::npos) << Text;
    source_call_execution_test::checkSyntax(
        "#include <stdint.h>\n"
        "typedef struct ALIGNED_RECORD { _Alignas(32) uint64_t first; "
        "uint64_t second, third, fourth; } ALIGNED_RECORD;\n"
        "void opaque_frame(uint64_t); void borrow_record(ALIGNED_RECORD *);\n" +
        Text);
  }
}
} // namespace

TEST(CDisplayFrameRecord, CopyTypesKeepDuplicateOwnersAndObserveNewTypes) {
  for (bool DuplicateDestination : {false, true}) {
    SCOPED_TRACE(DuplicateDestination);
    HighFunc F;
    F.Entry = 0x1000;
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, nullptr);
    Writer.CurrentFunc = &F;
    auto Value = [](int Id) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = Id;
      V.Size = 8;
      V.TheArch = Arch::X64;
      return HighExpr::makeVar(V, NdType::makeInt(8, false));
    };
    auto Source = Value(1), Bridge = Value(2), Destination = Value(3);
    const auto Record = NdType::makeNamedRecord("COPIED_RECORD", 8);
    auto Slot = [&](int64_t Offset, const ExprPtr &V, TypeRef Type) {
      Writer.FrameSlots[Offset].Name = Writer.varName(V->Var);
      Writer.FrameSlots[Offset].Type = std::move(Type);
    };
    Slot(-64, Source, NdType::makeInt(8, false));
    Slot(-56, Source, Record);
    Slot(-48, Bridge, NdType::makeInt(8, false));
    Slot(-40, Destination, NdType::makeInt(8, false));
    if (DuplicateDestination)
      Slot(-32, Destination, NdType::makeInt(8, false));
    HighStmt First, Second;
    First.Kind = Second.Kind = StmtKind::Assign;
    First.Dst = Bridge;
    First.Val = Source;
    Second.Dst = Destination;
    Second.Val = Bridge;
    F.Body = {First, Second};
    Writer.propagateFrameSlotCopyTypes(F);
    ASSERT_TRUE(Writer.FrameSlots.at(-48).Type);
    EXPECT_EQ(Writer.FrameSlots.at(-48).Type->SourceName, "COPIED_RECORD");
    EXPECT_EQ(Writer.FrameSlots.at(-40).Type->Kind,
              DuplicateDestination ? NdTypeKind::Int : NdTypeKind::Struct);
    if (DuplicateDestination)
      EXPECT_EQ(Writer.FrameSlots.at(-32).Type->Kind, NdTypeKind::Int);
  }
}

TEST(CDisplayFrameRecord, DefinedPointerParametersTakeTheAddressBits) {
  const auto Pointer = NdType::makePtr();
  const auto Reg = getTargetRegInfo(Arch::X64)
                       .sourceIntegerArgumentLayout(BinaryFormat::COFF)
                       .Registers.front();
  for (uint16_t Bytes : {4u, 8u}) {
    SCOPED_TRACE(Bytes);
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Id = 0;
    P.Size = 8;
    HighFunc Use, Forward;
    Use.Entry = 0x2000;
    Use.Name = "address";
    Use.ReturnType = Pointer;
    Use.Params.push_back({"p", Pointer, Reg, 0});
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeVar(P, Pointer);
    Use.Body.push_back(Return);

    Forward.Entry = 0x1000;
    Forward.Name = "forward";
    Forward.ReturnType = Pointer;
    P.Size = Bytes;
    const auto Word = NdType::makeInt(Bytes, true);
    Forward.Params.push_back({"base", Word, Reg, 0});
    auto Add = HighExpr::makeBinop(NdOp::INT_ADD, HighExpr::makeVar(P, Word),
                                   HighExpr::makeConst(8, Bytes));
    Add->Type = Word;
    Return.RetVal = HighExpr::makeCall(Use.Name, Use.Entry, {Add});
    Return.RetVal->Type = Pointer;
    Forward.Body.push_back(Return);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({Forward, Use}, Out, Options));
    if (Bytes == 8)
      EXPECT_EQ(Source.find("__builtin_bit_cast("), std::string::npos)
          << Source;
    // -9 + 8 has every bit set. A 32-bit signed value must still extend
    // through the top half of the 64-bit pointer, not zero-extend.
    source_call_execution_test::compileAndRun(
        Source + "\nint main(void) { return (uintptr_t)forward(-9) != "
                 "UINTPTR_MAX; }\n",
        {"-O2"});
  }
}

TEST(CDisplayFrameRecord, APrintedPointerNarrowsThroughItsAddress) {
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  HighFunc F;
  F.Entry = 0x1000;
  MedVar Value;
  Value.Kind = MedVar::Temp;
  Value.TheArch = Arch::X64;
  Value.Id = 1;
  Value.Size = 8;
  const auto Word = NdType::makeInt(8, false);
  const auto Read = HighExpr::makeVar(Value, Word);
  for (bool Pointer : {false, true}) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, nullptr);
    Writer.CurrentFunc = &F;
    const auto Name = Writer.varName(Value);
    Writer.AssignedNames.insert(Name);
    Writer.DeclaredCTypes[Name] = Pointer ? NdType::makePtr() : Word;
    for (uint16_t Bytes : {1u, 2u, 4u}) {
      const auto View =
          Writer.integerView(*Read, NdType::makeInt(Bytes, true), 0);
      EXPECT_NE(View.find(Name), std::string::npos) << View;
      EXPECT_EQ(View.find("(uintptr_t)") != std::string::npos, Pointer) << View;
    }
  }
}

TEST(CDisplayFrameRecord, AWin64RecordInOneRegisterKeepsTheHeaderArguments) {
  struct Header : NullDebugContext {
    TypeRef Result = NdType::makeNamedRecord("ADDRESS_BITS", 8);
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "address_bits")
        return std::nullopt;
      FunctionSym F;
      F.Name = Name.str();
      F.ReturnType = Result;
      F.Params = {{"base", NdType::makePtr()}};
      F.PrototypeLibrary = "frame-record-fixture";
      F.PrototypeFromHeader = true;
      F.PlatformConvention = true;
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  Debug.Result->IsUnion = true;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  auto Render = [&](unsigned Bits) {
    llvm::LLVMContext C;
    llvm::Module M("record-result", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *Ty = B.getIntNTy(Bits);
    auto *Signature = llvm::FunctionType::get(Ty, {B.getInt64Ty()}, false);
    auto *F = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, "forward_bits", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
    auto Callee = M.getOrInsertFunction("address_bits", Signature);
    B.CreateRet(B.CreateCall(Callee, {F->getArg(0)}));
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(LLVMCEmitter().emit(M, OS, Options, &Debug, nullptr, F));
    return Text;
  };
  const auto Typed = [](const std::string &Text) {
    return Text.find("address_bits(void* base)") != std::string::npos;
  };
  for (const auto Passing :
       {NdRecordPassing::Unknown, NdRecordPassing::ByReference}) {
    Debug.Result->Passing = Passing;
    EXPECT_FALSE(Typed(Render(64)));
  }
  Debug.Result->Passing = NdRecordPassing::ByValue;
  EXPECT_FALSE(Typed(Render(32)));
  Debug.Result->Size = 16;
  EXPECT_FALSE(Typed(Render(64)));
  Debug.Result->Size = 8;
  const auto Text = Render(64);
  ASSERT_TRUE(Typed(Text)) << Text;
  source_call_execution_test::compileAndRun(
      Text + "\nuint64_t address_bits(void *p) { return (uintptr_t)p; }\n"
             "int main(void) { int i; return forward_bits((uintptr_t)&i) != "
             "(uintptr_t)&i; }\n",
      {"-Werror=strict-prototypes"});
}

TEST(CDisplayFrameRecord, ACallUsesThePointerTypeItActuallyDeclares) {
  struct Header : NullDebugContext {
    TypeRef Payload = NdType::makePtr();
    std::optional<FunctionSym> resolveFunction(va_t Entry) const override {
      if (Entry != 0x2000)
        return std::nullopt;
      FunctionSym F;
      F.Addr = Entry;
      F.Name = "consume";
      F.ReturnType = NdType::makeVoid();
      F.Params = {{"payload", Payload}};
      F.PrototypeFromHeader = true;
      F.PortablePrototypeDeclaration = "void consume(const void *payload)";
      F.PortableParameterTypes = {"const void *"};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  const auto Word = NdType::makeInt(8, false);
  const auto Parameter = [&](int Index) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = Arch::X64;
    P.Size = 8;
    P.Id = Index;
    return HighExpr::makeVar(P, Word);
  };
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "consume_twice";
  F.ReturnType = NdType::makeVoid();
  F.Params = {{"saved", Word}, {"address", Word}};
  for (bool Indirect : {false, true}) {
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(Indirect ? "indirect" : "consume",
                                       0x2000, {Parameter(1)});
    Call.CallExpr->Type = F.ReturnType;
    if (Indirect) {
      Call.CallExpr->IsIndirectCall = true;
      Call.CallExpr->IndirectTarget = Parameter(0);
    }
    F.Body.push_back(Call);
  }
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options, &Debug));
  EXPECT_NE(Source.find("consume(const void *payload)"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("consume((const void *)"), std::string::npos) << Source;
  // Only changing the argument cast silences the diagnostic but still
  // calls the function through an incompatible type.
  EXPECT_NE(Source.find("void (*)(const void *)"), std::string::npos) << Source;
  EXPECT_TRUE(Debug.Payload->SourceName.empty());
  source_call_execution_test::checkSyntax(
      Source, {"--target=x86_64-pc-windows-msvc", "-ffreestanding",
               "-Werror=incompatible-pointer-types-discards-qualifiers"});
}

TEST(CDisplayFrameRecord, SparseArgumentsKeepTheirRegisterOrStackPosition) {
  for (auto [A, Format] : {std::pair{Arch::X64, BinaryFormat::ELF},
                           {Arch::X64, BinaryFormat::COFF},
                           {Arch::X86, BinaryFormat::ELF},
                           {Arch::AArch64, BinaryFormat::MachO}}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    SCOPED_TRACE(static_cast<unsigned>(Format));
    const auto &TRI = getTargetRegInfo(A);
    const auto Regs = TRI.sourceIntegerArgumentLayout(Format).Registers;
    for (unsigned Last : {5u, 8u}) {
      SCOPED_TRACE(Last);
      HighFunc F;
      F.Name = "read_sparse";
      F.Entry = 0x1000;
      F.ReturnType = NdType::makeInt(TRI.PointerSize, false);
      // Only the last input is read. The preceding parameters still
      // determine which machine word it denotes; an unread suffix does not.
      for (unsigned I = 0; I <= Last + 4; ++I)
        F.Params.push_back({"arg" + std::to_string(I), F.ReturnType,
                            I < Regs.size() ? Regs[I] : kNoParamReg,
                            I == Last ? static_cast<int>(I) : -1});
      MedVar P;
      P.TheArch = A;
      P.Kind = MedVar::Param;
      P.Size = TRI.PointerSize;
      P.Id = Last;
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeVar(P, F.ReturnType);
      F.Body = {Return};
      CEmitterOptions Options;
      Options.TheArch = A;
      Options.Format = Format;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      const auto Kept =
          HighCWriter(Out, Options, nullptr).emittedParamIndices(F);
      ASSERT_EQ(Kept.size(), Last + 1);
      for (unsigned I = 0; I <= Last; ++I)
        EXPECT_EQ(Kept[I], I);
      ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
      EXPECT_NE(Text.find("return arg" + std::to_string(Last) + ";"),
                std::string::npos)
          << Text;
      if (A == Arch::X64 && Format == BinaryFormat::COFF) {
        // A vector register can take the place of its integer register
        // in a positional ABI. This still describes one continuous prefix.
        F.Params[1].RegOff = TRI.FPParamRegs[1];
        F.Params[1].Type = NdType::makeFloat(8);
        EXPECT_EQ(HighCWriter(Out, Options, nullptr).emittedParamIndices(F),
                  Kept);
      }
      if (A == Arch::AArch64 && Last < Regs.size()) {
        // The same physical register does not place a source parameter
        // in a private ABI. Go can pass one value in several registers.
        BinaryImage Go;
        Go.Arch = A;
        Go.Format = Format;
        GoModuleInfo Module;
        Module.RegisterArguments = true;
        Module.GoCode = {{F.Entry, F.Entry + 16}};
        Go.ExceptionMetadata.GoModule = std::move(Module);
        Options.Image = &Go;
        EXPECT_EQ(HighCWriter(Out, Options, nullptr).emittedParamIndices(F),
                  std::vector<size_t>({Last}));
      }
    }
  }
}

TEST(CDisplayFrameRecord, StackedFloatsDoNotFillAnIndependentIntegerBank) {
  for (auto [A, Format] : {std::pair{Arch::X64, BinaryFormat::ELF},
                           {Arch::AArch64, BinaryFormat::ELF},
                           {Arch::AArch64, BinaryFormat::MachO}}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    SCOPED_TRACE(static_cast<unsigned>(Format));
    const auto &TRI = getTargetRegInfo(A);
    const auto Registers = TRI.sourceIntegerArgumentLayout(Format).Registers;
    const auto Floats = TRI.floatingParamRegs(Format);
    ASSERT_FALSE(Floats.empty());
    HighFunc F;
    F.Name = "sum";
    F.ReturnType = NdType::makeFloat(8);
    for (auto Reg : Registers)
      F.Params.push_back({"", NdType::makeInt(8, false), Reg, -1});
    HighStmt Sum;
    Sum.Kind = StmtKind::Return;
    std::vector<size_t> Expected;
    for (size_t I = 0; I <= Floats.size(); ++I) {
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = static_cast<int>(F.Params.size());
      P.Size = 8;
      P.TheArch = A;
      P.RegOff = I == Floats.size() ? kNoParamReg : Floats[I];
      Expected.push_back(P.Id);
      F.Params.push_back(
          {"arg" + std::to_string(P.Id), F.ReturnType, P.RegOff, P.Id});
      auto Term = HighExpr::makeVar(P, F.ReturnType);
      Sum.RetVal = Sum.RetVal
                       ? HighExpr::makeBinop(NdOp::FLOAT_ADD, Sum.RetVal, Term)
                       : Term;
    }
    F.Body = {Sum};
    CEmitterOptions Options;
    Options.TheArch = A;
    Options.Format = Format;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    EXPECT_EQ(HighCWriter(Out, Options, nullptr).emittedParamIndices(F),
              Expected);
  }
}

TEST(CDisplayFrameRecord, ProjectedReadsUseCurrentSlotsAndFirstNameOwner) {
  HighFunc F;
  F.Entry = 0x1000;
  F.FrameSize = 64;
  MedVar Value;
  Value.Kind = MedVar::Temp;
  Value.Id = 1;
  Value.Size = 8;
  Value.TheArch = Arch::X64;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeVar(Value, NdType::makeInt(8, false));
  F.Body = {Return};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  HighCWriter Writer(Out, Options, nullptr);
  Writer.CurrentFunc = &F;
  Writer.ProjectFrameAliasesIntoStorage = true;
  const std::string Name = Writer.varName(Value);
  std::map<int64_t, HighCWriter::NamedFrameSlot> Slots;
  Slots[-32].Name = Name;
  Slots[-16].Name = Name;
  Slots[-16].Type = NdType::makeInt(4, false);
  Writer.setFrameStorageSlots(Slots);
  Writer.collectFrameRecordMembers(F, 64, 64, std::nullopt);
  ASSERT_EQ(Writer.FrameRecordMembers.size(), 1u);
  ASSERT_TRUE(Writer.FrameRecordMembers.count(-32));
  EXPECT_EQ(Writer.FrameRecordMembers.at(-32).Size, 8u);

  // A new collection owns a new layout, even when the variable keeps its name.
  Slots.clear();
  Slots[-8].Name = Name;
  Slots[-8].Type = NdType::makeInt(4, false);
  Writer.setFrameStorageSlots(Slots);
  Writer.collectFrameRecordMembers(F, 64, 64, std::nullopt);
  ASSERT_EQ(Writer.FrameRecordMembers.size(), 1u);
  ASSERT_TRUE(Writer.FrameRecordMembers.count(-8));
  EXPECT_EQ(Writer.FrameRecordMembers.at(-8).Size, 4u);

  Writer.ProjectFrameAliasesIntoStorage = false;
  Writer.collectFrameRecordMembers(F, 64, 64, std::nullopt);
  EXPECT_TRUE(Writer.FrameRecordMembers.empty());
}

namespace {
struct FrameDisplacementCase {
  HighFunc Function;
  CEmitterOptions Options;
  llvm::raw_null_ostream Out;
  HighCWriter Writer{Out, Options, nullptr};
  ExprPtr Stack;

  explicit FrameDisplacementCase(Arch TheArch = Arch::X64)
      : Options{.TheArch = TheArch,
                .Format =
                    isMIPS(TheArch) ? BinaryFormat::ELF : BinaryFormat::COFF} {
    Function.FrameSize = 64;
    Writer.CurrentFunc = &Function;
    MedVar V;
    V.Kind = MedVar::Reg;
    V.RegOff = getTargetRegInfo(TheArch).StackPointer;
    V.Size = getTargetRegInfo(TheArch).PointerSize;
    V.TheArch = TheArch;
    Stack = HighExpr::makeVar(V, NdType::makeInt(V.Size, false));
  }

  ExprPtr step(NdOp Op, ExprPtr Base, uint64_t Bits) const {
    auto E = HighExpr::makeBinop(Op, std::move(Base),
                                 HighExpr::makeConst(Bits, Stack->Var.Size));
    E->Type = Stack->Type;
    return E;
  }
};
} // namespace

TEST(CDisplayFrameRecord, MemoryOnlyDebugPointersDeclareTheirPointees) {
  class DebugSlot : public NullDebugContext {
  public:
    std::optional<VariableSym>
    resolveFrameVariable(va_t Entry, int64_t Offset) const override {
      if (Entry != 0x1000 || Offset != -16)
        return std::nullopt;
      VariableSym V;
      V.Name = "saved";
      V.StackOffset = Offset;
      V.Type = NdType::makePtr(NdType::makeNamedRecord("Payload"));
      return V;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  FrameDisplacementCase C(Arch::AArch64);
  C.Options.Format = BinaryFormat::MachO;
  C.Function.Entry = 0x1000;
  C.Function.Name = "remember";
  C.Function.ReturnType = C.Stack->Type;
  // No HighLocal: the stack access alone gives this slot its identity.
  HighStmt Store, Observe, Return;
  Store.Kind = StmtKind::Store;
  Store.StoreAddr = C.step(NdOp::INT_SUB, C.Stack, 16);
  Store.StoreVal = HighExpr::makeCall("obtain", 0x2000, {});
  Store.StoreVal->Type = C.Stack->Type;
  Observe.Kind = StmtKind::Call;
  Observe.CallExpr = HighExpr::makeCall(
      "observe", 0x3000, {HighExpr::makeLoad(Store.StoreAddr, C.Stack->Type)});
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeLoad(Store.StoreAddr, C.Stack->Type);
  C.Function.Body = {Store, Observe, Return};
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit({C.Function}, Out, C.Options, &Debug));
  EXPECT_NE(Source.find("Payload* saved"), std::string::npos) << Source;
  EXPECT_NE(Source.find("typedef struct Payload Payload;"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("(uintptr_t)saved"), std::string::npos) << Source;
  source_call_execution_test::checkSyntax(Source);
}

enum class CopyOrigin {
  Entry,
  Symbol,
  Slot,
  Retargeted,
  Renamed,
  Replaced,
  Promoted
};

/// Two disjoint locals, with a short copy that leaves the high bytes of
/// the initialized destination intact. An external name alone is not a
/// binding, and a copy spanning another slot must not be shortened.
std::string renderFrameCopy(bool LLVM, BinaryFormat Format, unsigned Count,
                            bool Imported, bool Escape, bool Paired = false,
                            bool Realign = false,
                            CopyOrigin Origin = CopyOrigin::Entry) {
  FrameDisplacementCase C;
  C.Options.EmitIncludes = false;
  // The session adapter supplies a map even when there are no analyst edits.
  std::map<int64_t, CEmitterOptions::FrameVariable> Variables;
  if (Paired)
    C.Options.FrameVariables = &Variables;
  BinaryImage Image;
  Image.Arch = C.Options.TheArch;
  Image.Bits = Bitness::Bits64;
  Image.Format = C.Options.Format = Format;
  C.Options.Image = &Image;
  const bool RTL = Format == BinaryFormat::COFF;
  const std::string Name = RTL ? "RtlCopyMemory" : "memcpy";
  if (Imported)
    Image.Imports.push_back({RTL ? "ntoskrnl.exe" : "libc",
                             Format == BinaryFormat::MachO ? "_memcpy" : Name,
                             0, 0x2000});
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  constexpr uint64_t Initial = UINT64_C(0x1122334400000000);
  constexpr uint64_t Payload = UINT64_C(0xaabbccdd);
  if (LLVM) {
    llvm::LLVMContext Context;
    llvm::Module M("copy-view", Context);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), false),
        llvm::GlobalValue::ExternalLinkage, "copy_view", M);
    rewrite_source::setOriginalVA(*F, 0x1000);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 72),
                                 nullptr, "frame");
    auto *Base = B.CreatePtrToInt(
        B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72), "frame_end"),
        B.getInt64Ty(), "rsp_init");
    const auto Slot = [&](unsigned Distance) {
      return B.CreateIntToPtr(B.CreateSub(Base, B.getInt64(Distance)),
                              B.getPtrTy());
    };
    auto *Dst = Slot(48);
    auto *Src = Slot(24);
    B.CreateStore(B.getInt64(Initial), Dst);
    B.CreateStore(B.getInt64(Payload), Src);
    if (Paired) {
      B.CreateStore(B.getInt64(0), Slot(40));
      B.CreateStore(B.getInt64(Initial), Slot(16));
    }
    llvm::Type *Result = RTL ? B.getVoidTy() : B.getPtrTy();
    auto *Type = llvm::FunctionType::get(
        Result, {B.getPtrTy(), B.getPtrTy(), B.getInt64Ty()}, false);
    llvm::GlobalValue *Copy;
    if (Origin == CopyOrigin::Entry) {
      auto *Callee = llvm::Function::Create(
          Type, llvm::GlobalValue::ExternalLinkage, Name, M);
      rewrite_source::setOriginalVA(*Callee, 0x2000);
      Copy = Callee;
    } else {
      auto *Symbol = new llvm::GlobalVariable(
          M, B.getInt8Ty(), false, llvm::GlobalValue::ExternalLinkage, nullptr,
          Name);
      data_symbol::markImport(*Symbol);
      Copy = Symbol;
    }
    llvm::Constant *Length = B.getInt64(Count);
    // Unoptimized machine IR can retain a pointer round trip for a
    // narrow constant. The target DataLayout must agree on its value.
    if (Format == BinaryFormat::COFF)
      Length = llvm::ConstantExpr::getPtrToInt(
          llvm::ConstantExpr::getIntToPtr(Length, B.getPtrTy()),
          B.getInt64Ty());
    auto *Call = B.CreateCall(Type, Copy, {Dst, Src, Length});
    if (Origin != CopyOrigin::Entry && Origin != CopyOrigin::Symbol) {
      setLLVMImportSlot(*Call, *Copy, 0x2000);
      if (Origin == CopyOrigin::Renamed)
        Copy->setName("other_copy");
      if (Origin == CopyOrigin::Retargeted || Origin == CopyOrigin::Replaced ||
          Origin == CopyOrigin::Promoted) {
        auto *Other = llvm::Function::Create(
            Type, llvm::GlobalValue::ExternalLinkage, "other_copy", M);
        if (Origin == CopyOrigin::Retargeted)
          Call->setCalledOperand(Other);
        else {
          // A placeholder can become a declaration of the same import.
          // Replacing all its uses with another symbol is not promotion.
          if (Origin == CopyOrigin::Promoted)
            Other->takeName(Copy);
          Copy->replaceAllUsesWith(Other);
          Copy->eraseFromParent();
        }
      }
    }
    if (Escape)
      B.CreateCall(
          M.getOrInsertFunction("consume", B.getVoidTy(), B.getPtrTy()), {Dst});
    B.CreateRet(B.CreateLoad(B.getInt64Ty(), Paired ? Slot(40) : Dst));
    EXPECT_TRUE(LLVMCEmitter().emit(M, Out, C.Options, nullptr, &Image, F));
  } else {
    C.Function.Name = "copy_view";
    C.Function.Entry = 0x1000;
    C.Function.ReturnType = C.Stack->Type;
    const auto Base =
        Realign ? C.step(NdOp::INT_AND, C.Stack, ~UINT64_C(15)) : C.Stack;
    const auto Dst = C.step(NdOp::INT_SUB, Base, 48);
    const auto Src = C.step(NdOp::INT_SUB, Base, 24);
    HighStmt Init, Set, Copy, Return;
    Init.Kind = Set.Kind = StmtKind::Store;
    Init.StoreAddr = Dst;
    Init.StoreVal = HighExpr::makeConst(Initial, 8);
    Set.StoreAddr = Src;
    Set.StoreVal = HighExpr::makeConst(Payload, 8);
    Copy.Kind = StmtKind::Call;
    Copy.CallExpr = HighExpr::makeCall(
        Name, 0x2000, {Dst, Src, HighExpr::makeConst(Count, 8)});
    C.Function.Body = {Init, Set};
    if (Paired) {
      Init.StoreAddr = C.step(NdOp::INT_SUB, Base, 40);
      Init.StoreVal = HighExpr::makeConst(0, 8);
      Set.StoreAddr = C.step(NdOp::INT_SUB, Base, 16);
      Set.StoreVal = HighExpr::makeConst(Initial, 8);
      C.Function.Body.push_back(Init);
      C.Function.Body.push_back(Set);
    }
    C.Function.Body.push_back(Copy);
    if (Escape) {
      HighStmt Consume;
      Consume.Kind = StmtKind::Call;
      Consume.CallExpr = HighExpr::makeCall("consume", 0x3000, {Dst});
      C.Function.Body.push_back(Consume);
    }
    Return.Kind = StmtKind::Return;
    Return.RetVal =
        HighExpr::makeLoad(Paired ? Init.StoreAddr : Dst, C.Stack->Type);
    C.Function.Body.push_back(Return);
    EXPECT_TRUE(HighCEmitter().emit({C.Function}, Out, C.Options));
  }
  Out.flush();
  return Text;
}

TEST(CDisplayFrameRecord, OnlyConfinedImportedTransfersCanUseScalarLocals) {
  for (bool LLVM : {false, true})
    for (auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(static_cast<int>(Format));
      const auto Check = [&](unsigned Bytes, bool Imported, bool Escape) {
        const auto Text =
            renderFrameCopy(LLVM, Format, Bytes, Imported, Escape);
        EXPECT_FALSE(Text.empty());
        const bool Split = Bytes && Bytes <= 8 && Imported && !Escape;
        EXPECT_EQ(Text.find("gap0[") == std::string::npos, Split) << Text;
        if (Split) {
          EXPECT_EQ(Text.find("frame_base"), std::string::npos) << Text;
          EXPECT_NE(Text.find("&var_"), std::string::npos) << Text;
        }
        return Text;
      };
      const auto Text = Check(4, true, false);
      Check(8, true, false);
      Check(0, true, false);
      Check(16, true, false);
      // A transfer can run beyond both independently accessed words.
      // Neither can be a standalone local, but the shared record still
      // names them and accounts for the remaining bytes of each copy.
      const auto Wider = Check(12, true, false);
      if (LLVM) {
        for (const auto *Field : {"uint64_t var_m30;", "uint8_t var_m28[4];",
                                  "uint64_t var_m18;", "uint8_t var_m10[4];"})
          EXPECT_NE(Wider.find(Field), std::string::npos) << Wider;
      }
      Check(4, true, true);
      Check(4, false, false);
      if (Format == BinaryFormat::ELF)
        source_call_execution_test::compileAndRun(
            "#include <stdint.h>\n#include <string.h>\n" + Text +
                "\nint main(void) { return copy_view() != "
                "UINT64_C(0x11223344aabbccdd); }\n",
            {"-O2", "-fno-strict-aliasing"});
    }
}

TEST(CDisplayFrameRecord, AResolvedSymbolKeepsOnlyItsOwnCallSlot) {
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (auto Origin :
         {CopyOrigin::Symbol, CopyOrigin::Slot, CopyOrigin::Retargeted,
          CopyOrigin::Renamed, CopyOrigin::Replaced, CopyOrigin::Promoted}) {
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(static_cast<int>(Origin));
      const auto Source =
          renderFrameCopy(true, Format, 4, true, false, false, false, Origin);
      ASSERT_FALSE(Source.empty());
      EXPECT_EQ(Source.find("gap0[") == std::string::npos,
                Origin == CopyOrigin::Slot || Origin == CopyOrigin::Promoted)
          << Source;
    }
}

TEST(CDisplayFrameRecord, AdjacentWordsKeepTheirDistanceWithoutOuterPadding) {
  for (bool LLVM : {false, true})
    for (auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(static_cast<int>(Format));
      const auto Text = renderFrameCopy(LLVM, Format, 16, true, false, true);
      // The two 16-byte operands are 24 bytes apart. The middle eight
      // bytes must remain; the synthetic frame's two margins must not.
      const auto Gap = Text.find("uint8_t gap");
      ASSERT_NE(Gap, std::string::npos) << Text;
      EXPECT_EQ(Text.find("uint8_t gap", Gap + 1), std::string::npos) << Text;
      EXPECT_NE(Text.find("[8];", Gap), std::string::npos) << Text;
      EXPECT_EQ(Text.find("frame_base"), std::string::npos) << Text;
      const auto Escaped = renderFrameCopy(LLVM, Format, 16, true, true, true);
      EXPECT_NE(Escaped.find("gap0["), std::string::npos) << Escaped;
      if (Format == BinaryFormat::ELF)
        source_call_execution_test::compileAndRun(
            "#include <stdint.h>\n#include <string.h>\n" + Text +
                "\nint main(void) { return copy_view() != "
                "UINT64_C(0x1122334400000000); }\n",
            {"-O2", "-fno-strict-aliasing"});
    }
}

TEST(CDisplayFrameRecord, AnAlignedBorrowStillNeedsOnlyTheCoveredWords) {
  for (bool Escape : {false, true}) {
    const auto Text = renderFrameCopy(false, BinaryFormat::COFF, 16, true,
                                      Escape, true, true);
    EXPECT_EQ(Text.find("gap0[") != std::string::npos, Escape) << Text;
    EXPECT_NE(Text.find("RtlCopyMemory("), std::string::npos) << Text;
    if (!Escape) {
      EXPECT_EQ(Text.find("frame_base"), std::string::npos) << Text;
      EXPECT_NE(Text.find("[8];"), std::string::npos) << Text;
    }
  }
}

TEST(CDisplayFrameRecord, AHeaderBufferIsNotBoundedByItsFirstMember) {
  llvm::LLVMContext Context;
  llvm::Module M("header-buffer", Context);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {B.getInt32Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "format_buffer", M);
  rewrite_source::setOriginalVA(*F, 0x1000);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 120),
                               nullptr, "frame");
  auto *End = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(120), "frame_end");
  auto *SP = B.CreatePtrToInt(End, B.getInt64Ty(), "rsp_init");
  auto *Buffer =
      B.CreateIntToPtr(B.CreateSub(SP, B.getInt64(104)), B.getPtrTy());
  auto Format = M.getOrInsertFunction(
      "snprintf",
      llvm::FunctionType::get(
          B.getInt32Ty(), {B.getPtrTy(), B.getInt64Ty(), B.getPtrTy()}, true));
  B.CreateRet(B.CreateCall(Format, {Buffer, B.getInt64(96),
                                    B.CreateGlobalString("%d"), F->getArg(0)}));
  // A checked C header asks for the extent of the subobject. Casting
  // &record.word to void * does not extend that subobject to the rest of
  // the record. An unknown size would not prove the fix either.
  const std::string Check = R"c(
#include <stdio.h>
#undef snprintf
#define snprintf(p, n, ...) ((int)__builtin_object_size((p), 1))
)c";
  for (bool Named : {false, true}) {
    SCOPED_TRACE(Named);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    // A stated object has its own extent. Preserve the checked header's
    // ability to diagnose an access past that object.
    std::map<int64_t, CEmitterOptions::FrameVariable> Variables;
    if (Named)
      Variables[-104] = {"user_word", NdType::makeInt(8, false)};
    Options.FrameVariables = &Variables;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(M, Out, Options, nullptr, nullptr, F));
    ASSERT_NE(Text.find("snprintf("), std::string::npos) << Text;
    if (Named)
      EXPECT_NE(Text.find("user_word"), std::string::npos) << Text;
    for (auto Opt : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Check + Text + "\nint main(void) { return format_buffer(9) != " +
              (Named ? "8" : "104") + "; }\n",
          {Opt, "-fno-strict-aliasing"});
  }
}

TEST(CDisplayFrameRecord, OnlyAnIntrinsicCanMarkAnOrdinaryZeroStatement) {
  CSourceMap Map;
  enum Shape { Zero, Nonzero, Volatile, Dynamic, External };
  for (const auto S : {Zero, Nonzero, Volatile, Dynamic, External}) {
    SCOPED_TRACE(S);
    llvm::LLVMContext Context;
    llvm::Module M("zero-statement", Context);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "clear_pair", M);
    rewrite_source::setOriginalVA(*F, 0x2000);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 72),
                                 nullptr, "frame");
    auto *End = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72), "frame_end");
    B.CreatePtrToInt(End, B.getInt64Ty(), "rsp_init");
    auto *First = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(32));
    auto *Next = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(40));
    if (S == External) {
      auto Set = M.getOrInsertFunction("memset", B.getPtrTy(), B.getPtrTy(),
                                       B.getInt32Ty(), B.getInt64Ty());
      B.CreateCall(Set, {First, B.getInt32(0), B.getInt64(16)});
    } else {
      llvm::Value *Length = B.getInt64(16);
      if (S == Dynamic)
        Length = F->getArg(0);
      B.CreateMemSet(First, B.getInt8(S == Nonzero), Length,
                     llvm::MaybeAlign(8), S == Volatile);
    }
    auto Observe = M.getOrInsertFunction("observe", B.getInt32Ty(),
                                         B.getPtrTy(), B.getPtrTy());
    B.CreateRet(B.CreateCall(Observe, {First, Next}));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Ordinary, Mapped;
    llvm::raw_string_ostream Out(Ordinary), Recorded(Mapped);
    ASSERT_TRUE(LLVMCEmitter().emit(M, Out, Options, nullptr, nullptr, F));
    Options.SourceMap = &Map;
    ASSERT_TRUE(LLVMCEmitter().emit(M, Recorded, Options, nullptr, nullptr, F));
    ASSERT_EQ(Mapped, Ordinary);
    if (S != Zero) {
      EXPECT_TRUE(Map.FrameZeros.empty()) << Ordinary;
      continue;
    }
    ASSERT_EQ(Map.FrameZeros.size(), 1u) << Mapped;
    const auto &Fill = Map.FrameZeros.front();
    EXPECT_FALSE(Fill.Owner);
    EXPECT_EQ(Fill.Function, 0x2000u);
    EXPECT_EQ(Fill.Bytes, 16u);
    EXPECT_LE(Fill.Offset + Fill.Bytes, Fill.RecordBytes);
    ASSERT_LT(Fill.Span.Begin, Fill.Span.End);
    ASSERT_LE(Fill.Span.End, Mapped.size());
    auto Statement =
        Mapped.substr(Fill.Span.Begin, Fill.Span.End - Fill.Span.Begin);
    EXPECT_TRUE(Statement.starts_with("memset(") && Statement.ends_with(");"))
        << Statement;
  }
}

TEST(CDisplayFrameRecord, AZeroCarriesOnlyItsActualContainingMember) {
  RecordContext Debug(false, "PAIR_HEADER", 24);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  Debug.Record->FieldDisplayNames = {"tag", "input", "output"};
  Debug.Record->FieldDisplayOffsets = {0, 8, 16};
  Debug.Record->FieldDisplayTypes = {NdType::makeInt(8, false), Pointer,
                                     Pointer};
  llvm::LLVMContext Context;
  llvm::Module M("zero-members", Context);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), false),
      llvm::GlobalValue::ExternalLinkage, "reset_pair", M);
  rewrite_source::setOriginalVA(*F, 0x1000);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 152),
                               nullptr, "frame");
  auto *End = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72), "frame_end");
  auto *SP = B.CreatePtrToInt(End, B.getInt64Ty(), "rsp_init");
  auto Opaque =
      M.getOrInsertFunction("opaque_frame", B.getVoidTy(), B.getInt64Ty());
  auto Borrow =
      M.getOrInsertFunction("borrow_record", B.getVoidTy(), B.getPtrTy());
  rewrite_source::setOriginalVA(*llvm::cast<llvm::Function>(Opaque.getCallee()),
                                0x2000);
  rewrite_source::setOriginalVA(*llvm::cast<llvm::Function>(Borrow.getCallee()),
                                0x3000);
  B.CreateCall(Opaque, {SP});
  auto *Base = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(40));
  // The first use of the slot is the fill, not the typed borrow.
  B.CreateMemSet(B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(48)),
                 B.getInt8(0), B.getInt64(16), llvm::MaybeAlign(8));
  B.CreateCall(Borrow, {Base});
  B.CreateRetVoid();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  CSourceMap Map;
  Options.SourceMap = &Map;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(M, Out, Options, &Debug, nullptr, F));
  ASSERT_EQ(Map.FrameZeros.size(), 1u) << Text;
  const auto &Zero = Map.FrameZeros.front();
  ASSERT_TRUE(Zero.Owner) << Text;
  EXPECT_EQ(Zero.Owner->Type, "PAIR_HEADER");
  EXPECT_EQ(Zero.Owner->Offset + 8, Zero.Offset);
  EXPECT_EQ(Zero.Owner->Bytes, 24u);
  EXPECT_NE(Text.find("PAIR_HEADER " + Zero.Owner->Slot + ";"),
            std::string::npos)
      << Text;
}

TEST(CDisplayFrameRecord, AShortFillKeepsTheRestOfThePrivateWord) {
  enum Shape {
    Folded,
    Intrinsic,
    Spill,
    FoldedSpill,
    EscapedSpill,
    Copy,
    Move,
    TooWide,
    Volatile,
    Escape,
    Interior,
    Edited,
    AddressBits,
    IntrinsicAddressBits
  };
  for (auto S : {Folded, Intrinsic, Spill, FoldedSpill, EscapedSpill, Copy,
                 Move, TooWide, Volatile, Escape, Interior, Edited, AddressBits,
                 IntrinsicAddressBits}) {
    SCOPED_TRACE(S);
    llvm::LLVMContext Context;
    llvm::Module M("private-fill", Context);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "fill_view", M);
    rewrite_source::setOriginalVA(*F, 0x1000);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 72),
                                 nullptr, "frame");
    auto *End = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72), "frame_end");
    auto *SP = B.CreatePtrToInt(End, B.getInt64Ty(), "rsp_init");
    auto *Slot = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(32));
    auto *Address = B.CreateSub(SP, B.getInt64(S == Interior ? 38 : 40));
    auto *Dest = B.CreateIntToPtr(Address, B.getPtrTy());
    B.CreateStore(F->getArg(0), Slot);
    // An unoptimized caller can spill an argument and reload it across
    // the fill. This disjoint word is not itself an argument to memset.
    llvm::Value *Saved = nullptr;
    if (S == Spill || S == FoldedSpill || S == EscapedSpill) {
      Saved = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(56));
      B.CreateStore(F->getArg(0), Saved);
      auto *Next = llvm::BasicBlock::Create(Context, "next", F);
      B.CreateBr(Next);
      B.SetInsertPoint(Next);
    }
    if (S == Copy || S == Move) {
      auto *Src = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(16));
      B.CreateStore(B.getInt32(0), Src);
      if (S == Copy)
        B.CreateMemCpy(Dest, llvm::MaybeAlign(1), Src, llvm::MaybeAlign(1), 4);
      else
        B.CreateMemMove(Dest, llvm::MaybeAlign(1), Src, llvm::MaybeAlign(1), 4);
    } else if (S == Intrinsic || S == Spill || S == EscapedSpill ||
               S == TooWide || S == Volatile || S == IntrinsicAddressBits)
      B.CreateMemSet(Dest, B.getInt8(0), S == TooWide ? 9 : 4,
                     llvm::MaybeAlign(1), S == Volatile);
    else
      B.CreateStore(B.getInt32(0), Dest);
    if (S == Escape || S == EscapedSpill)
      B.CreateCall(
          M.getOrInsertFunction("observe", B.getVoidTy(), B.getPtrTy()),
          {Saved ? Saved : Slot});
    llvm::Value *Result = B.CreateLoad(B.getInt64Ty(), Slot);
    if (Saved)
      Result = B.CreateXor(Result, B.CreateLoad(B.getInt64Ty(), Saved));
    B.CreateRet(S == AddressBits || S == IntrinsicAddressBits
                    ? B.CreateXor(Result, Address)
                    : Result);

    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.EmitIncludes = false;
    std::map<int64_t, CEmitterOptions::FrameVariable> Variables;
    if (S == Edited)
      Variables[-56] = {"user_value", NdType::makeInt(8, false)};
    Options.FrameVariables = &Variables;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(M, Out, Options, nullptr, nullptr, F));
    const bool Scalar = S == Folded || S == Intrinsic || S == Spill ||
                        S == FoldedSpill || S == Copy || S == Move;
    EXPECT_EQ(Text.find("frame0") == std::string::npos, Scalar) << Text;
    if (Scalar) {
      EXPECT_NE(Text.find("uint64_t var_"), std::string::npos) << Text;
      for (auto Opt : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            "#include <stdint.h>\n#include <string.h>\n" + Text +
                "\nint main(void) { return "
                "fill_view(UINT64_C(0x11223344aabbccdd)) != " +
                (Saved ? "UINT64_C(0xaabbccdd)"
                       : "UINT64_C(0x1122334400000000)") +
                "; }\n",
            {Opt, "-fno-strict-aliasing"});
    }
  }
}

TEST(CDisplayFrameRecord, ZeroMaskIsNotAStackAlignment) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64, Arch::MIPS32,
                 Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    FrameDisplacementCase C(A);
    const auto Zero = C.step(NdOp::INT_AND, C.Stack, 0);
    EXPECT_FALSE(C.Writer.frameDisplacement(*Zero));
    EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*Zero));
    EXPECT_EQ(C.Writer.FrameDisplacementDepth, 0u);
    EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*C.Stack), 0);
  }
}

TEST(CDisplayFrameRecord, BothWritersExecuteZeroMaskedFrameAddresses) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    FrameDisplacementCase C;
    C.Options.EmitIncludes = false;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    if (LLVM) {
      llvm::LLVMContext Context;
      llvm::Module Module("zero-mask", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(Context);
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(B.getInt64Ty(), false),
          llvm::GlobalValue::ExternalLinkage, "zero_mask", Module);
      auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
      B.SetInsertPoint(Entry);
      auto *Frame = B.CreateAlloca(B.getInt64Ty());
      B.CreateStore(B.getInt64(7), Frame);
      auto *Address = B.CreatePtrToInt(Frame, B.getInt64Ty());
      // Keep the instruction for the writer instead of IRBuilder folding it.
      auto *Masked =
          llvm::BinaryOperator::CreateAnd(Address, B.getInt64(0), "", Entry);
      B.CreateRet(Masked);
      ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, C.Options, nullptr, nullptr,
                                      Function));
    } else {
      C.Function.Name = "zero_mask";
      C.Function.ReturnType = C.Stack->Type;
      HighStmt Store, Return;
      Store.Kind = StmtKind::Store;
      Store.StoreAddr = C.step(NdOp::INT_SUB, C.Stack, 16);
      Store.StoreVal = HighExpr::makeConst(7, 8);
      Return.Kind = StmtKind::Return;
      Return.RetVal = C.step(NdOp::INT_AND, C.Stack, 0);
      C.Function.Body = {Store, Return};
      ASSERT_TRUE(HighCEmitter().emit({C.Function}, Out, C.Options));
    }
    Out.flush();
    for (llvm::StringRef Optimization : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          "#include <stdint.h>\n" + Text +
              "\nint main(void) { return zero_mask() != 0; }\n",
          {Optimization, "-fsanitize=undefined", "-fsanitize-trap=undefined"});
  }
}

TEST(CDisplayFrameRecord, StorageOffsetsRequireCurrentKnownRoots) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64, Arch::MIPS32,
                 Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    FrameDisplacementCase C(A);
    const auto Address =
        C.step(NdOp::INT_ADD, C.step(NdOp::INT_SUB, C.Stack, 16), 4);
    EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Address), -12);
    MedVar Unknown;
    Unknown.Kind = MedVar::Temp;
    Unknown.Id = 17;
    Unknown.Size = C.Stack->Var.Size;
    Unknown.TheArch = A;
    const auto Root = HighExpr::makeVar(Unknown, C.Stack->Type);
    const auto Unproved = C.step(NdOp::INT_SUB, Root, 12);
    // Display heuristics cannot redirect a real address into frame storage.
    EXPECT_EQ(C.Writer.frameDisplacement(*Unproved), -12);
    EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*Unproved));
    auto &Alias = C.Writer.FrameAliases[C.Writer.varName(Unknown)];
    Alias = -16;
    EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Unproved), -28);
    Alias = -32;
    EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Unproved), -44);
    C.Writer.FrameAliases.clear();
    EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*Unproved));
    EXPECT_FALSE(C.Writer.frameDisplacement(
        *C.step(NdOp::INT_AND, Unproved, uint64_t(-16))));
  }
}

TEST(CDisplayFrameRecord, FrameAlignmentKeepsTheEntryResidue) {
  for (Arch A : {Arch::X64, Arch::AArch64}) {
    FrameDisplacementCase C(A);
    const auto Address = C.step(
        NdOp::INT_AND, C.step(NdOp::INT_SUB, C.Stack, 20), uint64_t(-16));
    // Win64 CALL leaves an eight-byte return cell; AArch64 leaves SP aligned.
    EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Address),
              A == Arch::X64 ? -24 : -32);
    const auto Invalid = C.step(NdOp::INT_AND, C.Stack, uint64_t(-3));
    EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*Invalid));
  }
}

TEST(CDisplayFrameRecord, UnrepresentableOffsetsCannotWrapIntoFrameSlots) {
  FrameDisplacementCase C;
  constexpr int64_t Low = std::numeric_limits<int64_t>::min();
  constexpr int64_t High = std::numeric_limits<int64_t>::max();
  const ExprPtr Invalid[] = {
      C.step(NdOp::INT_ADD, C.step(NdOp::INT_ADD, C.Stack, High), 1),
      C.step(NdOp::INT_SUB, C.step(NdOp::INT_ADD, C.Stack, Low), 1),
      C.step(NdOp::INT_SUB, C.Stack, Low)};
  for (const auto &E : Invalid) {
    EXPECT_FALSE(C.Writer.frameDisplacement(*E));
    EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*E));
  }
  // Subtraction must not first negate INT64_MIN: the combined difference fits.
  const auto Difference =
      C.step(NdOp::INT_SUB, C.step(NdOp::INT_SUB, C.Stack, Low), 1);
  EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Difference), High);
  const auto Sum =
      C.step(NdOp::INT_ADD, C.step(NdOp::INT_ADD, C.Stack, High), Low);
  EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Sum), -1);
}

TEST(CDisplayFrameRecord, AliasAndParentFrameRebasesCannotOverflow) {
  FrameDisplacementCase C;
  constexpr int64_t Low = std::numeric_limits<int64_t>::min();
  constexpr int64_t High = std::numeric_limits<int64_t>::max();
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = 17;
  V.Size = 8;
  V.TheArch = Arch::X64;
  const auto Alias = HighExpr::makeVar(V, C.Stack->Type);
  C.Writer.FrameAliases[C.Writer.varName(V)] = High;
  EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(
      *C.step(NdOp::INT_ADD, Alias, 1)));
  V.Kind = MedVar::Param;
  V.Id = 1;
  const auto Parent = HighExpr::makeVar(V, C.Stack->Type);
  EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*Parent), -64);
  EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(
      *C.step(NdOp::INT_ADD, Parent, Low)));
  EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(
                *C.step(NdOp::INT_ADD, Parent, Low + 64)),
            Low);
}

TEST(CDisplayFrameRecord,
     DisplayFrameNeighborsDoNotOverflowOrAuthorizeStorage) {
  FrameDisplacementCase C;
  // An `__except` body printed inside its parent runs with the parent's frame
  // pointer, whose display neighbors this walk names.
  C.Function.ExceptionMetadata.emplace();
  C.Function.ExceptionMetadata->Encoding = ExceptionEncoding::X64UnwindV1;
  C.Writer.InEHClauseBody = true;
  MedVar FP = C.Stack->Var;
  FP.RegOff = getTargetRegInfo(Arch::X64).FramePointer;
  const auto Root = HighExpr::makeVar(FP, C.Stack->Type);
  for (int64_t Offset : {std::numeric_limits<int64_t>::min(),
                         std::numeric_limits<int64_t>::max()}) {
    C.Writer.FrameSlots.clear();
    C.Writer.FrameSlots[Offset].Name = "edge";
    const auto Address = C.step(NdOp::INT_ADD, Root, Offset);
    EXPECT_EQ(C.Writer.frameDisplacement(*Address), Offset);
    EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*Address));
  }
}

// Only an EH runtime that calls funclets enters code with its parent's frame
// pointer.  Where the table lands in the function itself (DWARF, compact
// unwind, ARM EHABI) or Go calls no handler, a function that reads a frame
// pointer it never set holds its caller's, and no slot of its own is there.
// The x64 Windows runtime passes a funclet that frame in RDX, never in RBP.
TEST(CDisplayFrameRecord, TheEntryFramePointerIsTheParentsOnlyInFunclets) {
  FrameDisplacementCase C;
  MedVar FP = C.Stack->Var;
  FP.RegOff = getTargetRegInfo(Arch::X64).FramePointer;
  const auto Address =
      C.step(NdOp::INT_SUB, HighExpr::makeVar(FP, C.Stack->Type), 8);
  C.Writer.FrameSlots[-8].Name = "slot";
  C.Function.ExceptionMetadata.emplace();
  for (ExceptionEncoding Encoding :
       {ExceptionEncoding::DwarfFDE, ExceptionEncoding::CompactUnwind,
        ExceptionEncoding::ARMEHABIGeneric, ExceptionEncoding::GoFuncTable,
        ExceptionEncoding::X64UnwindV1, ExceptionEncoding::X64UnwindV2}) {
    C.Function.ExceptionMetadata->Encoding = Encoding;
    EXPECT_FALSE(C.Writer.frameDisplacement(*Address))
        << getExceptionEncodingName(Encoding);
    // The body of a clause runs in the function's own frame.
    C.Writer.InEHClauseBody = true;
    EXPECT_EQ(C.Writer.frameDisplacement(*Address), -8)
        << getExceptionEncodingName(Encoding);
    C.Writer.InEHClauseBody = false;
  }
}

TEST(CDisplayFrameRecord, OffsetWalkStopsAtTheExistingBound) {
  FrameDisplacementCase C;
  auto Address = C.Stack;
  for (unsigned I = 0; I != limits::kMaxFrameDisplacementDepth; ++I)
    Address = C.step(NdOp::INT_ADD, Address, 1);
  EXPECT_FALSE(C.Writer.frameDisplacement(*Address));
  EXPECT_FALSE(C.Writer.certifiedFrameStorageDisplacement(*Address));
  EXPECT_EQ(C.Writer.FrameDisplacementDepth, 0u);
  EXPECT_EQ(C.Writer.certifiedFrameStorageDisplacement(*C.Stack), 0);
}

TEST(CDisplayFrameRecord, TypedOffsetsAndOverlaysCannotWrapIntoMembers) {
  FrameDisplacementCase C;
  constexpr int64_t Low = std::numeric_limits<int64_t>::min();
  constexpr int64_t High = std::numeric_limits<int64_t>::max();
  for (const auto &E :
       {C.step(NdOp::INT_ADD, C.step(NdOp::INT_ADD, C.Stack, High), 1),
        C.step(NdOp::INT_SUB, C.step(NdOp::INT_ADD, C.Stack, Low), 1),
        C.step(NdOp::INT_SUB, C.Stack, Low)})
    EXPECT_FALSE(C.Writer.typedPointerOffset(*E));
  const auto Difference =
      C.step(NdOp::INT_SUB, C.step(NdOp::INT_SUB, C.Stack, Low), 1);
  const auto Offset = C.Writer.typedPointerOffset(*Difference);
  ASSERT_TRUE(Offset);
  EXPECT_EQ(Offset->first, C.Stack.get());
  EXPECT_EQ(Offset->second, static_cast<uint64_t>(High));
  const auto Last = C.step(NdOp::INT_ADD, C.Stack, High);
  EXPECT_FALSE(C.Writer.frameOverlayDisplacement(*Last, 1));
  EXPECT_EQ(C.Writer.frameOverlayDisplacement(*Last, 0), High);
  const auto First = C.step(NdOp::INT_ADD, C.Stack, Low);
  EXPECT_EQ(C.Writer.frameOverlayDisplacement(*First, UINT64_MAX), High);
}

TEST(CDisplayFrameRecord, DistantFrameSlotsCannotBecomeTypedMembers) {
  FrameDisplacementCase C;
  RecordContext Debug;
  constexpr int64_t Low = std::numeric_limits<int64_t>::min();
  auto &Slot = C.Writer.FrameSlots[Low];
  Slot.Name = "edge";
  Slot.Type = Debug.Record;
  EXPECT_TRUE(C.Writer.frameTypedMemberType(Low + 8, 8));
  EXPECT_FALSE(C.Writer.frameTypedMemberType(0, 8));
  EXPECT_FALSE(C.Writer.frameTypedMemberAccess(0, 8));
  EXPECT_FALSE(
      C.Writer.frameTypedMemberType(std::numeric_limits<int64_t>::max(), 8));
}

TEST(CDisplayFrameRecord, ProvenFrameChecksDoNotTakeTheSlotsAddress) {
  for (Arch A : {Arch::MIPS32EL, Arch::ARM, Arch::X86}) {
    FrameDisplacementCase C(A);
    HighStmt Guard;
    Guard.Kind = StmtKind::Call;
    auto &Call = Guard.CallExpr;
    Call = std::make_shared<HighExpr>();
    Call->Kind = ExprKind::Call;
    Call->IntrinsicId = Intrinsic::RequireAligned;
    Call->Operands = {C.step(NdOp::INT_SUB, C.Stack, 16),
                      HighExpr::makeConst(4, 8)};
    C.Function.Body = {Guard};
    EXPECT_TRUE(C.Writer.frameStorageAlignmentHolds(*Call));
    C.Writer.collectNamedFrameSlots(C.Function);
    EXPECT_TRUE(C.Writer.FrameSlots.empty());
    // Neither an over-aligned access nor a misaligned one can be
    // discharged using the machine's entry guarantee.
    Call->Operands[1] = HighExpr::makeConst(16, 8);
    EXPECT_FALSE(C.Writer.frameStorageAlignmentHolds(*Call));
    Call->Operands = {C.step(NdOp::INT_SUB, C.Stack, 15),
                      HighExpr::makeConst(4, 8)};
    EXPECT_FALSE(C.Writer.frameStorageAlignmentHolds(*Call));
    C.Writer.collectNamedFrameSlots(C.Function);
    EXPECT_FALSE(C.Writer.FrameSlots.empty());
  }
}

TEST(CDisplayFrameRecord, AlignmentChecksUseOffsetResiduesWithoutOverflow) {
  for (Arch A : {Arch::X64, Arch::AArch64}) {
    FrameDisplacementCase C(A);
    C.Writer.FrameStorageActive = true;
    C.Writer.ProjectFrameAliasesIntoStorage = true;
    const uint64_t Residue = A == Arch::X64 ? 8 : 0;
    for (const int64_t Offset :
         {std::numeric_limits<int64_t>::max(),
          std::numeric_limits<int64_t>::max() - 7,
          std::numeric_limits<int64_t>::min(), int64_t(-8), int64_t(-9)}) {
      for (const uint64_t Alignment : {1, 2, 4, 8, 16}) {
        HighExpr Check;
        Check.Kind = ExprKind::Call;
        Check.IntrinsicId = Intrinsic::RequireAligned;
        Check.Operands = {C.step(NdOp::INT_ADD, C.Stack, Offset),
                          HighExpr::makeConst(Alignment, 8)};
        EXPECT_EQ(
            C.Writer.frameStorageAlignmentHolds(Check),
            ((static_cast<uint64_t>(Offset) + Residue) & (Alignment - 1)) == 0);
      }
    }
  }
}
