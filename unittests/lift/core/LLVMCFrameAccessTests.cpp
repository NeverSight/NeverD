//===- LLVMCFrameAccessTests.cpp - Typed frame reads -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep typed frame members in the LLVM load's pointer or integer carrier.
///
//===----------------------------------------------------------------------===//

#include "FrameObjects.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/debug/DebugContext.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
#include <string>
#include <vector>

using namespace neverd;

namespace {
class FrameRecordDebug : public NullDebugContext {
public:
  std::optional<VariableSym> resolveVariable(va_t Function,
                                             int64_t Offset) const override {
    if (Function != 0x140001000 || Offset != -16)
      return std::nullopt;
    auto Record = NdType::makeNamedRecord("Readback", 16);
    Record->FieldDisplayNames = {"pointer", "bits"};
    Record->FieldDisplayOffsets = {0, 8};
    Record->FieldDisplayTypes = {NdType::makePtr(NdType::makeVoid()),
                                 NdType::makeInt(8, false)};
    VariableSym Variable;
    Variable.Name = "record";
    Variable.Type = Record;
    Variable.StackOffset = Offset;
    return Variable;
  }
  bool hasInfo() const override { return true; }
};
} // namespace

TEST(LLVMCFrameAccess, EqualWidthIntegerAccessesPreserveFrameRecordBytes) {
  constexpr va_t Entry = 0x140001000;
  class DebugInfo : public NullDebugContext {
  public:
    std::optional<VariableSym> resolveVariable(va_t Function,
                                               int64_t Offset) const override {
      if (Function != Entry || Offset != -16)
        return std::nullopt;
      auto Record = NdType::makeNamedRecord("Noisy", 4);
      Record->FieldDisplayAlignment = 4;
      Record->FieldDisplayOffsets = {0};
      Record->FieldDisplayNames = {"id"};
      Record->FieldDisplayTypes = {NdType::makeInt(4)};
      VariableSym Variable;
      Variable.Name = "object";
      Variable.Type = Record;
      Variable.StackOffset = Offset;
      return Variable;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare void @observe(ptr)
    define i32 @update(i32 %word) {
      %frame = alloca [64 x i8], align 16
      %frame_end = getelementptr i8, ptr %frame, i64 40
      %rsp_init = ptrtoint ptr %frame_end to i64
      %before = add i64 %rsp_init, -24
      %address = inttoptr i64 %before to ptr
      %at = add i64 %rsp_init, -16
      %object = inttoptr i64 %at to ptr
      store i32 %word, ptr %object
      call void @observe(ptr %address)
      %value = load i32, ptr %object
      ret i32 %value
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto *Function = Module->getFunction("update");
  rewrite_source::setOriginalVA(*Function, Entry);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "struct Noisy { int32_t id; };\n";
    Definitions.Records = Definitions.Tags = {{"Noisy", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(
      LLVMCEmitter().emit(*Module, OS, Options, &Debug, nullptr, Function));
  ASSERT_NE(Source.find("Noisy object;"), std::string::npos) << Source;
  const std::string Program = Source + R"(
    void observe(void *address) {
      uint32_t *word = (uint32_t *)((char *)address + 8);
      *word ^= 0x81abcdefu;
    }
    int main(void) {
      return update(0xd1234567u) != (0xd1234567u ^ 0x81abcdefu);
    }
  )";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program,
                                              {Level, "-fno-strict-aliasing"});
}

TEST(LLVMCFrameAccess, OrdinaryStoresAfterACallUseTheTestedValue) {
  // The two outputs are independent of any frame slot. A zero test on
  // the preceding call's adjusted result must not turn either store into
  // a copy of the call or suppress it on the taken path.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    declare i32 @next_word(i32)
    define i32 @fill_words(ptr %out, i32 %seed) {
      %raw = call i32 @next_word(i32 %seed)
      %old = load i32, ptr %out
      %sum = xor i32 %raw, %old
      %zero = icmp eq i32 %sum, 0
      br i1 %zero, label %done, label %write
    write:
      %second = getelementptr i32, ptr %out, i32 1
      %next = add i32 %sum, 1
      store i32 %sum, ptr %out
      store i32 %next, ptr %second
      br label %done
    done:
      ret i32 %sum
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  const std::string Program = Source + R"(
    uint32_t next_word(uint32_t seed) { return seed ^ 7u; }
    int main(void) {
      uint32_t out[] = { 5, 19 };
      if (fill_words(out, 2) || out[0] != 5 || out[1] != 19)
        return 1;
      return fill_words(out, 8) != 10 || out[0] != 10 || out[1] != 11;
    }
  )";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program,
                                              {Level, "-fno-strict-aliasing"});
}

TEST(LLVMCFrameAccess, CallKeepsMaterializedStackCursor) {
  // A long chain of pushes can put the callback argument exactly at an
  // expression split. Synthesizing a frame field must not drop its producer.
  llvm::LLVMContext Context;
  llvm::Module Module("stack-cursor", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *I64 = B.getInt64Ty();
  auto *Read = llvm::Function::Create(
      llvm::FunctionType::get(I64, {I64}, false),
      llvm::GlobalValue::ExternalLinkage, "read_slot", Module);
  auto *Function = llvm::Function::Create(llvm::FunctionType::get(I64, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "read_frame", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 160),
                               nullptr, "frame");
  auto *End =
      B.CreateInBoundsGEP(B.getInt8Ty(), Frame, B.getInt64(136), "frame_end");
  llvm::Value *Cursor = B.CreatePtrToInt(End, I64, "rsp_init");
  for (unsigned I = 0; I < 15; ++I)
    Cursor = B.CreateSub(Cursor, B.getInt64(8), "push");
  B.CreateStore(B.getInt64(12345),
                B.CreateInBoundsGEP(B.getInt8Ty(), Frame, B.getInt64(16)));
  B.CreateRet(B.CreateCall(Read, {Cursor}));

  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options));
  const std::string Program = Source + R"(
    uint64_t read_slot(uint64_t address) {
      uint64_t value;
      __builtin_memcpy(&value, (void *)(uintptr_t)address, sizeof(value));
      return value;
    }
    int main(void) { return read_frame() != 12345; }
  )";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program,
                                              {Level, "-Werror=uninitialized"});
}

TEST(LLVMCFrameAccess, RemainderReadsTheActualFrameMember) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare void @fill(ptr)
    declare void @observe(ptr)
    define i32 @read_tail() {
      %frame = alloca [64 x i8], align 16
      %frame_end = getelementptr i8, ptr %frame, i64 40
      %rsp_init = ptrtoint ptr %frame_end to i64
      %at = sub i64 %rsp_init, 16
      %slot = inttoptr i64 %at to ptr
      call void @fill(ptr %slot)
      %word = load i32, ptr %slot
      %tail = urem i32 %word, 1000
      %rounded = sub i32 %word, %tail
      store i32 %rounded, ptr %slot
      call void @observe(ptr %slot)
      ret i32 %tail
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  const std::string Program = Source + R"(
    void fill(void *address) {
      uint32_t value = 12345;
      __builtin_memcpy(address, &value, sizeof(value));
    }
    static uint32_t rounded;
    void observe(void *address) {
      __builtin_memcpy(&rounded, address, sizeof(rounded));
    }
    int main(void) { return read_tail() != 345 || rounded != 12000; }
  )";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program,
                                              {Level, "-Werror=uninitialized"});
}

TEST(LLVMCFrameAccess, MsvcInvokeCanReadBeyondTheLocalAtItsFrameAddress) {
  FrameRecordDebug Debug;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i32 @neverd_eh_msvc_invoke(ptr, ptr, ptr, i64, i64, ptr, ptr)
    define i32 @read_parent_frame(i32 %word) {
      %frame = alloca [64 x i8], align 16
      %frame_end = getelementptr i8, ptr %frame, i64 40
      %rsp_init = ptrtoint ptr %frame_end to i64
      %at = add i64 %rsp_init, -16
      %parent = inttoptr i64 %at to ptr
      %slot = getelementptr i8, ptr %frame, i64 48
      store i32 %word, ptr %slot
      %result = call i32 @neverd_eh_msvc_invoke(ptr null, ptr null, ptr null,
                                                i64 0, i64 0, ptr %parent, ptr null)
      ret i32 %result
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto *Function = Module->getFunction("read_parent_frame");
  rewrite_source::setOriginalVA(*Function, 0x140001000);
  Function->addFnAttr(windows_eh_md::MsvcSourceLowered);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(
      LLVMCEmitter().emit(*Module, OS, Options, &Debug, nullptr, Function));
  // The debug record spans sixteen bytes. The funclet reads another slot
  // twenty-four bytes from the frame address.
  ASSERT_EQ(Source.find(", &record,"), std::string::npos) << Source;
  const std::string Program = Source + R"(
    uint32_t neverd_eh_msvc_invoke(void *thunk, void *call, void *table,
                                   uint64_t state, uint64_t floor,
                                   void *frame, void *continuation) {
      uint32_t word;
      __builtin_memcpy(&word, (char *)frame + 24, sizeof(word));
      return word;
    }
    int main(void) { return read_parent_frame(0x1234abcd) != 0x1234abcd; }
  )";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level});
}

TEST(LLVMCFrameAccess, DeclaredMembersKeepLoadCarriersAcrossMutation) {
  // One read must be captured before refill; the later read can be composed
  // at its use. Both use the LLVM carrier even when the C member differs.
  for (const BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    for (bool PointerLoad : {false, true}) {
      SCOPED_TRACE(PointerLoad);
      FrameRecordDebug Debug;
      llvm::LLVMContext Context;
      llvm::Module Module("frame-member-carriers", Context);
      auto *I8 = llvm::Type::getInt8Ty(Context);
      auto *I64 = llvm::Type::getInt64Ty(Context);
      auto *Pointer = llvm::PointerType::getUnqual(Context);
      auto *FillType = llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                               {Pointer}, false);
      auto *Fill = llvm::Function::Create(
          FillType, llvm::GlobalValue::ExternalLinkage, "fill", Module);
      auto *Refill = llvm::Function::Create(
          FillType, llvm::GlobalValue::ExternalLinkage, "refill", Module);
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(I64, false),
          llvm::GlobalValue::ExternalLinkage, "read_frame", Module);
      rewrite_source::setOriginalVA(*Function, 0x140001000);
      llvm::IRBuilder<> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Frame =
          Builder.CreateAlloca(llvm::ArrayType::get(I8, 64), nullptr, "frame");
      auto *End = Builder.CreateInBoundsGEP(
          I8, Frame, llvm::ConstantInt::get(I64, 40), "frame_end");
      auto *Rsp = Builder.CreatePtrToInt(End, I64, "rsp_init");
      auto *Home = Builder.CreateIntToPtr(
          Builder.CreateSub(Rsp, llvm::ConstantInt::get(I64, 16)), Pointer,
          "home");
      auto *Address =
          PointerLoad
              ? Builder.CreateGEP(I8, Home, llvm::ConstantInt::get(I64, 8))
              : Home;
      llvm::Type *Carrier =
          PointerLoad ? static_cast<llvm::Type *>(Pointer) : I64;
      Builder.CreateCall(Fill, {Home});
      auto *Before = Builder.CreateLoad(Carrier, Address, "before");
      Builder.CreateCall(Refill, {Home});
      auto *After = Builder.CreateLoad(Carrier, Address, "after");
      const auto Bits = [&](llvm::Value *Value) {
        return PointerLoad ? Builder.CreatePtrToInt(Value, I64) : Value;
      };
      Builder.CreateRet(Builder.CreateSub(Bits(After), Bits(Before)));

      std::string Source;
      llvm::raw_string_ostream Stream(Source);
      CEmitterOptions Options;
      Options.EmitIncludes = false;
      Options.TheArch = Arch::X64;
      Options.Format = Format;
      Options.RecordDefinitions = [](const std::vector<TypeRef> &Records) {
        // A member can share its spelling with an unrelated enumerator.
        for (const auto &Record : Records) {
          EXPECT_NE(Record->SourceName, "bits");
          EXPECT_NE(Record->SourceName, "pointer");
        }
        CRecordDefinitions Definitions;
        Definitions.Text =
            "struct Readback { void *pointer; uint64_t bits; };\n";
        Definitions.Records = {{"Readback", false}};
        Definitions.Tags = {{"Readback", false}};
        return Definitions;
      };
      ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, &Debug, nullptr,
                                      Function));
      Stream.flush();
      const auto Read = Source.find("before0 = ");
      ASSERT_NE(Read, std::string::npos) << Source;
      EXPECT_LT(Read, Source.find("refill(&record)")) << Source;
      EXPECT_NE(Source.find(PointerLoad ? "record.bits" : "record.pointer"),
                std::string::npos)
          << Source;
      Options.EmitIncludes = true;
      std::string WithTypes;
      llvm::raw_string_ostream Out(WithTypes);
      ASSERT_TRUE(
          LLVMCEmitter().emit(Module, Out, Options, &Debug, nullptr, Function));
      EXPECT_NE(WithTypes.find("struct Readback {"), std::string::npos)
          << WithTypes;
      EXPECT_NE(WithTypes.find(PointerLoad ? "record.bits" : "record.pointer"),
                std::string::npos)
          << WithTypes;
      const std::string Program = R"c(
#include <stdint.h>
typedef struct Readback { void *pointer; uint64_t bits; } Readback;
void fill(void *);
void refill(void *);
)c" + Source + R"c(
static unsigned char values[16];
static unsigned fills, refills;
void fill(void *out) {
  struct Readback *record = out;
  ++fills;
  record->pointer = &values[1];
  record->bits = (uintptr_t)&values[1];
}
void refill(void *out) {
  struct Readback *record = out;
  ++refills;
  record->pointer = &values[6];
  record->bits = (uintptr_t)&values[6];
}
int main(void) {
  return read_frame() != 5 || fills != 1 || refills != 1;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Program, {Level, "-Werror=int-conversion",
                      "-Werror=incompatible-pointer-types"});
    }
  }
}

TEST(LLVMCFrameAccess, ARecordLocalWithoutDefinitionsIsItsBytes) {
  // A unit given no record definitions declares the records it names
  // incomplete, and a local debug information types as one by value is its
  // bytes, aligned for it: an object of an incomplete type has no storage.
  // The code reads it through casts, as it names no member then.
  FrameRecordDebug Debug;
  llvm::LLVMContext Context;
  llvm::Module Module("frame-record-bytes", Context);
  auto *I8 = llvm::Type::getInt8Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Fill = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "fill", Module);
  auto *Function = llvm::Function::Create(llvm::FunctionType::get(I64, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "read_frame", Module);
  rewrite_source::setOriginalVA(*Function, 0x140001000);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Frame =
      Builder.CreateAlloca(llvm::ArrayType::get(I8, 64), nullptr, "frame");
  auto *End =
      Builder.CreateInBoundsGEP(I8, Frame, llvm::ConstantInt::get(I64, 40));
  auto *Rsp = Builder.CreatePtrToInt(End, I64, "rsp_init");
  auto *Home = Builder.CreateIntToPtr(
      Builder.CreateSub(Rsp, llvm::ConstantInt::get(I64, 16)), Pointer, "home");
  Builder.CreateCall(Fill, {Home});
  auto *Bits = Builder.CreateLoad(
      I64, Builder.CreateGEP(I8, Home, llvm::ConstantInt::get(I64, 8)));
  Builder.CreateRet(Bits);

  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, &Debug));
  Stream.flush();
  EXPECT_NE(Source.find("uint8_t record[16]"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("Readback record"), std::string::npos) << Source;
  const std::string Program = R"c(
#include <stdint.h>
typedef struct Readback Readback;
void fill(void *);
)c" + Source + R"c(
void fill(void *out) {
  uint64_t *words = out;
  words[0] = 3;
  words[1] = 11;
}
int main(void) { return read_frame() != 11; }
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program, {Level, "-Werror=int-conversion",
                  "-Werror=incompatible-pointer-types"});
}

TEST(LLVMCFrameAccess, AWideStoreToARecordIsItsBytesOrItsBits) {
  // Go clears a 40-byte addrRanges local with three 16-byte stores, at its
  // start, its third word and its fourth, and moves a 16-byte funcInfo in
  // one: the first is no assignment of the whole record, and no 16-byte
  // scalar of the record's alignment views it, so its bytes are copied; the
  // last writes the record whole, from the integer's bits.
  class WideDebug : public NullDebugContext {
  public:
    std::optional<VariableSym> resolveVariable(va_t Function,
                                               int64_t Offset) const override {
      if (Function != 0x140001000 || (Offset != -48 && Offset != -64))
        return std::nullopt;
      const TypeRef Word = NdType::makeInt(8, false);
      const TypeRef Pointer = NdType::makePtr(NdType::makeVoid());
      VariableSym Variable;
      Variable.StackOffset = Offset;
      if (Offset == -48) {
        auto Record = NdType::makeNamedRecord("Ranges", 40);
        Record->FieldDisplayNames = {"array", "len", "cap", "total", "stat"};
        Record->FieldDisplayOffsets = {0, 8, 16, 24, 32};
        Record->FieldDisplayTypes = {Pointer, Word, Word, Word, Pointer};
        Variable.Name = "ranges";
        Variable.Type = Record;
      } else {
        auto Record = NdType::makeNamedRecord("Pair", 16);
        Record->FieldDisplayNames = {"fn", "datap"};
        Record->FieldDisplayOffsets = {0, 8};
        Record->FieldDisplayTypes = {Pointer, Pointer};
        Variable.Name = "pair";
        Variable.Type = Record;
      }
      return Variable;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  llvm::LLVMContext Context;
  llvm::Module Module("frame-record-wide-stores", Context);
  auto *I8 = llvm::Type::getInt8Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *I128 = llvm::Type::getInt128Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Observe = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                              {Pointer, Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "observe", Module);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {I64, I64},
                              false),
      llvm::GlobalValue::ExternalLinkage, "clear_and_move", Module);
  rewrite_source::setOriginalVA(*Function, 0x140001000);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Frame =
      Builder.CreateAlloca(llvm::ArrayType::get(I8, 128), nullptr, "frame");
  auto *End = Builder.CreateInBoundsGEP(
      I8, Frame, llvm::ConstantInt::get(I64, 96), "frame_end");
  stateFrameObjects(Frame, 96, {{-64, -48}, {-48, -8}});
  auto *Rsp = Builder.CreatePtrToInt(End, I64, "rsp_init");
  const auto At = [&](int64_t Offset) {
    return Builder.CreateIntToPtr(
        Builder.CreateAdd(Rsp, llvm::ConstantInt::getSigned(I64, Offset)),
        Pointer);
  };
  for (const int64_t Offset : {-48, -32, -24})
    Builder.CreateAlignedStore(llvm::ConstantInt::get(I128, 0), At(Offset),
                               llvm::Align(1));
  auto *Arguments = Function->arg_begin();
  llvm::Value *Low = Builder.CreateZExt(&Arguments[0], I128);
  llvm::Value *High =
      Builder.CreateShl(Builder.CreateZExt(&Arguments[1], I128), 64);
  Builder.CreateAlignedStore(Builder.CreateOr(Low, High), At(-64),
                             llvm::Align(1));
  Builder.CreateCall(Observe, {At(-48), At(-64)});
  Builder.CreateRetVoid();

  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text =
        "struct Ranges { void *array; uint64_t len; uint64_t cap; "
        "uint64_t total; void *stat; };\n"
        "struct Pair { void *fn; void *datap; };\n";
    Definitions.Records = {{"Ranges", false}, {"Pair", false}};
    Definitions.Tags = {{"Ranges", false}, {"Pair", false}};
    return Definitions;
  };
  ASSERT_TRUE(
      LLVMCEmitter().emit(Module, Stream, Options, &Debug, nullptr, Function));
  Stream.flush();
  EXPECT_NE(Source.find("&ranges"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("ranges = "), std::string::npos) << Source;
  EXPECT_NE(Source.find("__builtin_bit_cast("), std::string::npos) << Source;
  const std::string Program = R"c(
#include <stdint.h>
typedef struct Ranges { void *array; uint64_t len; uint64_t cap;
                        uint64_t total; void *stat; } Ranges;
typedef struct Pair { void *fn; void *datap; } Pair;
void observe(void *, void *);
)c" + Source + R"c(
static int seen;
void observe(void *r, void *p) {
  const struct Ranges *ranges = r;
  const struct Pair *pair = p;
  seen = !ranges->array && !ranges->len && !ranges->cap && !ranges->total &&
         !ranges->stat && (uintptr_t)pair->fn == 0x1234 &&
         (uintptr_t)pair->datap == 0x5678;
}
int main(void) {
  clear_and_move(0x1234, 0x5678);
  return !seen;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program, {Level, "-Werror=int-conversion",
                  "-Werror=incompatible-pointer-types"});
}

TEST(LLVMCFrameAccess, SpecialMembersReceiveTheDeclaredFrameAddress) {
  // The same object address reaches a differently typed base and its
  // matching owner, in either an integer or an LLVM pointer carrier.
  for (bool Integer : {false, true}) {
    SCOPED_TRACE(Integer);
    FrameRecordDebug Debug;
    llvm::LLVMContext Context;
    llvm::Module Module("member-receiver", Context);
    auto *I8 = llvm::Type::getInt8Ty(Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Pointer = llvm::PointerType::getUnqual(Context);
    auto *Unary = llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                          {Pointer}, false);
    auto *Fill = llvm::Function::Create(
        Unary, llvm::GlobalValue::ExternalLinkage, "fill", Module);
    auto *Receiver = Integer ? llvm::FunctionType::get(
                                   llvm::Type::getVoidTy(Context), {I64}, false)
                             : Unary;
    auto *Drop = llvm::Function::Create(
        Receiver, llvm::GlobalValue::ExternalLinkage, "Meter_dtor", Module);
    auto *Finish = llvm::Function::Create(
        Receiver, llvm::GlobalValue::ExternalLinkage, "Readback_dtor", Module);
    auto *Function = llvm::Function::Create(llvm::FunctionType::get(I64, false),
                                            llvm::GlobalValue::ExternalLinkage,
                                            "release_meter", Module);
    rewrite_source::setOriginalVA(*Function, 0x140001000);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Frame =
        Builder.CreateAlloca(llvm::ArrayType::get(I8, 64), nullptr, "frame");
    auto *End = Builder.CreateInBoundsGEP(
        I8, Frame, llvm::ConstantInt::get(I64, 40), "frame_end");
    auto *Rsp = Builder.CreatePtrToInt(End, I64, "rsp_init");
    auto *Home = Builder.CreateIntToPtr(
        Builder.CreateSub(Rsp, llvm::ConstantInt::get(I64, 16)), Pointer,
        "home");
    Builder.CreateCall(Fill, {Home});
    auto *Member = Builder.CreateGEP(I8, Home, llvm::ConstantInt::get(I64, 8));
    auto *Before = Builder.CreateLoad(I64, Member, "before");
    auto *Address = Integer ? Builder.CreatePtrToInt(Home, I64) : Home;
    Builder.CreateCall(Drop, {Address});
    auto *After = Builder.CreateLoad(I64, Member, "after");
    Builder.CreateCall(Finish, {Address});
    Builder.CreateRet(Builder.CreateSub(After, Before));

    CEmitterOptions Options;
    Options.EmitIncludes = false;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
      CRecordDefinitions Definitions;
      Definitions.Text = "struct Readback { void *pointer; uint64_t bits; };\n";
      Definitions.Records = {{"Readback", false}};
      Definitions.Tags = {{"Readback", false}};
      return Definitions;
    };
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, &Debug, nullptr,
                                    Function));
    Stream.flush();
    EXPECT_NE(Source.find("Readback_dtor(&record)"), std::string::npos)
        << Source;
    const std::string Program = R"c(
#include <stdint.h>
struct Readback { void *pointer; uint64_t bits; };
)c" + Source + R"c(
static Readback *outer;
static int seen;
void fill(void *p) { outer = p; outer->bits = 42; }
void Meter_dtor(Meter *p) {
  if (seen == 0 && (void *)p == outer) { seen = 1; outer->bits = 49; }
}
void Readback_dtor(Readback *p) {
  if (seen == 1 && p == outer) seen = 2;
}
int main(void) { return release_meter() != 7 || seen != 2; }
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program, {Level, "-Werror=incompatible-pointer-types"});
  }
}

TEST(LLVMCFrameAccess, ACallTypedRecordWithoutDefinitionsIsItsBytes) {
  // A whole unit given no record definitions declares a record a callee's
  // parameter types a local as (Go's addrRanges.cloneInto) as its bytes,
  // aligned as the record is. The stores into the record, whole or not,
  // write those bytes, and none writes the frame's own bytes in their place;
  // a 16-byte one copies them, as no 16-byte integer views bytes aligned for
  // eight-byte words.
  class CalleeDebug : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x140002000)
        return std::nullopt;
      const TypeRef Word = NdType::makeInt(8, false);
      const TypeRef Pointer = NdType::makePtr(NdType::makeVoid());
      auto Ranges = NdType::makeNamedRecord("Ranges", 40);
      Ranges->FieldDisplayNames = {"array", "len", "cap", "total", "stat"};
      Ranges->FieldDisplayOffsets = {0, 8, 16, 24, 32};
      Ranges->FieldDisplayTypes = {Pointer, Word, Word, Word, Pointer};
      Ranges->Alignment = 8;
      auto Pair = NdType::makeNamedRecord("Pair", 8);
      Pair->FieldDisplayNames = {"span"};
      Pair->FieldDisplayOffsets = {0};
      Pair->FieldDisplayTypes = {Pointer};
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "observe";
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"ranges", NdType::makePtr(Ranges)},
                         {"pair", NdType::makePtr(Pair)}};
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  llvm::LLVMContext Context;
  llvm::Module Module("call-typed-record-bytes", Context);
  auto *I8 = llvm::Type::getInt8Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *I128 = llvm::Type::getInt128Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Observe = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                              {Pointer, Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "observe", Module);
  rewrite_source::setOriginalVA(*Observe, 0x140002000);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {I64, I64},
                              false),
      llvm::GlobalValue::ExternalLinkage, "clear_and_keep", Module);
  rewrite_source::setOriginalVA(*Function, 0x140001000);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Frame =
      Builder.CreateAlloca(llvm::ArrayType::get(I8, 128), nullptr, "frame");
  auto *End = Builder.CreateInBoundsGEP(
      I8, Frame, llvm::ConstantInt::get(I64, 96), "frame_end");
  stateFrameObjects(Frame, 96, {{-64, -56}, {-48, -8}});
  auto *Rsp = Builder.CreatePtrToInt(End, I64, "rsp_init");
  const auto At = [&](int64_t Offset) {
    return Builder.CreateIntToPtr(
        Builder.CreateAdd(Rsp, llvm::ConstantInt::getSigned(I64, Offset)),
        Pointer);
  };
  auto *Arguments = Function->arg_begin();
  for (const int64_t Offset : {-48, -32, -24})
    Builder.CreateAlignedStore(llvm::ConstantInt::get(I128, 0), At(Offset),
                               llvm::Align(1));
  Builder.CreateAlignedStore(&Arguments[1], At(-16), llvm::Align(8));
  Builder.CreateAlignedStore(&Arguments[0], At(-64), llvm::Align(8));
  Builder.CreateCall(Observe, {At(-48), At(-64)});
  Builder.CreateRetVoid();

  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, &Debug));
  Stream.flush();
  EXPECT_NE(Source.find("_Alignas(8) uint8_t"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__int128 *)&"), std::string::npos) << Source;
  const std::string Program = R"c(
#include <stdint.h>
#include <string.h>
typedef struct Ranges Ranges;
typedef struct Pair Pair;
)c" + Source + R"c(
static int seen;
void observe(void *r, void *p) {
  uint64_t words[5], span;
  memcpy(words, r, sizeof words);
  memcpy(&span, p, sizeof span);
  seen = !words[0] && !words[1] && !words[2] && !words[3] &&
         words[4] == 0x5678 && span == 0x1234;
}
int main(void) {
  clear_and_keep(0x1234, 0x5678);
  return !seen;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program, {Level, "-Werror=int-conversion",
                  "-Werror=incompatible-pointer-types"});
}
