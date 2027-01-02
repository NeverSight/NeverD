//===- LLVMCSourcePointerTests.cpp - Source call pointer bridges --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Execute calls whose source declarations and machine carriers differ.
///
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"

#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

class PointerContext final : public NullDebugContext {
public:
  std::map<va_t, FunctionSym> Functions;
  std::vector<va_t> BoundEntries;
  std::map<va_t, AuthenticatedReturnValueState> Returns;
  bool hasAuthenticatedFunctionSignatures() const override {
    return !Returns.empty();
  }
  AuthenticatedReturnValueState
  resolveAuthenticatedReturnValueState(va_t Entry) const override {
    const auto It = Returns.find(Entry);
    return It == Returns.end() ? AuthenticatedReturnValueState{} : It->second;
  }
  llvm::ArrayRef<va_t> boundFunctionEntries() const override {
    return BoundEntries;
  }
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    const auto It = Functions.find(Address);
    return It == Functions.end() ? std::nullopt : std::optional(It->second);
  }
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    for (const auto &[Address, Function] : Functions)
      if (Function.Name == Name)
        return Function;
    return std::nullopt;
  }
  bool hasInfo() const override { return true; }
};

TEST(LLVMCSourcePointers, ConstantPointerStorageKeepsWritableTargets) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
    target datalayout = "e-p:64:64"
    @left_count = internal global i32 3
    @right_count = internal global i32 5
    @pinned_slot = internal constant ptr @left_count
    @pointer_table = internal constant [2 x ptr] [ptr @left_count, ptr @right_count]
    @moving_slot = internal global ptr @right_count
    define ptr @read_slot() {
      %p = load ptr, ptr @pinned_slot
      ret ptr %p
    }
    define ptr @read_table(i64 %i) {
      %a = getelementptr [2 x ptr], ptr @pointer_table, i64 0, i64 %i
      %p = load ptr, ptr %a
      ret ptr %p
    }
    define ptr @read_moving() {
      %p = load ptr, ptr @moving_slot
      ret ptr %p
    }
  )ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, {}));
  const auto Program = Source + R"c(
_Static_assert(__builtin_types_compatible_p(__typeof__(&pinned_slot),
                                            void *const *), "constant slot");
_Static_assert(__builtin_types_compatible_p(__typeof__(&pointer_table[0]),
                                            void *const *), "constant entries");
_Static_assert(__builtin_types_compatible_p(__typeof__(&moving_slot),
                                            void **), "writable slot");
int main(void) {
  if (read_slot() != read_table(0) || read_moving() != read_table(1)) return 1;
  *(uint32_t *)read_slot() = 9;
  moving_slot = read_table(0);
  return *(uint32_t *)read_moving() != 9 || *(uint32_t *)read_table(1) != 5;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program,
        {Level, "-Werror=incompatible-pointer-types-discards-qualifiers"});
}

TEST(LLVMCSourcePointers, ConstantObjectAddressesCrossOpaquePointerUses) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
    target datalayout = "e-p:64:64"
    %stamp = type { i32, ptr }
    @end_stamp = internal constant %stamp { i32 8, ptr null }
    @empty_range = internal constant [0 x %stamp] zeroinitializer
    @stamp_table = internal constant [2 x %stamp] [
      %stamp { i32 4, ptr @end_stamp }, %stamp { i32 5, ptr @empty_range }]
    @first_stamp = internal constant %stamp { i32 3, ptr @stamp_table }
    @tiny_tag = internal constant [3 x i8] c"ok\00"
    @saved_text = internal constant ptr @tiny_tag
    @saved_stamp = internal constant ptr @first_stamp
    declare ptr @observe_stamp(ptr)
    define ptr @read_stamp() {
      %p = call ptr @observe_stamp(ptr @first_stamp)
      ret ptr %p
    }
    define ptr @get_tag() {
      %p = load ptr, ptr @saved_text
      ret ptr %p
    }
    define ptr @last_stamp() {
      ret ptr @end_stamp
    }
    define ptr @saved_address() {
      %p = load ptr, ptr @saved_stamp
      ret ptr %p
    }
  )ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, {}));
  const auto Program = Source + R"c(
_Static_assert(__builtin_types_compatible_p(__typeof__(&first_stamp),
                                            const __typeof__(first_stamp) *),
               "the object itself stays constant");
static unsigned visits;
void *observe_stamp(void *p) {
  ++visits;
  return p;
}
int main(void) {
  if (read_stamp() != &first_stamp || visits != 1) return 1;
  if (saved_address() != &first_stamp) return 2;
  if (first_stamp.field_1 != stamp_table || get_tag() != tiny_tag) return 3;
  if (stamp_table[1].field_1 != empty_range) return 4;
  return stamp_table[0].field_1 != last_stamp() || last_stamp() != &end_stamp;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program,
        {Level, "-Werror=incompatible-pointer-types-discards-qualifiers"});
}

TEST(LLVMCSourcePointers, ConstructorAddressUsesTheFinalNestedMemberRead) {
  // Projecting the constructor argument during declaration planning can
  // precede the name of the snapshot taken before the field is cleared.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i64 @Ticket_ctor(i64, i64)
    define i64 @fill_ticket(ptr %owner, i64 %slot) {
      %child_at = getelementptr i8, ptr %owner, i64 8
      %child = load i64, ptr %child_at
      store i64 0, ptr %child_at
      %base_at = add i64 %child, 8
      %base_ptr = inttoptr i64 %base_at to ptr
      %base = load i64, ptr %base_ptr
      %offset = shl i64 %slot, 3
      %address = add i64 %offset, %base
      %ignored = call i64 @Ticket_ctor(i64 %address, i64 13)
      ret i64 %slot
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto *Fn = Module->getFunction("fill_ticket");
  rewrite_source::setOriginalVA(*Fn, 0x1000);

  PointerContext Debug;
  auto Word = NdType::makeInt(8, false);
  auto Page = NdType::makeNamedRecord("Page", 16);
  Page->FieldDisplayNames = {"first"};
  Page->FieldDisplayOffsets = {8};
  Page->FieldDisplayTypes = {Word};
  auto Shelf = NdType::makeNamedRecord("Shelf", 16);
  Shelf->FieldDisplayNames = {"page"};
  Shelf->FieldDisplayOffsets = {8};
  Shelf->FieldDisplayTypes = {NdType::makePtr(Page)};
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "fill_ticket";
  Signature.Params = {{"this", NdType::makePtr(Shelf)}, {"slot", Word}};
  Signature.ReturnType = Word;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.EmitIncludes = false;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, &Debug, nullptr, Fn));
  EXPECT_NE(Text.find("->first"), std::string::npos) << Text;
  std::string Program = R"c(
#include <stdint.h>
#define __fastcall
typedef struct { uint64_t pad, first; } Page;
typedef struct { uint64_t pad, page; } Shelf;
)c" + Text + R"c(
static uintptr_t address;
void *Ticket_ctor(Ticket *p, ...) {
  address = (uintptr_t)p;
  return p;
}
int main(void) {
  uint64_t data[4];
  Page page = {0, (uintptr_t)data};
  for (uint64_t i = 0; i < 4; ++i) {
    Shelf shelf = {0, (uintptr_t)&page};
    if (fill_ticket(&shelf, i) != i || shelf.page ||
        address != (uintptr_t)&data[i]) return 1;
  }
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program,
                                              {Level, "-Werror=uninitialized"});
}

TEST(LLVMCSourcePointers, VariadicDebugParametersKeepTheMachineTail) {
  // A call can be lifted with a concrete type for every occupied register.
  // Only the named parameter precedes the ellipsis. The negative word must
  // still reach va_arg as an entire machine word, not a default int.
  for (bool Fixed : {false, true}) {
    SCOPED_TRACE(Fixed);
    llvm::LLVMContext Context;
    llvm::Module Module("debug-tail", Context);
    auto *I32 = llvm::Type::getInt32Ty(Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Signature = Fixed
                          ? llvm::FunctionType::get(I64, {I32, I64, I64}, false)
                          : llvm::FunctionType::get(I64, {I32}, true);
    auto *Reader = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, "read_tail", Module);
    auto *Forward = llvm::Function::Create(
        llvm::FunctionType::get(I64, {I64}, false),
        llvm::GlobalValue::ExternalLinkage, "forward_words", Module);
    rewrite_source::setOriginalVA(*Reader, 0x2000);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Forward));
    Builder.CreateRet(
        Builder.CreateCall(Reader, {Builder.getInt32(7), Forward->getArg(0),
                                    Builder.getInt64(-1)}));
    PointerContext Debug;
    auto &Function = Debug.Functions[0x2000];
    Function.Addr = 0x2000;
    Function.Name = "read_tail";
    Function.Params = {{"tag", NdType::makeInt(4, false)}};
    Function.ReturnType = NdType::makeInt(8, false);
    Function.IsVariadic = true;
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options, &Debug));
    EXPECT_NE(Source.find("read_tail(uint32_t, ...)"), std::string::npos)
        << Source;
    const std::string Program = Source + R"c(
#include <stdarg.h>
uint64_t read_tail(uint32_t tag, ...) {
  va_list ap;
  va_start(ap, tag);
  uint64_t first = va_arg(ap, uint64_t);
  uint64_t last = va_arg(ap, uint64_t);
  va_end(ap);
  return tag == 7 && last == UINT64_MAX ? first : 0;
}
int main(void) {
  uint64_t word = UINT64_C(0x100000003);
  return forward_words(word) != word;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Program, {Level});
  }
}

TEST(LLVMCSourcePointers, VariadicHintsCannotEraseMachineParameters) {
  enum class Form { Preserve, Missing, NonPlatform, Empty, Definition };
  for (Form F : {Form::Preserve, Form::Missing, Form::NonPlatform, Form::Empty,
                 Form::Definition}) {
    SCOPED_TRACE(static_cast<unsigned>(F));
    llvm::LLVMContext Context;
    llvm::Module Module("machine-tail", Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Reader = llvm::Function::Create(
        llvm::FunctionType::get(I64, {I64, I64}, false),
        llvm::GlobalValue::ExternalLinkage, "read_pair", Module);
    rewrite_source::setOriginalVA(*Reader, 0x2000);
    const bool Defined = F == Form::Definition;
    if (Defined) {
      llvm::IRBuilder<> Body(
          llvm::BasicBlock::Create(Context, "entry", Reader));
      Body.CreateRet(Reader->getArg(1));
    }
    auto *Forward = llvm::Function::Create(
        llvm::FunctionType::get(I64, {I64}, false),
        llvm::GlobalValue::ExternalLinkage, "forward_pair", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Forward));
    Builder.CreateRet(
        Builder.CreateCall(Reader, {Builder.getInt64(1), Forward->getArg(0)}));
    PointerContext Debug;
    auto &Function = Debug.Functions[0x2000];
    Function.Addr = 0x2000;
    Function.Name = "read_pair";
    Function.ReturnType = NdType::makeInt(8, false);
    Function.IsVariadic = true;
    Function.PlatformConvention = F != Form::NonPlatform;
    if (F != Form::Empty)
      Function.Params.emplace_back("tag", Function.ReturnType);
    if (F == Form::Missing) {
      Function.Params.emplace_back("word", Function.ReturnType);
      Function.Params.emplace_back("more", Function.ReturnType);
    }
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    Options.PreserveLLVMFunctionTypes = F == Form::Preserve;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options, &Debug));
    if (!Defined) {
      EXPECT_NE(Source.find("read_pair(uint64_t, uint64_t)"), std::string::npos)
          << Source;
      Source += R"c(
uint64_t read_pair(uint64_t tag, uint64_t word) { return word; }
)c";
    }
    Source += R"c(
int main(void) {
  uint64_t word = UINT64_C(0x100000003);
  return forward_pair(word) != word;
}
)c";
    source_call_execution_test::compileAndRun(Source, {"-O2"});
  }
}

TEST(LLVMCSourcePointers, CheckedPrototypeOutranksASyntheticMember) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i64 @Envelope_assign(i64, i64)
    define void @copy_payload(i64 %dst, i64 %src) {
      %r = call i64 @Envelope_assign(i64 %dst, i64 %src)
      ret void
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  PointerContext Debug;
  auto &Signature = Debug.Functions[0x2000];
  auto Pointer = NdType::makePtr(NdType::makeNamedRecord("Payload", 8));
  Signature.Name = "Envelope_assign";
  Signature.Params = {{"this", Pointer}, {"from", Pointer}};
  Signature.ReturnType = Pointer;
  Signature.PrototypeLibrary = "fixture-api";
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
  EXPECT_EQ(Source.find("Envelope*"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
struct Payload { uint64_t word; };
Payload *Envelope_assign(Payload *dst, Payload *src) {
  dst->word = src->word;
  return dst;
}
int main(void) {
  Payload dst = {0}, src = {42};
  copy_payload((uintptr_t)&dst, (uintptr_t)&src);
  return dst.word != 42;
}
)c";
  source_call_execution_test::compileAndRun(
      Program, {"-O2", "-Werror=incompatible-pointer-types"});
}

TEST(LLVMCSourcePointers, OmittedVoidCalleeKeepsItsAuthenticatedPointer) {
  // Only the caller is selected. Its machine call has an unused word result,
  // while the omitted definition takes a pointer and returns nothing.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i64 @advance(i64)
    define void @update(i64 %address) {
      call i64 @advance(i64 %address)
      ret void
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  constexpr va_t Entry = 0x2000;
  rewrite_source::setOriginalVA(*Module->getFunction("advance"), Entry);
  PointerContext Debug;
  auto &Signature = Debug.Functions[Entry];
  Signature.Addr = Entry;
  Signature.Name = "advance";
  Signature.Params = {{"cursor", NdType::makePtr(NdType::makeInt(8, false))}};
  Signature.ReturnType = NdType::makeVoid();
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  const auto Emit = [&] {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
    return Source;
  };
  const auto ExpectMachine = [&] {
    const auto Source = Emit();
    EXPECT_NE(Source.find("uint64_t advance(uint64_t);"), std::string::npos)
        << Source;
  };
  ExpectMachine();
  Debug.Returns[Entry] = {AuthenticatedReturnKind::Integer, 8};
  ExpectMachine();
  Debug.Returns[Entry] = {AuthenticatedReturnKind::NoValue, 0};
  Signature.Addr = Entry - 4;
  Signature.Size = 8;
  ExpectMachine();
  Signature.Addr = Entry;
  Signature.PlatformConvention = false;
  ExpectMachine();
  Signature.PlatformConvention = true;
  Options.PreserveLLVMFunctionTypes = true;
  ExpectMachine();
  Options.PreserveLLVMFunctionTypes = false;
  // An omitted definition cannot establish that it ignores the upper word.
  const auto Cursor = Signature.Params.front().second;
  Signature.Params.front().second = NdType::makeInt(4, false);
  ExpectMachine();
  Signature.Params.front().second = Cursor;
  const auto Source = Emit();
  ASSERT_NE(Source.find("void advance("), std::string::npos) << Source;
  const std::string Program = Source + R"c(
void advance(uint64_t *cursor) { ++*cursor; }
int main(void) {
  uint64_t value = UINT64_C(0x100000003);
  update((uintptr_t)&value);
  return value != UINT64_C(0x100000004);
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level});
}

TEST(LLVMCSourcePointers, OneLiveCallKeepsTheOmittedResultForAllCallers) {
  constexpr va_t Entry = 0x2000;
  PointerContext Debug;
  auto &Signature = Debug.Functions[Entry];
  Signature.Addr = Entry;
  Signature.Name = "consume";
  Signature.Params = {{"cursor", NdType::makePtr(NdType::makeInt(8, false))}};
  Signature.ReturnType = NdType::makeVoid();
  Debug.Returns[Entry] = {AuthenticatedReturnKind::NoValue, 0};
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  // With opaque pointers a second call to the same declaration may have
  // another function type. Its live result still rules out a void prototype.
  for (unsigned Bits : {64u, 32u}) {
    SCOPED_TRACE(Bits);
    llvm::LLVMContext Context;
    llvm::Module Module("calls", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> IR(Context);
    auto *Word = IR.getInt64Ty();
    auto *Type = llvm::FunctionType::get(Word, {Word}, false);
    auto *Consume = llvm::Function::Create(
        Type, llvm::GlobalValue::ExternalLinkage, "consume", Module);
    rewrite_source::setOriginalVA(*Consume, Entry);
    auto *Observe = llvm::Function::Create(
        Type, llvm::GlobalValue::ExternalLinkage, "observe", Module);
    IR.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Observe));
    auto *Live = llvm::FunctionType::get(IR.getIntNTy(Bits), {Word}, false);
    auto *Value = IR.CreateCall(Live, Consume, {Observe->getArg(0)});
    IR.CreateCall(Consume, {Observe->getArg(0)});
    IR.CreateRet(IR.CreateZExtOrTrunc(Value, Word));
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options, &Debug));
    EXPECT_NE(Source.find("uint64_t consume(uint64_t);"), std::string::npos)
        << Source;
  }
}

TEST(LLVMCSourcePointers, LiveMachineResultOutranksASyntheticVoidMember) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i64 @Parcel_dtor(ptr)
    define i64 @pick_word(ptr %storage, i32 %enabled) {
    entry:
      %test = icmp ne i32 %enabled, 0
      br i1 %test, label %read, label %done
    read:
      %word = call i64 @Parcel_dtor(ptr %storage)
      br label %done
    done:
      %chosen = phi i64 [ %word, %read ], [ 0, %entry ]
      %high = and i64 %chosen, -256
      %result = or i64 %high, 7
      ret i64 %result
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto *Drop = Module->getFunction("Parcel_dtor");
  rewrite_source::setOriginalVA(*Drop, 0x2000);
  PointerContext Debug;
  auto &Signature = Debug.Functions[0x2000];
  Signature.Addr = 0x2000;
  Signature.Name = "Parcel_dtor";
  Signature.Params = {{"this", NdType::makePtr()}};
  Signature.ReturnType = NdType::makeVoid();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  for (bool WithDebug : {false, true}) {
    SCOPED_TRACE(WithDebug);
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options,
                                    WithDebug ? &Debug : nullptr));
    EXPECT_NE(Source.find("uint64_t Parcel_dtor("), std::string::npos)
        << Source;
    const std::string Program = Source + R"c(
static int calls;
uint64_t Parcel_dtor(void *p) {
  ++calls;
  return *(uint64_t *)p;
}
int main(void) {
  uint64_t word = UINT64_C(0x1000000fe);
  if (pick_word(&word, 0) != 7 || calls != 0) return 1;
  return pick_word(&word, 1) != UINT64_C(0x100000007) || calls != 1;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Program, {Level});
  }
}

TEST(LLVMCSourcePointers, CallsTakeAnAddressInAQualifiedRecord) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
    target datalayout = "e-p:64:64"
    declare i64 @observe(ptr)
    define i64 @visit_direct(ptr %window) {
      %field = getelementptr i8, ptr %window, i64 8
      %shown = load ptr, ptr %field
      %address = getelementptr i8, ptr %shown, i64 8
      %result = call i64 @observe(ptr %address)
      ret i64 %result
    }
    define i64 @visit_item(ptr %window) {
      %field = getelementptr i8, ptr %window, i64 8
      %shown = load ptr, ptr %field
      %callback = load ptr, ptr %shown
      %address = getelementptr i8, ptr %shown, i64 8
      %result = call i64 %callback(ptr %address)
      ret i64 %result
    }
  )ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  rewrite_source::setOriginalVA(*Module->getFunction("visit_item"), 0x1000);
  rewrite_source::setOriginalVA(*Module->getFunction("visit_direct"), 0x2000);
  auto Word = NdType::makeInt(8, false);
  auto Pointer = NdType::makePtr(NdType::makeVoid());
  auto Item = NdType::makeNamedRecord("Item", 16);
  Item->FieldDisplayNames = {"callback", "payload"};
  Item->FieldDisplayOffsets = {0, 8};
  Item->FieldDisplayTypes = {Pointer, Pointer};
  auto View = NdType::makePtr(Item);
  auto Window = NdType::makeNamedRecord("Window", 16);
  Window->FieldDisplayNames = {"count", "shown"};
  Window->FieldDisplayOffsets = {0, 8};
  Window->FieldDisplayTypes = {Word, View};

  PointerContext Debug;
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "visit_item";
  Signature.Params = {{"window", NdType::makePtr(Window)}};
  Signature.ReturnType = Word;
  auto &Direct = Debug.Functions[0x2000];
  Direct = Signature;
  Direct.Addr = 0x2000;
  Direct.Name = "visit_direct";
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  for (const std::string Qualifiers :
       {"", "const ", "volatile ", "const volatile "}) {
    SCOPED_TRACE(Qualifiers);
    View->DisplayPointeeConst = Qualifiers.find("const") != std::string::npos;
    View->DisplayPointeeVolatile =
        Qualifiers.find("volatile") != std::string::npos;
    Options.RecordDefinitions = [&](const std::vector<TypeRef> &) {
      CRecordDefinitions Definitions;
      Definitions.Text = "struct Item { void *callback, *payload; };\n"
                         "struct Window { uint64_t count; " +
                         Qualifiers + "struct Item *shown; };\n";
      Definitions.Records =
          Definitions.Tags = {{"Item", false}, {"Window", false}};
      return Definitions;
    };
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
    EXPECT_NE(Source.find("->shown->payload"), std::string::npos) << Source;
    const auto Program = Source + R"c(
static const void *expected;
static unsigned visits;
uint64_t observe(void *p) {
  ++visits;
  return p == expected;
}
int main(void) {
  struct Item item = {(void *)observe, 0};
  struct Window window = {1, &item};
  expected = &item.payload;
  if (visit_item(&window) != 1 || visits != 1) return 1;
  return visit_direct(&window) != 1 || visits != 2;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program,
          {Level, "-Werror=incompatible-pointer-types-discards-qualifiers"});
  }
}

TEST(LLVMCSourcePointers, HighCOrdersPointerLocalsAndMembersAsAddresses) {
  // The record holds a pointer, but the comparison orders machine words.
  // The earlier value must survive a call which changes the member.
  const auto Word = NdType::makeInt(8, false);
  auto Record = NdType::makeNamedRecord("Reading", 16);
  Record->FieldDisplayNames = {"count", "current"};
  Record->FieldDisplayOffsets = {0, 8};
  const auto Pointer = NdType::makePtr(NdType::makeInt(4));
  Record->FieldDisplayTypes = {Word, Pointer};
  PointerContext Debug;
  auto &Advance = Debug.Functions[0x5000];
  Advance.Addr = 0x5000;
  Advance.Name = "advance_reading";
  Advance.Params = {{"reading", NdType::makePtr(Record)}};
  Advance.ReturnType = NdType::makeVoid();
  auto Compare = [&](const char *Name, va_t Entry, NdOp Op, bool Reverse,
                     bool Capture, bool Narrow = false) {
    auto &Signature = Debug.Functions[Entry];
    Signature.Addr = Entry;
    Signature.Name = Name;
    Signature.Params = Advance.Params;
    Signature.Params.push_back({"limit", Word});
    Signature.ReturnType = NdType::makeInt(4);
    HighFunc F;
    F.Name = Name;
    F.Entry = Entry;
    F.Params = {{"arg0", Word}, {"arg1", Word}};
    F.ReturnType = Signature.ReturnType;
    MedVar Arg;
    Arg.Kind = MedVar::Param;
    Arg.Id = 0;
    Arg.Size = 8;
    Arg.TheArch = Arch::X64;
    auto Owner = HighExpr::makeVar(Arg, Word);
    auto Field =
        HighExpr::makeBinop(NdOp::INT_ADD, Owner, HighExpr::makeConst(8, 8));
    auto Left = HighExpr::makeLoad(Field, Word);
    Arg.Id = 1;
    auto Right = HighExpr::makeVar(Arg, Word);
    HighStmt Step, Return;
    Step.Kind = StmtKind::Call;
    Step.CallExpr = HighExpr::makeCall(Advance.Name, Advance.Addr, {Owner});
    if (Capture) {
      MedVar Saved = Arg;
      Saved.Kind = MedVar::Temp;
      HighStmt Save;
      Save.Kind = StmtKind::Assign;
      Save.Dst = HighExpr::makeVar(Saved, Pointer);
      Save.Val = Left;
      F.Body.push_back(Save);
      Left = HighExpr::makeVar(Saved, Narrow ? NdType::makeInt(4) : Word);
    }
    if (Reverse)
      std::swap(Left, Right);
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeBinop(Op, Left, Right);
    F.Body.push_back(Step);
    F.Body.push_back(Return);
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text =
        "struct Reading { uint64_t count; int32_t *current; };\n";
    Definitions.Records = Definitions.Tags = {{"Reading", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit(
      {Compare("below", 0x1000, NdOp::INT_LESS, false, true),
       Compare("at_least", 0x2000, NdOp::INT_LESSEQUAL, true, false),
       Compare("above_signed", 0x3000, NdOp::INT_SLESS, true, true),
       Compare("at_most_signed", 0x4000, NdOp::INT_SLESSEQUAL, false, false),
       Compare("low_word", 0x6000, NdOp::INT_SLESS, false, true, true)},
      OS, Options, &Debug));
  ASSERT_NE(Source.find("reading->current"), std::string::npos) << Source;
  ASSERT_NE(Source.find("int32_t* t1"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
void advance_reading(struct Reading *r) {
  r->current = (int32_t *)~(uintptr_t)r->current;
  ++r->count;
}
int main(void) {
  const uint64_t words[] = {0, 1, UINT32_MAX, INT64_MAX, UINT64_C(1) << 63, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(words) / sizeof(*words); ++i) {
    uint64_t a = words[i];
    for (unsigned j = 0; j < sizeof(words) / sizeof(*words); ++j) {
      uint64_t b = words[j];
      struct Reading r = {0, (int32_t *)(uintptr_t)a};
      if (below(&r, b) != (a < b) || at_least(&r, b) != (b <= a) ||
          above_signed(&r, b) != ((int64_t)b < (int64_t)a) ||
          at_most_signed(&r, b) != ((int64_t)a <= (int64_t)b) ||
          low_word(&r, b) != ((uint32_t)a < (int64_t)b) || r.count != 5)
        return 1;
    }
  }
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level, "-Werror"});
}

TEST(LLVMCSourcePointers, HighCComparesCapturedPointerAddresses) {
  const auto Word = NdType::makeInt(8, false);
  const auto Number = NdType::makePtr(NdType::makeInt(4));
  auto Record = NdType::makeNamedRecord("Pair", 32);
  Record->FieldDisplayNames = {"left", "right", "next", "data"};
  Record->FieldDisplayOffsets = {0, 8, 16, 24};
  Record->FieldDisplayTypes = {Number, NdType::makePtr(Word),
                               NdType::makePtr(NdType::makeInt(4)),
                               NdType::makePtr(NdType::makeVoid())};
  PointerContext Debug;
  auto &Clear = Debug.Functions[0x5000];
  Clear.Addr = 0x5000;
  Clear.Name = "clear_pair";
  Clear.Params = {{"pair", NdType::makePtr(Record)}};
  Clear.ReturnType = NdType::makeVoid();
  auto Compare = [&](const char *Name, va_t Entry, NdOp Op, unsigned Index) {
    auto &Signature = Debug.Functions[Entry];
    Signature.Addr = Entry;
    Signature.Name = Name;
    Signature.Params = Clear.Params;
    Signature.ReturnType = NdType::makeInt(4);
    HighFunc F;
    F.Entry = Entry;
    F.Name = Name;
    F.Params = {{"arg0", Word}};
    F.ReturnType = Signature.ReturnType;
    MedVar Arg;
    Arg.Kind = MedVar::Param;
    Arg.Id = 0;
    Arg.Size = 8;
    Arg.TheArch = Arch::X64;
    auto Owner = HighExpr::makeVar(Arg, Word);
    auto Capture = [&](unsigned Field, int Id) {
      auto Address = HighExpr::makeBinop(
          NdOp::INT_ADD, Owner,
          HighExpr::makeConst(Record->FieldDisplayOffsets[Field], 8));
      MedVar Temp = Arg;
      Temp.Kind = MedVar::Temp;
      Temp.Id = Id;
      HighStmt Save;
      Save.Kind = StmtKind::Assign;
      Save.Dst = HighExpr::makeVar(Temp, Record->FieldDisplayTypes[Field]);
      Save.Val = HighExpr::makeLoad(Address, Word);
      F.Body.push_back(Save);
      return HighExpr::makeVar(Temp, Word);
    };
    auto Left = Capture(0, 1);
    auto Right = Capture(Index, 2);
    HighStmt Step, Return;
    Step.Kind = StmtKind::Call;
    Step.CallExpr = HighExpr::makeCall(Clear.Name, Clear.Addr, {Owner});
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeBinop(Op, Left, Right);
    F.Body.push_back(Step);
    F.Body.push_back(Return);
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "struct Pair { int32_t *left; uint64_t *right; int32_t "
                       "*next; void *data; };\n";
    Definitions.Records = Definitions.Tags = {{"Pair", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit(
      {Compare("equal_count", 0x1000, NdOp::INT_EQUAL, 1),
       Compare("different_count", 0x2000, NdOp::INT_NOTEQUAL, 1),
       Compare("equal_number", 0x3000, NdOp::INT_EQUAL, 2),
       Compare("different_object", 0x4000, NdOp::INT_NOTEQUAL, 3)},
      OS, Options, &Debug));
  EXPECT_NE(Source.find("t1 == t2"), std::string::npos) << Source;
  EXPECT_NE(Source.find("t1 != t2"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
void clear_pair(struct Pair *p) { *p = (struct Pair){0}; }
int main(void) {
  union { int32_t number; uint64_t count; } a, b;
  struct Pair both = {&a.number, &a.count, &a.number, &a};
  struct Pair apart = {&a.number, &b.count, &b.number, &b};
  struct Pair p = both, q = apart;
  if (!equal_count(&p) || equal_count(&q) || p.left || q.right)
    return 1;
  p = both; q = apart;
  if (different_count(&p) || !different_count(&q))
    return 2;
  p = both; q = apart;
  if (!equal_number(&p) || !different_object(&q))
    return 3;
  if (!equal_count(&p) || different_count(&q))
    return 4;
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level, "-Werror"});
}

TEST(LLVMCSourcePointers, HighCComparesPointerElementsOfRecordArrays) {
  const auto Word = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(NdType::makeInt(4));
  auto Table = NdType::makeNamedRecord("Table", 48);
  Table->FieldDisplayNames = {"limit", "items", "counts"};
  Table->FieldDisplayOffsets = {0, 8, 32};
  Table->FieldDisplayTypes = {Word, NdType::makeArray(Pointer, 3, 24),
                              NdType::makeArray(Word, 2, 16)};
  PointerContext Debug;
  auto Compare = [&](const char *Name, va_t Entry, NdOp Op, unsigned Offset,
                     bool Reverse = false) {
    auto &Signature = Debug.Functions[Entry];
    Signature.Addr = Entry;
    Signature.Name = Name;
    Signature.Params = {{"table", NdType::makePtr(Table)}};
    Signature.ReturnType = NdType::makeInt(4);
    HighFunc F;
    F.Entry = Entry;
    F.Name = Name;
    F.Params = {{"arg0", Word}};
    F.ReturnType = Signature.ReturnType;
    MedVar Arg;
    Arg.Kind = MedVar::Param;
    Arg.Id = 0;
    Arg.Size = 8;
    Arg.TheArch = Arch::X64;
    auto Owner = HighExpr::makeVar(Arg, Word);
    auto Load = [&](unsigned At) {
      auto Address =
          HighExpr::makeBinop(NdOp::INT_ADD, Owner, HighExpr::makeConst(At, 8));
      return HighExpr::makeLoad(Address, Word);
    };
    auto Left = Load(Offset);
    auto Right = Load(0);
    if (Reverse)
      std::swap(Left, Right);
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeBinop(Op, Left, Right);
    F.Body.push_back(Return);
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "struct Table { uint64_t limit; int32_t *items[3]; "
                       "uint64_t counts[2]; };\n";
    Definitions.Records = Definitions.Tags = {{"Table", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit(
      {Compare("equal_item", 0x1000, NdOp::INT_EQUAL, 8),
       Compare("different_item", 0x2000, NdOp::INT_NOTEQUAL, 16, true),
       Compare("earlier_item", 0x3000, NdOp::INT_LESS, 24),
       Compare("equal_count", 0x4000, NdOp::INT_EQUAL, 40)},
      OS, Options, &Debug));
  ASSERT_NE(Source.find("table->items[1]"), std::string::npos) << Source;
  ASSERT_NE(Source.find("table->counts[1]"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
int main(void) {
  int32_t a[2];
  struct Table t = {(uintptr_t)&a[1], {&a[1], &a[0], &a[0]}, {0, (uintptr_t)&a[1]}};
  if (!equal_item(&t) || !different_item(&t) || !earlier_item(&t) || !equal_count(&t))
    return 1;
  t.limit = (uintptr_t)&a[0];
  if (equal_item(&t) || different_item(&t) || earlier_item(&t) || equal_count(&t))
    return 2;
  t.limit = 0;
  t.items[0] = 0;
  return !equal_item(&t);
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level, "-Werror"});
}

TEST(LLVMCSourcePointers, HighCNarrowsMemberAddressesThroughAnInteger) {
  auto Word = NdType::makeInt(8, false);
  auto Record = NdType::makeNamedRecord("Row", 24);
  Record->FieldDisplayNames = {"key", "cursor", "value"};
  Record->FieldDisplayOffsets = {0, 8, 16};
  Record->FieldDisplayTypes = {Word, NdType::makePtr(NdType::makeInt(4)), Word};
  PointerContext Debug;
  auto Narrow = [&](const char *Name, va_t Entry, bool TakeAddress,
                    bool PointerLoad = false, bool Mask = false) {
    auto &Signature = Debug.Functions[Entry];
    Signature.Addr = Entry;
    Signature.Name = Name;
    Signature.Params = {{"row", NdType::makePtr(Record)}};
    Signature.ReturnType = NdType::makeInt(4, TakeAddress);
    HighFunc F;
    F.Entry = Entry;
    F.Name = Name;
    F.Params = {{"arg0", Word}};
    F.ReturnType = Signature.ReturnType;
    MedVar Arg;
    Arg.Kind = MedVar::Param;
    Arg.Id = 0;
    Arg.Size = 8;
    Arg.TheArch = Arch::X64;
    auto Address =
        HighExpr::makeBinop(NdOp::INT_ADD, HighExpr::makeVar(Arg, Word),
                            HighExpr::makeConst(TakeAddress ? 16 : 8, 8));
    Address->Type = Word;
    auto Cast = std::make_shared<HighExpr>();
    Cast->Kind = ExprKind::Cast;
    Cast->Type = Cast->CastTo = F.ReturnType;
    const auto Type = PointerLoad ? Record->FieldDisplayTypes[1] : Word;
    Cast->Operands.push_back(TakeAddress ? Address
                                         : HighExpr::makeLoad(Address, Type));
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = Cast;
    if (Mask) {
      Return.RetVal =
          HighExpr::makeBinop(NdOp::INT_XOR, Cast, HighExpr::makeConst(1, 4));
      Return.RetVal->Type = F.ReturnType;
    }
    F.Body.push_back(Return);
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text =
        "struct Row { uint64_t key; int32_t *cursor; uint64_t value; };\n";
    Definitions.Records = Definitions.Tags = {{"Row", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit(
      {Narrow("cursor_bits", 0x1000, false),
       Narrow("value_address", 0x2000, true),
       Narrow("typed_cursor_bits", 0x3000, false, true),
       Narrow("flipped_cursor_bits", 0x4000, false, false, true)},
      OS, Options, &Debug));
  EXPECT_NE(Source.find("row->cursor"), std::string::npos) << Source;
  EXPECT_NE(Source.find("&row->value"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
int main(void) {
  struct Row row = {0};
  const uint64_t words[] = {0, UINT32_MAX, UINT64_C(1) << 32, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(words) / sizeof(*words); ++i) {
    row.cursor = (int32_t *)(uintptr_t)words[i];
    if (cursor_bits(&row) != (uint32_t)words[i] ||
        typed_cursor_bits(&row) != (uint32_t)words[i] ||
        flipped_cursor_bits(&row) != ((uint32_t)words[i] ^ 1u) ||
        value_address(&row) != (int32_t)(uintptr_t)&row.value)
      return 1;
  }
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level, "-Werror"});
}

TEST(LLVMCSourcePointers, HighCCapturesAQualifiedMemberAcrossACall) {
  auto Word = NdType::makeInt(8, false);
  auto Slot = NdType::makeNamedRecord("Slot", 16);
  Slot->FieldDisplayNames = {"serial", "state"};
  Slot->FieldDisplayOffsets = {0, 8};
  Slot->FieldDisplayTypes = {Word, Word};
  auto View = NdType::makePtr(Slot);
  auto Window = NdType::makeNamedRecord("Window", 16);
  Window->FieldDisplayNames = {"count", "shown"};
  Window->FieldDisplayOffsets = {0, 8};
  Window->FieldDisplayTypes = {Word, View};

  PointerContext Debug;
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "compare_slots";
  Signature.Params = {{"window", NdType::makePtr(Window)}};
  Signature.ReturnType = Word;
  auto &Advance = Debug.Functions[0x2000];
  Advance.Addr = 0x2000;
  Advance.Name = "next_slot";
  Advance.Params = Signature.Params;
  Advance.ReturnType = NdType::makeVoid();
  auto &Compare = Debug.Functions[0x3000];
  Compare.Addr = 0x3000;
  Compare.Name = "check_slots";
  Compare.Params = {{"before", NdType::makePtr(Slot)},
                    {"after", NdType::makePtr(Slot)},
                    {"state", NdType::makePtr(Word)},
                    {"opaque", NdType::makePtr()}};
  Compare.ReturnType = Word;

  HighFunc Function;
  Function.Name = Signature.Name;
  Function.Entry = Signature.Addr;
  Function.Params = {{"arg0", Word}};
  Function.ReturnType = Word;
  MedVar Arg;
  Arg.Kind = MedVar::Param;
  Arg.Id = 0;
  Arg.Size = 8;
  Arg.TheArch = Arch::X64;
  auto Owner = HighExpr::makeVar(Arg, Word);
  auto Field =
      HighExpr::makeBinop(NdOp::INT_ADD, Owner, HighExpr::makeConst(8, 8));
  MedVar Cursor = Arg;
  Cursor.Kind = MedVar::Temp;
  Cursor.Id = 1;
  HighStmt Save, Step, Return;
  Save.Kind = StmtKind::Assign;
  Save.Dst = HighExpr::makeVar(Cursor, Word);
  Save.Val = HighExpr::makeLoad(Field, Word);
  Step.Kind = StmtKind::Call;
  Step.CallExpr = HighExpr::makeCall(Advance.Name, Advance.Addr, {Owner});
  auto After = HighExpr::makeLoad(Field, Word);
  auto State =
      HighExpr::makeBinop(NdOp::INT_ADD, After, HighExpr::makeConst(8, 8));
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeCall(Compare.Name, Compare.Addr,
                                     {Save.Dst, After, State, State});
  Return.RetVal->Type = Word;
  Function.Body = {Save, Step, Return};

  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  for (const std::string Qualifiers :
       {"", "const ", "volatile ", "const volatile "}) {
    SCOPED_TRACE(Qualifiers);
    View->DisplayPointeeConst = Qualifiers.find("const") != std::string::npos;
    View->DisplayPointeeVolatile =
        Qualifiers.find("volatile") != std::string::npos;
    Options.RecordDefinitions = [&](const std::vector<TypeRef> &) {
      CRecordDefinitions Definitions;
      Definitions.Text = "struct Slot { uint64_t serial, state; };\n"
                         "struct Window { uint64_t count; " +
                         Qualifiers + "struct Slot *shown; };\n";
      Definitions.Records =
          Definitions.Tags = {{"Slot", false}, {"Window", false}};
      return Definitions;
    };
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({Function}, OS, Options, &Debug));
    EXPECT_NE(Source.find(Qualifiers + "struct Slot *shown;"),
              std::string::npos)
        << Source;
    EXPECT_NE(Source.find("&window->shown->state"), std::string::npos)
        << Source;
    // The captured pointer already has the parameter's type.
    EXPECT_EQ(Source.find("check_slots(("), std::string::npos) << Source;
    if (Qualifiers.empty())
      EXPECT_NE(
          Source.find(
              ", window->shown, &window->shown->state, &window->shown->state)"),
          std::string::npos)
          << Source;
    const std::string Program = Source + R"c(
static struct Slot left = {5, 12}, right = {17, 24};
void next_slot(struct Window *w) { w->shown = &right; ++w->count; }
uint64_t check_slots(struct Slot *old, struct Slot *now, uint64_t *state, void *opaque) {
  return old == &left && now == &right && state == &right.state && opaque == state;
}
int main(void) {
  struct Window w = {0, &left};
  return compare_slots(&w) != 1 || w.count != 1;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program,
          {Level, "-Werror=incompatible-pointer-types-discards-qualifiers"});
  }
}

TEST(LLVMCSourcePointers, AStoreThroughAConstRecordViewKeepsTheReadType) {
  // The object is writable, but its owner exposes only a read-only view.
  // Only the machine store needs a writable address. The other member
  // remains readable through the original pointer.
  auto Word = NdType::makeInt(8, false);
  auto Slot = NdType::makeNamedRecord("Slot", 16);
  Slot->FieldDisplayNames = {"serial", "state"};
  Slot->FieldDisplayOffsets = {0, 8};
  Slot->FieldDisplayTypes = {Word, Word};
  auto Window = NdType::makeNamedRecord("Window", 16);
  auto View = NdType::makePtr(Slot);
  Window->FieldDisplayNames = {"count", "shown"};
  Window->FieldDisplayOffsets = {0, 8};
  Window->FieldDisplayTypes = {Word, View};

  PointerContext Debug;
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "update_slot";
  Signature.Params = {{"window", NdType::makePtr(Window)}};
  Signature.ReturnType = Word;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  for (const std::string Qualifiers :
       {"", "const ", "volatile ", "const volatile "}) {
    SCOPED_TRACE(Qualifiers);
    View->DisplayPointeeConst = Qualifiers.find("const") != std::string::npos;
    View->DisplayPointeeVolatile =
        Qualifiers.find("volatile") != std::string::npos;
    Options.RecordDefinitions = [&](const std::vector<TypeRef> &) {
      CRecordDefinitions Definitions;
      Definitions.Text = "struct Slot { uint64_t serial, state; };\n"
                         "struct Window { uint64_t count; " +
                         Qualifiers + "struct Slot *shown; };\n";
      Definitions.Records =
          Definitions.Tags = {{"Slot", false}, {"Window", false}};
      return Definitions;
    };
    enum class Access { Direct, Forwarded, Increment, LLVM };
    for (Access Mode :
         {Access::Direct, Access::Forwarded, Access::Increment, Access::LLVM}) {
      SCOPED_TRACE(static_cast<int>(Mode));
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      if (Mode == Access::LLVM) {
        llvm::LLVMContext Context;
        llvm::SMDiagnostic Error;
        auto Module = llvm::parseAssemblyString(R"(
        target datalayout = "e-p:64:64"
        define i64 @update_slot(ptr %window) {
          %field = getelementptr i8, ptr %window, i64 8
          %shown = load ptr, ptr %field
          %state = getelementptr i8, ptr %shown, i64 8
          store i64 29, ptr %state
          %again = load ptr, ptr %field
          %serial = load i64, ptr %again
          ret i64 %serial
        }
      )",
                                                Error, Context);
        ASSERT_TRUE(Module) << Error.getMessage().str();
        rewrite_source::setOriginalVA(*Module->getFunction("update_slot"),
                                      0x1000);
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
      } else {
        HighFunc Function;
        Function.Name = Signature.Name;
        Function.Entry = Signature.Addr;
        Function.Params = {{"arg0", Word}};
        Function.ReturnType = Word;
        MedVar Arg;
        Arg.Kind = MedVar::Param;
        Arg.Id = 0;
        Arg.Size = 8;
        Arg.TheArch = Arch::X64;
        auto Field =
            HighExpr::makeBinop(NdOp::INT_ADD, HighExpr::makeVar(Arg, Word),
                                HighExpr::makeConst(8, 8));
        auto Shown = HighExpr::makeLoad(Field, Word);
        auto Base = Shown;
        if (Mode == Access::Forwarded) {
          MedVar Cursor;
          Cursor.Kind = MedVar::Temp;
          Cursor.Id = 1;
          Cursor.Size = 8;
          Cursor.TheArch = Arch::X64;
          Base = HighExpr::makeVar(Cursor, Word);
          HighStmt Read;
          Read.Kind = StmtKind::Assign;
          Read.Dst = Base;
          Read.Val = Shown;
          Function.Body.push_back(std::move(Read));
        }
        HighStmt Store;
        Store.Kind = StmtKind::Store;
        Store.StoreAddr =
            HighExpr::makeBinop(NdOp::INT_ADD, Base, HighExpr::makeConst(8, 8));
        if (Mode == Access::Increment)
          Store.StoreVal = HighExpr::makeBinop(
              NdOp::INT_ADD, HighExpr::makeLoad(Store.StoreAddr, Word),
              HighExpr::makeConst(21, 8));
        else
          Store.StoreVal = HighExpr::makeConst(29, 8);
        Function.Body.push_back(std::move(Store));
        HighStmt Return;
        Return.Kind = StmtKind::Return;
        Return.RetVal = HighExpr::makeLoad(Shown, Word);
        Function.Body.push_back(std::move(Return));
        ASSERT_TRUE(HighCEmitter().emit({Function}, OS, Options, &Debug));
      }
      EXPECT_NE(Source.find(Qualifiers + "struct Slot *shown;"),
                std::string::npos)
          << Source;
      if (View->DisplayPointeeConst)
        EXPECT_EQ(Source.find("->shown->state"), std::string::npos) << Source;
      else
        EXPECT_NE(Source.find("->shown->state"), std::string::npos) << Source;
      if (View->DisplayPointeeConst && View->DisplayPointeeVolatile)
        EXPECT_NE(Source.find("volatile Slot*"), std::string::npos) << Source;
      EXPECT_NE(Source.find("->shown->serial"), std::string::npos) << Source;
      const std::string Program = Source + R"c(
int main(void) {
  struct Slot slot = {13, 8};
  struct Window window = {1, &slot};
  uint64_t result = update_slot(&window);
  return result != 13 || slot.state != 29 || slot.serial != 13 ||
         window.shown != &slot || window.count != 1;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Program, {Level});
    }
  }
}

TEST(LLVMCSourcePointers, AtomicWordsInsideARecordKeepTheirIntegerWidth) {
  // One word is a complete wrapper record, the other an array of bytes.
  // Neither enclosing type is an operand type for an integer atomic builtin.
  auto Word = NdType::makeInt(4, false);
  auto Counter = NdType::makeNamedRecord("Counter", 4);
  Counter->FieldDisplayNames = {"value"};
  Counter->FieldDisplayOffsets = {0};
  Counter->FieldDisplayTypes = {Word};
  auto Slot = NdType::makeNamedRecord("Slot", 12);
  Slot->FieldDisplayNames = {"refs", "bytes", "guard"};
  Slot->FieldDisplayOffsets = {0, 4, 8};
  Slot->FieldDisplayTypes = {
      Counter, NdType::makeArray(NdType::makeInt(1, false), 4, 4), Word};

  PointerContext Debug;
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "update_words";
  Signature.Params = {{"slot", NdType::makePtr(Slot)}, {"delta", Word}};
  Signature.ReturnType = Word;
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "struct Counter { uint32_t value; };\n"
                       "struct Slot { struct Counter refs; "
                       "uint8_t bytes[4]; uint32_t guard; };\n";
    Definitions.Records =
        Definitions.Tags = {{"Counter", false}, {"Slot", false}};
    return Definitions;
  };
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    define i32 @update_words(ptr %slot, i32 %delta) {
      %old = atomicrmw add ptr %slot, i32 %delta monotonic, align 4
      %next = getelementptr i8, ptr %slot, i64 4
      %prior = atomicrmw xchg ptr %next, i32 %old acq_rel, align 4
      ret i32 %prior
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  rewrite_source::setOriginalVA(*Module->getFunction("update_words"), 0x1000);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
  EXPECT_NE(Source.find("->refs.value"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__ATOMIC_RELAXED"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__ATOMIC_ACQ_REL"), std::string::npos) << Source;
  const std::string Program = Source + R"c(
int main(void) {
  struct Slot slot = {{0xfffffffeu}, {0}, 0x11223344};
  uint32_t before = 0x72836415, after;
  __builtin_memcpy(slot.bytes, &before, sizeof(before));
  uint32_t result = update_words(&slot, 7);
  __builtin_memcpy(&after, slot.bytes, sizeof(after));
  return result != before || slot.refs.value != 5 ||
         after != 0xfffffffeu || slot.guard != 0x11223344;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level});
}

TEST(LLVMCSourcePointers, APrototypeParameterCannotHideALaterTypeName) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PointerContext Debug;
    auto &Signature = Debug.Functions[0x2000];
    auto Pointer = NdType::makePtr(NdType::makeNamedRecord("Tile", 8));
    auto Word = NdType::makeInt(8, false);
    Signature.Name = "join_tiles";
    Signature.Params = {{"Tile", Pointer}, {"Tile_2", Pointer}};
    Signature.ReturnType = Word;
    Signature.PrototypeLibrary = "fixture-api";
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    if (LLVM) {
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Error;
      auto Module = llvm::parseAssemblyString(R"(
        target datalayout = "e-p:64:64"
        declare i64 @join_tiles(i64, i64)
        define i64 @try_tiles() {
          %r = call i64 @join_tiles(i64 0, i64 0)
          ret i64 %r
        }
      )",
                                              Error, Context);
      ASSERT_TRUE(Module) << Error.getMessage().str();
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
    } else {
      Signature.Addr = 0x2000;
      HighFunc Function;
      Function.Name = "try_tiles";
      Function.Entry = 0x1000;
      Function.ReturnType = Word;
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeCall(
          Signature.Name, Signature.Addr,
          {HighExpr::makeConst(0, 8), HighExpr::makeConst(0, 8)});
      Return.RetVal->Type = Word;
      Function.Body.push_back(std::move(Return));
      ASSERT_TRUE(HighCEmitter().emit({Function}, OS, Options, &Debug));
    }
    EXPECT_NE(Source.find("join_tiles(Tile*"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("Tile* Tile,"), std::string::npos) << Source;
    const std::string Program = Source + R"c(
uint64_t join_tiles(Tile *left, Tile *right) {
  return left == 0 && right == 0 ? UINT64_C(0x100000005) : 0;
}
int main(void) { return try_tiles() != UINT64_C(0x100000005); }
)c";
    source_call_execution_test::compileAndRun(Program, {"-O2"});
  }
}

TEST(LLVMCSourcePointers, ParameterCannotHideARecordTypeUsedOnlyInTheBody) {
  for (bool Imported : {false, true})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Imported);
      SCOPED_TRACE(LLVM);
      PointerContext Debug;
      auto Word = NdType::makeInt(8, false);
      auto Pointer = NdType::makePtr(NdType::makeNamedRecord("Tile", 8));
      auto &Read = Debug.Functions[0x2000];
      Read.Addr = 0x2000;
      Read.Name = "read_tile";
      Read.Params = {{"item", Pointer}};
      Read.ReturnType = Word;
      Read.PrototypeLibrary = "fixture-api";
      auto *Info = Imported ? &Debug : nullptr;
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.Format = BinaryFormat::COFF;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      if (LLVM) {
        llvm::LLVMContext Context;
        llvm::SMDiagnostic Error;
        auto Module = llvm::parseAssemblyString(R"(
        target datalayout = "e-p:64:64"
        declare i64 @read_tile(ptr)
        define i64 @load_tile(i64 %Tile, i64 %Tile_2) {
          %item = inttoptr i64 %Tile to ptr
          %read = call i64 @read_tile(ptr %item)
          %sum = add i64 %read, %Tile_2
          ret i64 %sum
        }
      )",
                                                Error, Context);
        ASSERT_TRUE(Module) << Error.getMessage().str();
        if (!Imported)
          writeLLVMSourcePointerParameter(
              *Module->getFunction("read_tile")->getArg(0), Pointer);
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, Info));
      } else {
        HighFunc Fn;
        Fn.Name = "load_tile";
        Fn.Entry = 0x1000;
        Fn.ReturnType = Word;
        Fn.Params = {{"Tile", Word}, {"Tile_2", Word}};
        if (Imported) {
          auto &Caller = Debug.Functions[Fn.Entry];
          Caller.Addr = Fn.Entry;
          Caller.Name = Fn.Name;
          Caller.Params = {{"Tile", Word}, {"Tile_2", Word}};
          Caller.ReturnType = Word;
        } else {
          SourceFunctionTypeHint Hint;
          Hint.ReturnType = Word;
          Hint.Parameters = {{"Tile", Word}, {"Tile_2", Word}};
          Fn.SourceTypeHint = Hint;
        }
        auto Arg = [](int Index, TypeRef Type) {
          MedVar V;
          V.Kind = MedVar::Param;
          V.Id = Index;
          V.Size = 8;
          V.TheArch = Arch::X64;
          return HighExpr::makeVar(V, Type);
        };
        auto Call = HighExpr::makeCall(Read.Name, Read.Addr, {Arg(0, Word)});
        Call->Type = Word;
        if (!Imported)
          Call->SourceCalleeType = NdType::makeFunc(Word, {Pointer});
        HighStmt Ret;
        Ret.Kind = StmtKind::Return;
        Ret.RetVal = HighExpr::makeBinop(NdOp::INT_ADD, Call, Arg(1, Word));
        Ret.RetVal->Type = Word;
        Fn.Body.push_back(std::move(Ret));
        ASSERT_TRUE(HighCEmitter().emit({Fn}, OS, Options, Info));
      }
      EXPECT_NE(Source.find("read_tile(Tile*"), std::string::npos) << Source;
      const std::string Program = Source + R"c(
struct Tile { uint64_t value; };
uint64_t read_tile(Tile *slot) { return slot->value; }
int main(void) {
  Tile slot = { UINT64_C(0x100000005) };
  return load_tile((uintptr_t)&slot, 2) != UINT64_C(0x100000007);
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Program, {Level, "-Werror=int-conversion"});
    }
}

TEST(LLVMCSourcePointers, SyntheticMemberPointersReturnThroughTheMachineWord) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i64 @Crate_ctor(ptr)
    declare i64 @Crate_assign(ptr, ptr)
    define i64 @select_crate(ptr %slot, ptr %other, i32 %action) {
    entry:
      %test = icmp eq i32 %action, 0
      br i1 %test, label %create, label %copy
    create:
      %created = call i64 @Crate_ctor(ptr %slot)
      br label %done
    copy:
      %assigned = call i64 @Crate_assign(ptr %slot, ptr %other)
      br label %done
    done:
      %chosen = phi i64 [ %created, %create ], [ %assigned, %copy ]
      ret i64 %chosen
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("void* Crate_ctor("), std::string::npos) << Source;
  EXPECT_NE(Source.find("void* Crate_assign("), std::string::npos) << Source;
  const std::string Program = Source + R"c(
struct Crate { uint64_t item; };
static int calls;
void *Crate_ctor(Crate *p, ...) {
  ++calls; p->item = 5; return p;
}
void *Crate_assign(Crate *p, Crate *other) {
  ++calls; p->item = other->item; return p;
}
int main(void) {
  Crate first = {0}, second = {42};
  if (select_crate(&first, &second, 0) != (uintptr_t)&first ||
      first.item != 5 || calls != 1) return 1;
  return select_crate(&first, &second, 1) != (uintptr_t)&first ||
         first.item != 42 || second.item != 42 || calls != 2;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program, {Level, "-Werror=int-conversion"});
}

TEST(LLVMCSourcePointers, AFieldAddressPassedToASyntheticConstructor) {
  auto Word = NdType::makeInt(8, false);
  auto Crate = NdType::makeNamedRecord("Crate", 16);
  Crate->FieldDisplayNames = {"serial", "stock"};
  Crate->FieldDisplayOffsets = {0, 8};
  Crate->FieldDisplayTypes = {Word, Word};
  PointerContext Debug;
  auto &Signature = Debug.Functions[0x1000];
  Signature.Name = "fill_crate";
  Signature.Addr = 0x1000;
  Signature.Params = {{"crate", NdType::makePtr(Crate)}};
  Signature.ReturnType = Word;

  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i64 @Crate_ctor(ptr)
    define i64 @fill_crate(ptr %crate) {
      %first = getelementptr i8, ptr %crate, i64 0
      %object = call i64 @Crate_ctor(ptr %first)
      %serial = load i64, ptr %crate
      ret i64 %serial
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  rewrite_source::setOriginalVA(*Module->getFunction("fill_crate"), 0x1000);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Definitions;
    Definitions.Text = "struct Crate { uint64_t serial, stock; };\n";
    Definitions.Records = Definitions.Tags = {{"Crate", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
  EXPECT_NE(Source.find("void* Crate_ctor("), std::string::npos) << Source;
  const std::string Program = Source + R"c(
void *Crate_ctor(struct Crate *p, ...) {
  p->serial = 42;
  return p;
}
int main(void) {
  struct Crate crate = {7, 9};
  return fill_crate(&crate) != 42 || crate.stock != 9;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program, {Level, "-Werror=incompatible-pointer-types"});
}

TEST(LLVMCSourcePointers, ASelectedMemberBodyOwnsItsDeclaration) {
  for (bool Selected : {true, false}) {
    SCOPED_TRACE(Selected);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"(
      target datalayout = "e-p:64:64"
      define void @Crate_dtor(ptr %item) {
        store i64 29, ptr %item
        ret void
      }
      define i64 @close_crate(ptr %item) {
        call void @Crate_dtor(ptr %item)
        %after = load i64, ptr %item
        ret i64 %after
      }
    )",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->getFunction("Crate_dtor")->addFnAttr(LLVMSourceBody);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    auto *Only = Selected ? Module->getFunction("close_crate") : nullptr;
    ASSERT_TRUE(
        LLVMCEmitter().emit(*Module, OS, Options, nullptr, nullptr, Only));
    EXPECT_EQ(llvm::StringRef(Source).count("static void Crate_dtor("), 2u)
        << Source;
    const std::string Program = Source + R"(
      int main(void) {
        uint64_t item = 7;
        return close_crate(&item) != 29 || item != 29;
      }
    )";
    for (const char *Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program, {Level, "-Werror=incompatible-pointer-types"});
  }
}

TEST(LLVMCSourcePointers, TestTheRecordPointerBeforeReadingItsFirstMember) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    define i64 @score(ptr %candidate) {
      %absent = icmp eq ptr %candidate, null
      br i1 %absent, label %skip, label %read
    skip:
      ret i64 17
    read:
      %value = load i64, ptr %candidate
      ret i64 %value
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto *Read = Module->getFunction("score");
  rewrite_source::setOriginalVA(*Read, 0x1000);
  PointerContext Debug;
  const auto Word = NdType::makeInt(8, false);
  auto Record = NdType::makeNamedRecord("Result", 16);
  Record->FieldDisplayNames = {"points", "round"};
  Record->FieldDisplayOffsets = {0, 8};
  Record->FieldDisplayTypes = {Word, Word};
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "score";
  Signature.Params = {{"candidate", NdType::makePtr(Record)}};
  Signature.ReturnType = Word;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Types;
    Types.Tags["Result"] = Types.Records["Result"] = false;
    Types.Text = "struct Result { uint64_t points, round; };\n";
    return Types;
  };
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug, nullptr, Read));
  EXPECT_NE(Text.find("candidate->points"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("&candidate->points"), std::string::npos) << Text;
  source_call_execution_test::compileAndRun(
      Text + R"(
    int main(void) {
      Result present = {51, 6};
      return score(0) != 17 || score(&present) != 51;
    }
  )",
      {"-O2", "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCSourcePointers, RecordMemberViewsRequireACompleteDefinition) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    define i64 @read_word(ptr %base) {
      %address = getelementptr i8, ptr %base, i64 8
      %value = load i64, ptr %address
      ret i64 %value
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto *Read = Module->getFunction("read_word");
  rewrite_source::setOriginalVA(*Read, 0x1000);
  PointerContext Debug;
  auto Record = NdType::makeNamedRecord("fixture::Box<Payload>", 16);
  const auto Word = NdType::makeInt(8, false);
  Record->FieldDisplayNames = {"pointer", "vtable"};
  Record->FieldDisplayOffsets = {0, 8};
  Record->FieldDisplayTypes = {Word, Word};
  auto &Signature = Debug.Functions[0x1000];
  Signature.Addr = 0x1000;
  Signature.Name = "read_word";
  Signature.Params = {{"self", NdType::makePtr(Record)}};
  Signature.ReturnType = Word;
  enum Layout { Incomplete, Matching, OtherSpecialization };
  for (Layout Which : {Incomplete, Matching, OtherSpecialization}) {
    SCOPED_TRACE(Which);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.RecordSourceName = [&](llvm::StringRef Tag) -> std::string {
      // Only the containing record needs a type lookup for self->vtable.
      EXPECT_NE(Tag, "vtable");
      if (Tag != "Box")
        return {};
      return Which == OtherSpecialization ? "fixture::Box<Other>"
                                          : Record->SourceName;
    };
    Options.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
      CRecordDefinitions Definitions;
      Definitions.Tags["Box"] = false;
      if (Which == OtherSpecialization) {
        Definitions.Records["Box"] = false;
        Definitions.Text = "struct Box { uint64_t other; };\n";
      } else if (Which == Matching &&
                 llvm::any_of(Records, [&](const TypeRef &Type) {
                   return Type->Kind == NdTypeKind::Struct &&
                          Type->SourceName == Record->SourceName;
                 })) {
        Definitions.Records["Box"] = false;
        Definitions.Text = "struct Box { uint64_t pointer, vtable; };\n";
      }
      return Definitions;
    };
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(
        LLVMCEmitter().emit(*Module, OS, Options, &Debug, nullptr, Read));
    EXPECT_EQ(Text.find("self->vtable") != std::string::npos, Which == Matching)
        << Text;
    EXPECT_NE(Text.find("Box* self"), std::string::npos) << Text;
    CSourceMap Map;
    Options.SourceMap = &Map;
    std::string Mapped;
    llvm::raw_string_ostream MappedOS(Mapped);
    ASSERT_TRUE(
        LLVMCEmitter().emit(*Module, MappedOS, Options, &Debug, nullptr, Read));
    EXPECT_EQ(Mapped, Text);
    source_call_execution_test::compileAndRun(Text + R"(
      int main(void) {
        uint64_t words[2] = {73, UINT64_C(0xfedcba9876543210)};
        return read_word((Box *)words) != words[1];
      }
    )",
                                              {"-O2", "-fno-strict-aliasing"});
  }
}

// A program of list nodes that prints as C with its records defined.
struct NodeProgram {
  llvm::LLVMContext Context;
  std::unique_ptr<llvm::Module> Module;
  PointerContext Debug;
  TypeRef Word = NdType::makeInt(8, true);
  TypeRef Node = NdType::makeNamedRecord("Node", 16);
  TypeRef State = NdType::makeNamedRecord("State", 16);
  static constexpr const char *Definitions =
      "struct Node { struct Node *next; int64_t value; };\n"
      "struct State { struct State *global; struct Node *open; };\n";

  explicit NodeProgram(const char *Assembly) {
    llvm::SMDiagnostic Error;
    Module = llvm::parseAssemblyString(Assembly, Error, Context);
    EXPECT_TRUE(Module) << Error.getMessage().str();
    Node->FieldDisplayNames = {"next", "value"};
    Node->FieldDisplayOffsets = {0, 8};
    Node->FieldDisplayTypes = {NdType::makePtr(Node), Word};
    State->FieldDisplayNames = {"global", "open"};
    State->FieldDisplayOffsets = {0, 8};
    State->FieldDisplayTypes = {NdType::makePtr(State), NdType::makePtr(Node)};
  }
  ~NodeProgram() {
    // The records name themselves.
    Node->FieldDisplayTypes.clear();
    State->FieldDisplayTypes.clear();
  }

  // The C of the function, declared to take one pointer and return a word.
  std::string print(const char *Name, const char *Parameter, TypeRef Pointer) {
    llvm::Function *Function = Module->getFunction(Name);
    rewrite_source::setOriginalVA(*Function, 0x1000);
    FunctionSym &Signature = Debug.Functions[0x1000];
    Signature.Addr = 0x1000;
    Signature.Name = Name;
    Signature.Params = {{Parameter, std::move(Pointer)}};
    Signature.ReturnType = Word;
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
      CRecordDefinitions Written;
      Written.Text = Definitions;
      Written.Records = {{"Node", false}, {"State", false}};
      Written.Tags = {{"Node", false}, {"State", false}};
      return Written;
    };
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug, nullptr));
    return Text;
  }

  static void run(const std::string &Program) {
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program, {Level, "-fno-strict-aliasing", "-Werror=int-conversion",
                    "-Werror=incompatible-pointer-types"});
  }
};

TEST(LLVMCSourcePointers, AddressArithmeticCanWrapBeforeTheNullTest) {
  NodeProgram Program(R"(
    target datalayout = "e-p:64:64"
    define i64 @next_address(ptr %node) {
      %bits = ptrtoint ptr %node to i64
      %next = add i64 %bits, 8
      %wrapped = icmp eq i64 %next, 0
      br i1 %wrapped, label %end, label %more
    end:
      ret i64 91
    more:
      ret i64 %next
    }
  )");
  const std::string Text =
      Program.print("next_address", "node", NdType::makePtr(Program.Node));
  // Neither the addition nor the comparison reads a node.
  EXPECT_EQ(Text.find("node->"), std::string::npos) << Text;
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Text + R"(
      int main(void) {
        Node item = {0, 43};
        return next_address(0) != 8 ||
               next_address(&item) != (uintptr_t)&item.value ||
               (sizeof(uintptr_t) == 8 &&
                next_address((Node *)(UINTPTR_MAX - 7)) != 91);
      }
    )",
        {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCSourcePointers, TestTheComputedAddressBeforeReadingTheField) {
  for (const char *Offset : {
           "%address = getelementptr i8, ptr %node, i64 8",
           "%bits = ptrtoint ptr %node to i64\n"
           "      %sum = add i64 %bits, 8\n"
           "      %address = inttoptr i64 %sum to ptr",
       }) {
    const std::string IR = std::string(R"(
      target datalayout = "e-p:64:64"
      define i64 @read_if_present(ptr %node) {
        )") + Offset + R"(
        %end = icmp eq ptr %address, null
        br i1 %end, label %wrapped, label %check
      wrapped:
        ret i64 91
      check:
        %missing = icmp eq ptr %node, null
        br i1 %missing, label %empty, label %read
      empty:
        ret i64 39
      read:
        %value = load i64, ptr %address
        ret i64 %value
      }
    )";
    NodeProgram Program(IR.c_str());
    const std::string Text =
        Program.print("read_if_present", "node", NdType::makePtr(Program.Node));
    // Only the read needs a live object. The comparison can see a wrapped sum.
    EXPECT_EQ(Text.find("&node->"), std::string::npos) << Text;
    EXPECT_NE(Text.find("node->value"), std::string::npos) << Text;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Text + R"(
        int main(void) {
          Node item = {0, 17};
          return read_if_present(0) != 39 || read_if_present(&item) != 17 ||
                 (sizeof(uintptr_t) == 8 &&
                  read_if_present((Node *)(UINTPTR_MAX - 7)) != 91);
        }
      )",
          {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

// Behind a pointer to a record's pointer lies that pointer. It is no member
// of the record, which would be read one pointer too early.
TEST(LLVMCSourcePointers, ARecordsPointerIsReachedThroughItsOwn) {
  NodeProgram Program(R"(
    target datalayout = "e-p:64:64"
    define i64 @first_value(ptr %link) {
      %node = load ptr, ptr %link
      %address = getelementptr i8, ptr %node, i64 8
      %value = load i64, ptr %address
      store ptr null, ptr %link
      ret i64 %value
    }
  )");
  const std::string Text = Program.print(
      "first_value", "link", NdType::makePtr(NdType::makePtr(Program.Node)));
  EXPECT_EQ(Text.find("link->"), std::string::npos) << Text;
  NodeProgram::run(Text + R"(
    int main(void) {
      Node only = {0, 73}, *list = &only;
      return first_value(&list) != 73 || list;
    }
  )");
}

// A value that every way before it reads from one member prints as that read.
// The member is a pointer, the value the integer the loads gave.
TEST(LLVMCSourcePointers, AMemberReadOnEveryWayKeepsItsLoadsType) {
  NodeProgram Program(R"(
    target datalayout = "e-p:64:64"
    declare void @note(i64)
    define i64 @last_value(ptr %state) {
    entry:
      %global = load i64, ptr %state
      %base = inttoptr i64 %global to ptr
      %place = getelementptr i8, ptr %base, i64 8
      %same = icmp eq ptr %base, %state
      store ptr null, ptr %state
      br i1 %same, label %own, label %other
    own:
      call void @note(i64 1)
      %first = load i64, ptr %place
      br label %join
    other:
      call void @note(i64 2)
      %second = load i64, ptr %place
      br label %join
    join:
      %open = phi i64 [ %first, %own ], [ %second, %other ]
      br label %walk
    walk:
      %node = phi i64 [ %open, %join ], [ %next, %walk ]
      %pointer = inttoptr i64 %node to ptr
      %next = load i64, ptr %pointer
      %end = icmp eq i64 %next, 0
      br i1 %end, label %done, label %walk
    done:
      %address = add i64 %node, 8
      %field = inttoptr i64 %address to ptr
      %value = load i64, ptr %field
      ret i64 %value
    }
  )");
  const std::string Text =
      Program.print("last_value", "state", NdType::makePtr(Program.State));
  EXPECT_NE(Text.find("->open"), std::string::npos) << Text;
  NodeProgram::run(Text + R"(
    static int64_t noted;
    void note(uint64_t which) { noted = noted * 10 + which; }
    int main(void) {
      struct Node last = {0, 73}, first = {&last, 5};
      State own = {&own, &first}, other = {&own, 0};
      if (last_value(&other) != 73 || noted != 2)
        return 1;
      return last_value(&own) != 73 || noted != 21;
    }
  )");
}

// The bytes of a frame print as an array, whose address C converts to void *
// alone. A header's parameter may point to anything.
TEST(LLVMCSourcePointers, AHeadersPointerTakesTheBytesOfAFrame) {
  NodeProgram Program(R"(
    target datalayout = "e-p:64:64"
    declare double @strtod(ptr, ptr)
    define i64 @number_length(ptr %text) {
      %whole = alloca [8 x i8], align 8
      %parts = alloca [16 x i8], align 8
      %one = call double @strtod(ptr %text, ptr %whole)
      %end = load i64, ptr %whole
      %rest = inttoptr i64 %end to ptr
      %second = getelementptr i8, ptr %parts, i64 8
      %two = call double @strtod(ptr %rest, ptr %second)
      %last = load i64, ptr %second
      %begin = ptrtoint ptr %text to i64
      %length = sub i64 %last, %begin
      ret i64 %length
    }
  )");
  const std::string Text = Program.print(
      "number_length", "text", NdType::makePtr(NdType::makeInt(1, true)));
  NodeProgram::run(Text + R"(
    int main(void) {
      static char text[] = "12.5 -7e1x";
      return number_length((void *)text) != 9;
    }
  )");
}

TEST(LLVMCSourcePointers, ComplexResultIdentitySurvivesCallsAndSerialization) {
  for (const Arch Architecture : {Arch::X64, Arch::MIPS32}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (const unsigned Bytes : {4, 8}) {
      SCOPED_TRACE(Bytes);
      llvm::LLVMContext Context;
      llvm::Module Module("complex-result", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> Builder(Context);
      auto *Scalar = Bytes == 4 ? Builder.getFloatTy() : Builder.getDoubleTy();
      auto *Integer = Builder.getIntNTy(Bytes * 8);
      auto *Pair = llvm::StructType::get(Context, {Scalar, Scalar});
      auto *Make = llvm::Function::Create(
          llvm::FunctionType::get(Pair, {Integer, Integer}, false),
          llvm::GlobalValue::ExternalLinkage, "make_complex", Module);
      Make->addFnAttr(LLVMSourceComplexResult);
      ASSERT_TRUE(readLLVMSourceComplexResult(Pair, Make->getAttributes()));
      EXPECT_THROW(readLLVMSourceComplexResult(Integer, Make->getAttributes()),
                   std::invalid_argument);
      EXPECT_THROW(readLLVMSourceComplexResult(
                       llvm::StructType::get(Context, {Scalar, Scalar}, true),
                       Make->getAttributes()),
                   std::invalid_argument);
      Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Make));
      auto *NoteCall = llvm::Function::Create(
          llvm::FunctionType::get(Builder.getVoidTy(), false),
          llvm::GlobalValue::ExternalLinkage, "note_complex_call", Module);
      Builder.CreateCall(NoteCall);
      llvm::Value *Value = llvm::PoisonValue::get(Pair);
      Value = Builder.CreateInsertValue(
          Value, Builder.CreateBitCast(Make->getArg(0), Scalar), {0});
      Value = Builder.CreateInsertValue(
          Value, Builder.CreateBitCast(Make->getArg(1), Scalar), {1});
      Builder.CreateRet(Value);
      auto *Forward = llvm::Function::Create(
          llvm::FunctionType::get(Integer, {Integer, Integer}, false),
          llvm::GlobalValue::ExternalLinkage, "imaginary_bits", Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Forward));
      auto *Call =
          Builder.CreateCall(Make, {Forward->getArg(0), Forward->getArg(1)});
      Builder.CreateRet(Builder.CreateBitCast(
          Builder.CreateExtractValue(Call, {1}), Integer));
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      std::string IR;
      llvm::raw_string_ostream IRStream(IR);
      Module.print(IRStream, nullptr);
      llvm::SMDiagnostic Diagnostic;
      auto Reparsed = llvm::parseAssemblyString(IR, Diagnostic, Context);
      ASSERT_TRUE(Reparsed);
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = BinaryFormat::ELF;
      ASSERT_TRUE(LLVMCEmitter().emit(*Reparsed, OS, Options));
      const std::string Word = Bytes == 4 ? "uint32_t" : "uint64_t";
      const std::string ScalarName = Bytes == 4 ? "float" : "double";
      EXPECT_NE(Source.find(ScalarName + " _Complex make_complex"),
                std::string::npos);
      Source += "\nstatic unsigned complex_calls;\n"
                "void note_complex_call(void) { ++complex_calls; }\n"
                "int main(void) { const " +
                Word + " values[] = {0, " +
                (Bytes == 4 ? "0x80000000u, 0x7fc01234u, 0xff800000u"
                            : "0x8000000000000000ull, 0x7ff8000000001234ull, "
                              "0xfff0000000000000ull") +
                "}; for(unsigned i=0;i<4;++i) for(unsigned j=0;j<4;++j) { "
                "complex_calls=0; " +
                ScalarName + " _Complex z=make_complex(values[i],values[j]); " +
                ScalarName + " r=__real__ z, m=__imag__ z; " + Word +
                " a,b; __builtin_memcpy(&a,&r,sizeof(a)); "
                "__builtin_memcpy(&b,&m,sizeof(b)); "
                "if(a!=values[i] || b!=values[j] || "
                "imaginary_bits(values[i],values[j])!=values[j] || "
                "complex_calls!=2) return 1; "
                "} return 0; }\n";
      for (const auto Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Source, {Optimization});
    }
  }
}

TEST(LLVMCSourcePointers, TableCallsKeepConvertedAddressesAndOverlappingBits) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64"
define i64 @from_table(ptr %object, i64 %arg) {
  %table = load i64, ptr %object
  %entry = add i64 %table, 8
  %at = inttoptr i64 %entry to ptr
  %bits = load i64, ptr %at
  %low = trunc i64 %bits to i63
  %callee = inttoptr i63 %low to ptr
  %result = call i64 %callee(i64 %arg)
  ret i64 %result
}
define i64 @from_base(ptr %object, i64 %arg) {
  %bits = load i64, ptr %object
  %low = trunc i64 %bits to i63
  %table = zext i63 %low to i64
  %entry = add i64 %table, 8
  %at = inttoptr i64 %entry to ptr
  %word = load i64, ptr %at
  %callee = inttoptr i64 %word to ptr
  %result = call i64 %callee(i64 %arg)
  ret i64 %result
}
define i64 @from_or(ptr %object, i64 %arg) {
  %table = load i64, ptr %object
  %entry = or i64 %table, 8
  %at = inttoptr i64 %entry to ptr
  %word = load i64, ptr %at
  %callee = inttoptr i64 %word to ptr
  %result = call i64 %callee(i64 %arg)
  ret i64 %result
}
)",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, {}));
  // Both table entries are callable. The address of the second already
  // has bit 3 set, so OR selects it again while addition skips to the third.
  // A tag in either loaded word must disappear before using the pointer.
  Source += R"c(
static uint64_t selected(uint64_t x) { return x + 7; }
static uint64_t other(uint64_t x) { return x + 9; }
int main(void) {
    _Alignas(16) uint64_t slots[3] = { 0, (uintptr_t)selected, (uintptr_t)other };
    uint64_t base = (uintptr_t)&slots[1];
    if (from_or(&base, 1) != 8) return 1;
    const uint64_t tag = UINT64_C(1) << 63;
    base = (uintptr_t)slots;
    if ((slots[1] | base) & tag) return 0;
    slots[1] |= tag;
    if (from_table(&base, 2) != 9) return 2;
    slots[1] &= ~tag;
    base |= tag;
    if (from_base(&base, 3) != 10) return 3;
    return 0;
}
)c";
  for (auto Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Source, {Level});
}

TEST(LLVMCSourcePointers, IntegerCallTargetsUseThePointerWidth) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64-p1:32:32"
define i64 @from_narrow(i32 %code, i64 %arg) {
  %callee = inttoptr i32 %code to ptr
  %result = call i64 %callee(i64 %arg)
  ret i64 %result
}
define i64 @from_constant() {
  %result = call i64 inttoptr (i16 -1 to ptr)()
  ret i64 %result
}
define i64 @from_wide(i64 %code, i64 %arg) {
  %low = zext i64 %code to i128
  %wide = or i128 %low, 18446744073709551616
  %callee = inttoptr i128 %wide to ptr
  %result = call i64 %callee(i64 %arg)
  ret i64 %result
}
define ptr addrspace(1) @as_word(i64 %code) {
  %ptr = inttoptr i64 %code to ptr addrspace(1)
  ret ptr addrspace(1) %ptr
}
)",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, {}));
  // The negative literal denotes the low sixteen bits only.
  EXPECT_NE(Source.find("(uint16_t)(-1)"), std::string::npos) << Source;
  Source += R"c(
static uint64_t triple(uint64_t x) { return x * 3; }
int main(void) {
    if ((uintptr_t)as_word(UINT64_C(0x100000007)) != 7) return 1;
    return from_wide((uintptr_t)triple, 7) != 21;
}
)c";
  for (auto Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Source, {Level, "-Werror=int-to-pointer-cast"});
}

TEST(LLVMCSourcePointers, ARM64ImageBackedImportLoadBelongsToItsCalleeUse) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64"
@__nd_data_180000000.image = external global [8994 x i8], align 4096, !neverd.source.image-storage !0
define i32 @only_call(ptr %handle) {
  %slot = load volatile i64, ptr getelementptr (i8, ptr @__nd_data_180000000.image, i64 8640), align 8
  %callee = inttoptr i64 %slot to ptr
  %r = call i32 %callee(ptr %handle)
  ret i32 %r
}
define i32 @two_calls(ptr %first, ptr %second, i1 %again) {
  %shared_slot = load volatile i64, ptr getelementptr (i8, ptr @__nd_data_180000000.image, i64 8640), align 8
  %shared_callee = inttoptr i64 %shared_slot to ptr
  %a = call i32 %shared_callee(ptr %first)
  br i1 %again, label %both, label %one
one:
  ret i32 %a
both:
  %b = call i32 %shared_callee(ptr %second)
  %r = add i32 %a, %b
  ret i32 %r
}
define i32 @also_pass_pointer() {
  %slot = load volatile i64, ptr getelementptr (i8, ptr @__nd_data_180000000.image, i64 8640), align 8
  %callee = inttoptr i64 %slot to ptr
  %r = call i32 %callee(ptr %callee)
  ret i32 %r
}
!0 = !{}
)",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Import Entry;
  Entry.Name = "IcmpCloseHandle";
  Entry.Module = "iphlpapi.dll";
  Entry.IATAddr = 0x1800021C0;
  Image.Imports.push_back(Entry);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  for (const auto &Fn : *Module) {
    SCOPED_TRACE(Fn.getName().str());
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(
        LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image, &Fn));
    Out.flush();
    EXPECT_NE(Source.find("IcmpCloseHandle("), std::string::npos) << Source;
    const bool ReadAsValue = Fn.getName() == "also_pass_pointer";
    if (Fn.getName() == "two_calls") {
      // The emitter can rename both temporaries. Even when the cast feeds
      // different blocks there is no materialized slot for it to convert.
      EXPECT_EQ(Source.find(" = (void*)"), std::string::npos) << Source;
      EXPECT_GE(llvm::StringRef(Source).count("IcmpCloseHandle("), 2u)
          << Source;
    }
    // Calling through the import does not itself need a data read.
    // Passing the slot as a value needs one volatile i64, not eight bytes.
    EXPECT_EQ(llvm::StringRef(Source).count(
                  "const volatile struct __attribute__((packed, may_alias)) "
                  "{ uint64_t value; }"),
              ReadAsValue ? 1u : 0u)
        << Source;
    EXPECT_EQ(Source.find("volatile uint8_t"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("unk_180000000") != std::string::npos, ReadAsValue)
        << Source;
  }
}

TEST(LLVMCSourcePointers, ACalledIATEntryDoesNotDeclareASecondDataObject) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64"
@__nd_data_2000 = external global i64
define i32 @read_id() {
  %slot = load volatile i64, ptr @__nd_data_2000, align 8
  %callee = inttoptr i64 %slot to ptr
  %r = call i32 %callee()
  ret i32 %r
}
)",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Import Entry;
  Entry.Name = "GetCurrentProcessId";
  Entry.Module = "kernel32.dll";
  Entry.IATAddr = 0x2000;
  Image.Imports.push_back(Entry);
  Segment Data;
  Data.Name = ".idata";
  Data.VA = Entry.IATAddr;
  Data.Size = sizeof(uint64_t);
  Data.Flags = SegmentFlags::Readable;
  Data.Data.assign(Data.Size, 0xFF);
  Image.Segments.push_back(std::move(Data));
  ASSERT_TRUE(Image.recordImportStorageSlot(
      Entry.IATAddr, Entry.Name, 0, ImportStorageEvidence::ImportDirectory));
  Symbol Slot;
  Slot.Name = Entry.Name;
  Slot.Addr = Entry.IATAddr;
  Image.Symbols.push_back(Slot);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
  EXPECT_NE(Source.find("GetCurrentProcessId(void);"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("GetCurrentProcessId()"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("extern uint8_t GetCurrentProcessId;"),
            std::string::npos)
      << Source;
}

TEST(LLVMCSourcePointers, DirectAndImportedCallsShareTheRuntimePrototype) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:32:32"
@__nd_data_2000 = external global i32
declare i32 @_controlfp_s(ptr, i32, i32)
define i32 @read_control() {
  %frame = alloca [16 x i8], align 4
  %word = getelementptr i8, ptr %frame, i32 4
  %prior = call i32 @_controlfp_s(ptr %word, i32 0, i32 0)
  %slot = load volatile i32, ptr @__nd_data_2000, align 4
  %callee = inttoptr i32 %slot to ptr
  %result = call i32 %callee(ptr %word, i32 %prior, i32 1)
  ret i32 %result
}
)",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits32;
  Import Entry;
  Entry.Name = "_controlfp_s";
  Entry.Module = "ucrtbase.dll";
  Entry.IATAddr = 0x2000;
  Image.Imports.push_back(Entry);
  Segment Data;
  Data.Name = ".idata";
  Data.VA = Entry.IATAddr;
  Data.Size = sizeof(uint32_t);
  Data.Flags = SegmentFlags::Readable;
  Data.Data.assign(Data.Size, 0);
  Image.Segments.push_back(std::move(Data));
  ASSERT_TRUE(Image.recordImportStorageSlot(
      Entry.IATAddr, Entry.Name, 0, ImportStorageEvidence::ImportDirectory));
  Symbol Slot;
  Slot.Name = Entry.Name;
  Slot.Addr = Entry.IATAddr;
  Image.Symbols.push_back(Slot);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
  llvm::StringRef Text(Source);
  EXPECT_EQ(Text.count("extern int32_t _controlfp_s(uint32_t *"), 1u) << Source;
  EXPECT_EQ(Text.count("_controlfp_s((uint32_t *)(uintptr_t)("), 2u) << Source;
}

TEST(LLVMCSourcePointers, Win32ThrowKeepsTheObjectAndItsDescriptor) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:32:32"
declare void @__CxxThrowException(ptr, ptr) noreturn
define void @raise_value(ptr %info) {
  %object = alloca i32, align 4
  store i32 17, ptr %object, align 4
  call void @__CxxThrowException(ptr %object, ptr %info)
  unreachable
}
)",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X86;
  Options.Format = BinaryFormat::COFF;
  for (bool Structured : {false, true}) {
    SCOPED_TRACE(Structured);
    Options.StructuredExceptionSyntax = Structured;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
    llvm::StringRef Text(Source);
    EXPECT_FALSE(Text.contains("throw ")) << Source;
    EXPECT_TRUE(
        Text.contains("stdcall)) void _CxxThrowException(void *, void *)"))
        << Source;
    EXPECT_EQ(Text.count("_CxxThrowException("), 2u) << Source;
    EXPECT_TRUE(Text.contains(", (void *)(uintptr_t)(info)")) << Source;
    EXPECT_TRUE(Text.contains("__builtin_unreachable()")) << Source;
  }
}

TEST(LLVMCSourcePointers, AHeaderCanDeclareAnImportBesideItsRecordTag) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    declare i32 @inspect(ptr)
    define i32 @use_inspect(ptr %arg) {
      %result = call i32 @inspect(ptr %arg)
      ret i32 %result
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions Types;
    Types.HeaderRecords["inspect"] = false;
    Types.Tags["inspect"] = false;
    Types.Identifiers = {"inspect"};
    Types.Text = "struct inspect { uint64_t word; };\n";
    return Types;
  };
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options));
  EXPECT_NE(Source.find("struct inspect {"), std::string::npos);
  EXPECT_EQ(Source.find("typedef struct inspect inspect"), std::string::npos);
  source_call_execution_test::checkSyntax(Source, {"-std=c11"});
}

TEST(LLVMCSourcePointers, PassFrameBytesToAHeaderObjectPointer) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    declare i32 @sigemptyset(ptr)
    define i32 @initialize() {
      %frame = alloca [144 x i8], align 16
      %set = getelementptr inbounds i8, ptr %frame, i64 8
      %result = call i32 @sigemptyset(ptr %set)
      ret i32 %result
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options));
  ASSERT_NE(Source.find("#include <signal.h>"), std::string::npos) << Source;
  EXPECT_LT(Source.find("#undef sigemptyset\n"), Source.find("sigemptyset("))
      << Source;
  EXPECT_NE(Source.find("sigemptyset((void *)"), std::string::npos) << Source;
  source_call_execution_test::checkSyntax(
      Source, {"-std=gnu11", "-Werror=incompatible-pointer-types"});
}

TEST(LLVMCSourcePointers, StandaloneHeaderBooleanCompilesAsC17) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    declare i8 @check_name(ptr)
    define i8 @use_check(ptr %name) {
      %result = call i8 @check_name(ptr %name)
      ret i8 %result
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  PointerContext Debug;
  auto &Check = Debug.Functions[0x2000];
  Check.Name = "check_name";
  Check.ReturnType = NdType::makeInt(1, false);
  Check.ReturnType->SourceName = "bool";
  Check.Params = {{"name", NdType::makePtr(NdType::makeInt(2, false))}};
  Check.PrototypeLibrary = "fixture-header";
  Check.PrototypeFromHeader = true;
  Check.PortablePrototypeDeclaration = "bool check_name(uint16_t *name)";
  Check.PortableParameterTypes = {"uint16_t *"};
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
  OS.flush();
  ASSERT_NE(Source.find("bool check_name("), std::string::npos) << Source;
  source_call_execution_test::checkSyntax(
      Source,
      {"--target=aarch64-pc-windows-msvc", "-std=c17", "-ffreestanding"});
}

TEST(LLVMCSourceParameters, DebugWordRequiresUnobservedUpperBits) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    define i32 @forward(i64 %input) {
      %r = call i32 @low(i64 %input)
      ret i32 %r
    }
    define i32 @low(i64 %input) {
      %v = trunc i64 %input to i32
      ret i32 %v
    }
    define i32 @masked(i64 %input) {
      %m = and i64 %input, 2147483648
      %v = trunc i64 %m to i32
      ret i32 %v
    }
    define i32 @upper(i64 %input) {
      %h = lshr i64 %input, 32
      %v = trunc i64 %h to i32
      ret i32 %v
    }
    @saved = global ptr @escapes
    define i32 @escapes(i64 %input) {
      %v = trunc i64 %input to i32
      ret i32 %v
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  PointerContext Debug;
  va_t Entry = 0x1000;
  for (const char *Name : {"low", "masked", "upper", "escapes"}) {
    auto &Signature = Debug.Functions[Entry];
    Signature.Addr = Entry;
    Signature.Name = Name;
    Signature.ReturnType = NdType::makeInt(4, false);
    Signature.Params = {
        {"input", NdType::makeInt(4, Signature.Name == "masked")}};
    rewrite_source::setOriginalVA(*Module->getFunction(Name), Entry++);
  }
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  auto Render = [&](const llvm::Function *Only = nullptr) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    EXPECT_TRUE(
        LLVMCEmitter().emit(*Module, Out, Options, &Debug, nullptr, Only));
    return Text;
  };
  const std::string Header = "#include <stdint.h>\nuint32_t low(uint32_t);\n";
  const std::string Whole = Render();
  EXPECT_NE(Whole.find("low(uint32_t input)"), std::string::npos) << Whole;
  EXPECT_NE(Whole.find("masked(int32_t input)"), std::string::npos) << Whole;
  EXPECT_NE(Whole.find("upper(uint64_t input)"), std::string::npos) << Whole;
  EXPECT_NE(Whole.find("escapes(uint64_t input)"), std::string::npos) << Whole;
  source_call_execution_test::checkSyntax(Header + Whole, {"-std=c11"});
  source_call_execution_test::checkSyntax(
      Header + Render(Module->getFunction("forward")), {"-std=c11"});
  source_call_execution_test::checkSyntax(
      Header + Render(Module->getFunction("low")), {"-std=c11"});
  Options.PreserveLLVMFunctionTypes = true;
  EXPECT_EQ(Render().find("low(uint32_t"), std::string::npos);

  Options.PreserveLLVMFunctionTypes = false;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::COFF;
  EXPECT_NE(Render().find("low(uint32_t input)"), std::string::npos);
  Options.TheArch = Arch::X86;
  Module->setDataLayout("e-p:32:32");
  EXPECT_EQ(Render().find("low(uint32_t"), std::string::npos);
}

TEST(LLVMCSourceParameters, NarrowDebugParametersRespectObservedBits) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    define i32 @byte_mask(i32 %input) {
      %r = and i32 %input, 129
      ret i32 %r
    }
    define i32 @short_bits(i64 %input) {
      %s = trunc i64 %input to i16
      %r = zext i16 %s to i32
      ret i32 %r
    }
    define i32 @uses_bit_eight(i32 %input) {
      %r = and i32 %input, 256
      ret i32 %r
    }
    define i32 @call_both(i32 %x, i64 %y) {
      %a = call i32 @byte_mask(i32 %x)
      %b = call i32 @short_bits(i64 %y)
      %r = add i32 %a, %b
      ret i32 %r
    }
  )",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  PointerContext Debug;
  va_t Entry = 0x1000;
  auto Bind = [&](const char *Name, unsigned Bytes, bool Signed) {
    auto &Signature = Debug.Functions[Entry];
    Signature.Addr = Entry;
    Signature.Name = Name;
    Signature.ReturnType = NdType::makeInt(4, false);
    Signature.Params = {{"input", NdType::makeInt(Bytes, Signed)}};
    rewrite_source::setOriginalVA(*Module->getFunction(Name), Entry++);
  };
  Bind("byte_mask", 1, false);
  Bind("short_bits", 2, true);
  Bind("uses_bit_eight", 1, false);

  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  auto Render = [&](const llvm::Function *Only = nullptr) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    EXPECT_TRUE(
        LLVMCEmitter().emit(*Module, Out, Options, &Debug, nullptr, Only));
    return Text;
  };
  const std::string Header = "#include <stdint.h>\n"
                             "uint32_t byte_mask(uint8_t);\n"
                             "uint32_t short_bits(int16_t);\n";
  const std::string Whole = Render();
  EXPECT_NE(Whole.find("uses_bit_eight(uint32_t input)"), std::string::npos);
  source_call_execution_test::checkSyntax(
      Header + Render(Module->getFunction("call_both")), {"-std=c11"});
  const std::string Test = Header + Whole + R"(
    int main(void) {
      for (int32_t i = INT16_MIN; i <= INT16_MAX; ++i) {
        uint32_t bits = (uint16_t)i;
        if (byte_mask((uint8_t)i) != (bits & 129) ||
            short_bits((int16_t)i) != bits ||
            uses_bit_eight(bits) != (bits & 256) ||
            call_both(bits | 0xffff0000u, bits | UINT64_C(0x1234000000000000))
                != (bits & 129) + bits)
          return 1;
      }
      return 0;
    }
  )";
  for (const auto *Optimization : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Test, {Optimization});

  Options.Format = BinaryFormat::COFF;
  source_call_execution_test::checkSyntax(
      Header + Render(),
      {"--target=x86_64-pc-windows-msvc", "-ffreestanding", "-std=c11"});
}

TEST(LLVMCSourcePointers, ASlotAStoreRunsIntoStaysInTheFrame) {
  // `extern "C" fn boundary` of a Rust fixture saves RAX with an alignment
  // push beside its guard, and LLVM merges the two stores into one: a local
  // standing apart from the frame's bytes for the guard's address, which the
  // cleanup passes to drop_in_place, would never hold what that store wrote.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare void @drop(ptr)
define i32 @boundary(i32 %value) {
entry:
  %frame = alloca [104 x i8], align 16
  %top = getelementptr inbounds i8, ptr %frame, i64 24
  %rsp_init = ptrtoint ptr %top to i64
  %saved = add i64 %rsp_init, -8
  %slot = inttoptr i64 %saved to ptr
  store i64 8589934592, ptr %slot, align 8
  %at = add i64 %rsp_init, -4
  %guard = inttoptr i64 %at to ptr
  call void @drop(ptr %guard)
  ret i32 1
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  rewrite_source::setOriginalVA(*Module->getFunction("boundary"), 0x1000);
  rewrite_source::setOriginalVA(*Module->getFunction("drop"), 0x2000);
  PointerContext Debug;
  auto &Drop = Debug.Functions[0x2000];
  Drop.Addr = 0x2000;
  Drop.Name = "drop";
  Drop.Params = {
      {"self", NdType::makePtr(NdType::makeNamedRecord("fixture::Noisy", 4))}};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
  OS.flush();
  EXPECT_EQ(Text.find("var_m4"), std::string::npos) << Text;
  EXPECT_NE(Text.find("0x200000000"), std::string::npos) << Text;
}

TEST(LLVMCSourceParameters, ATwoWordRecordParameterTakesBothWordsItsCallsPass) {
  // Rust's resume_unwind takes a Box<dyn Any + Send>: a data and a vtable
  // pointer, which two registers carry. Its debug signature's one parameter
  // is two of the values its calls pass, so its declaration and its calls
  // keep both; counting parameters dropped the vtable.
  for (const Arch Architecture : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    constexpr va_t Entry = 0x2000;
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(R"(
declare i64 @resume(i64, i64)
define i64 @relay(i64 %data, i64 %vtable) {
  %result = call i64 @resume(i64 %data, i64 %vtable)
  ret i64 %result
}
)",
                                            Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    rewrite_source::setOriginalVA(*Module->getFunction("resume"), Entry);
    PointerContext Debug;
    auto &Source = Debug.Functions[Entry];
    Source.Addr = Entry;
    Source.Name = "resume";
    Source.ReturnType = NdType::makeInt(8, false);
    Source.Params = {
        {"payload",
         NdType::makeNamedRecord(
             "alloc::boxed::Box<dyn core::any::Any + core::marker::Send>",
             16)}};
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    Options.Format = BinaryFormat::ELF;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
    OS.flush();
    EXPECT_NE(Text.find("resume(uint64_t, uint64_t)"), std::string::npos)
        << Text;
    EXPECT_NE(Text.find("resume(data, vtable)"), std::string::npos) << Text;
  }
}

TEST(LLVMCSourceParameters, AGoSignatureCountsNoArgumentItsCallsPass) {
  // Go's DWARF lists a generic shape method's receiver and parameters but
  // not the dictionary its calls pass after the receiver:
  // `HashTrieMap[go.shape...].initSlow(ht)` reads it in RBX. A signature not
  // of the platform's C convention locates no argument, so the declaration
  // and the calls keep the dictionary, whether the unit defines the callee
  // or declares it.
  for (const bool Defined : {false, true}) {
    SCOPED_TRACE(Defined);
    constexpr va_t Entry = 0x2000;
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    const std::string Callee = Defined ? R"(
define i64 @shape_init(ptr %ht, i64 %dict) {
  %bits = ptrtoint ptr %ht to i64
  %sum = add i64 %bits, %dict
  ret i64 %sum
}
)"
                                       : "declare i64 @shape_init(ptr, i64)\n";
    auto Module = llvm::parseAssemblyString(Callee + R"(
define i64 @shape_range(ptr %ht, i64 %dict) {
  %result = call i64 @shape_init(ptr %ht, i64 %dict)
  ret i64 %result
}
)",
                                            Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    rewrite_source::setOriginalVA(*Module->getFunction("shape_init"), Entry);
    PointerContext Debug;
    auto &Source = Debug.Functions[Entry];
    Source.Addr = Entry;
    Source.Name = "shape_init";
    Source.PlatformConvention = false;
    Source.Params = {{"ht", NdType::makePtr(NdType::makeVoid())}};
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, &Debug));
    OS.flush();
    EXPECT_NE(Text.find("shape_init(ht, dict)"), std::string::npos) << Text;
    source_call_execution_test::checkSyntax("#include <stdint.h>\n" + Text,
                                            {"-std=c11"});
  }
}

TEST(LLVMCSourceParameters,
     AVariadicCalleeTakesItsStorageWhereNothingElseVaries) {
  // A call that hands its callee result storage in X8 goes through the
  // support routine, which passes every argument in a register. A callee
  // the lift declared variadic takes its variadic arguments on Apple's
  // stack, but one called with nothing past its fixed parameters but the
  // storage is called as a callee of those parameters alone: its call goes
  // through the routine, where one that passes a variadic word still has no
  // C form.
  for (const bool Varies : {false, true}) {
    SCOPED_TRACE(Varies);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(
        std::string(R"(
target datalayout = "e-m:o-i64:64-i128:128-n32:64-S128"
declare void @fill(i64, ...)
define i64 @caller(i64 %value) {
  %storage = alloca [24 x i8], align 8
)") +
            (Varies ? "  call void (i64, ...) @fill(i64 %value, i64 7, ptr "
                      "%storage) #0\n"
                    : "  call void (i64, ...) @fill(i64 %value, ptr %storage) "
                      "#0\n") +
            R"(  %word = load i64, ptr %storage, align 8
  ret i64 %word
}
attributes #0 = { "neverd.aarch64.indirect-result-call" }
)",
        Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    CEmitterOptions Options;
    Options.TheArch = Arch::AArch64;
    Options.Format = BinaryFormat::MachO;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    bool Emitted = false;
    try {
      Emitted = LLVMCEmitter().emit(*Module, OS, Options);
    } catch (const std::exception &Refusal) {
      Text = Refusal.what();
    }
    OS.flush();
    if (Varies) {
      EXPECT_FALSE(Emitted && Text.find("neverd_aarch64_call_with_result") !=
                                  std::string::npos)
          << Text;
      continue;
    }
    ASSERT_TRUE(Emitted) << Text;
    EXPECT_NE(Text.find("neverd_aarch64_call_with_result"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("no C form"), std::string::npos) << Text;
  }
}

TEST(LLVMCSourcePointers, AddressBoundZeroArgumentStdcallKeepsItsLinkage) {
  constexpr va_t Entry = 0x2000;
  llvm::LLVMContext Context;
  llvm::Module Module("entry-convention", Context);
  Module.setDataLayout("e-p:32:32");
  llvm::IRBuilder<> Builder(Context);
  auto *Type = llvm::FunctionType::get(Builder.getInt32Ty(), {}, false);
  auto *Fn = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                    "server_callback", Module);
  rewrite_source::setOriginalVA(*Fn, Entry);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
  Builder.CreateRet(Builder.getInt32(1));
  PointerContext Debug;
  auto &Source = Debug.Functions[Entry];
  Source.Addr = Entry;
  Source.Name = "server_callback";
  Source.CallConv = DebugCallConv::Stdcall;
  Source.ReturnType = NdType::makeInt(4, true);
  Source.PrototypeFromHeader = true;
  CEmitterOptions Options;
  Options.TheArch = Arch::X86;
  Options.Format = BinaryFormat::COFF;
  const auto render = [&] {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options, &Debug));
    return Text;
  };
  const std::string Attribute = "__attribute__((stdcall))";
  EXPECT_EQ(render().find(Attribute), std::string::npos);
  Debug.BoundEntries = {Entry};
  const auto Typed = render();
  EXPECT_NE(Typed.find(Attribute + " int32_t server_callback(void)"),
            std::string::npos)
      << Typed;
  Options.PreserveLLVMFunctionTypes = true;
  EXPECT_EQ(render().find(Attribute), std::string::npos);
  Fn->setCallingConv(llvm::CallingConv::X86_StdCall);
  EXPECT_NE(render().find(Attribute), std::string::npos);
}

TEST(LLVMCSourcePointers, ALoaderEntryPopsOnlyItsDeclaredArgumentWords) {
  llvm::LLVMContext Context;
  llvm::Module Module("loader-entry", Context);
  Module.setDataLayout("e-p:32:32");
  llvm::IRBuilder<> Builder(Context);
  auto *Word = Builder.getInt32Ty();
  auto *Type = llvm::FunctionType::get(Word, {Word, Word, Word}, false);
  auto *Fn = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                    "start_image", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
  Builder.CreateRet(Builder.getInt32(1));
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits32;
  Image.Entry = 0x2000;
  rewrite_source::setOriginalVA(*Fn, Image.Entry);
  PointerContext Debug;
  auto &Source = Debug.Functions[Image.Entry];
  Source.Addr = Image.Entry;
  Source.Name = "start_image";
  Source.CallConv = DebugCallConv::Stdcall;
  Source.ReturnType = NdType::makeInt(4, true);
  auto Pointer = NdType::makePtr(NdType::makeVoid());
  Pointer->Size = 4;
  Source.Params = {{"module", Pointer},
                   {"reason", NdType::makeInt(4)},
                   {"reserved", Pointer}};
  Source.PrototypeFromHeader = true;
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  const auto Stdcall = [&] {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options, &Debug, &Image));
    return Text.find("__attribute__((stdcall))") != std::string::npos;
  };
  EXPECT_FALSE(Stdcall());
  Debug.BoundEntries = {Image.Entry};
  EXPECT_TRUE(Stdcall());
  Options.PreserveLLVMFunctionTypes = true;
  EXPECT_FALSE(Stdcall());
  Options.PreserveLLVMFunctionTypes = false;
  ++Image.Entry;
  EXPECT_FALSE(Stdcall());
  --Image.Entry;
  Source.Params.back().second = NdType::makeInt(8);
  EXPECT_FALSE(Stdcall());
  Source.Params.pop_back();
  EXPECT_FALSE(Stdcall());
}

TEST(LLVMCSourcePointers, HeaderCallbackCastsKeepNestedPointeesAndQualifiers) {
  for (const auto &[Arch, Convention] :
       {std::pair{Arch::X86, types::CallingConvention::Cdecl},
        std::pair{Arch::X86, types::CallingConvention::Stdcall},
        std::pair{Arch::X64, types::CallingConvention::Unspecified},
        std::pair{Arch::AArch64, types::CallingConvention::Unspecified}}) {
    SCOPED_TRACE(static_cast<int>(Arch));
    SCOPED_TRACE(static_cast<int>(Convention));
    const bool Narrow = Arch == Arch::X86;
    llvm::LLVMContext Context;
    llvm::Module Module("header-callback", Context);
    Module.setDataLayout(Narrow ? "e-p:32:32" : "e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    auto *Word = Narrow ? Builder.getInt32Ty() : Builder.getInt64Ty();
    auto *Signature = llvm::FunctionType::get(Word, {Word, Word, Word}, false);
    auto *Callee =
        llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage,
                               "register_callback", Module);
    auto *Entry =
        llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage,
                               "callback_entry", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Entry));
    Builder.CreateRet(Builder.CreateCall(
        Callee, {Entry->getArg(0), Entry->getArg(1), Entry->getArg(2)}));
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    const auto Record =
        NdType::makePtr(NdType::makeNamedRecord("CallbackRecord", 4));
    const auto Output = NdType::makePtr(NdType::makeInt(4, false));
    const auto Callback = NdType::makePtr(
        NdType::makeFunc(NdType::makeVoid(), {Record, Output}, Convention));
    Record->Size = Output->Size = Callback->Size = Narrow ? 4 : 8;
    const std::string Keyword = !Narrow ? ""
                                : Convention == types::CallingConvention::Cdecl
                                    ? "__cdecl "
                                    : "__stdcall ";
    PointerContext Debug;
    FunctionSym Function;
    Function.Name = "register_callback";
    Function.ReturnType = NdType::makeInt(4, false);
    Function.Params = {
        {"Callback", Callback}, {"Input", Record}, {"Output", Output}};
    Function.PrototypeLibrary = "fixture-header";
    Function.PrototypeFromHeader = true;
    Function.PortablePrototypeDeclaration =
        "uint32_t register_callback(void (" + Keyword +
        "*Callback)(const struct "
        "CallbackRecord *, "
        "volatile uint32_t *), const struct CallbackRecord *Input, volatile "
        "uint32_t *Output)";
    Function.PortableParameterTypes = {
        "void (" + Keyword +
            "*)(const struct CallbackRecord *, volatile uint32_t *)",
        "const struct CallbackRecord *", "volatile uint32_t *"};
    Debug.Functions[0x2000] = Function;
    CEmitterOptions Options;
    Options.TheArch = Arch;
    Options.Format = BinaryFormat::COFF;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, Options, &Debug));
    Out.flush();
    Text = "#include <stdint.h>\nstruct CallbackRecord { uint32_t Value; };\n" +
           Text;
    if (Narrow) {
      Text +=
          "typedef void (" + Keyword +
          "*ExpectedCallback)(const struct CallbackRecord *, volatile uint32_t "
          "*);\n"
          "typedef uint32_t (*ExpectedRegister)(ExpectedCallback, const struct "
          "CallbackRecord *, volatile uint32_t *);\n"
          "_Static_assert(__builtin_types_compatible_p(__typeof__(&register_"
          "callback), ExpectedRegister), \"source callback identity\");\n";
      source_call_execution_test::checkSyntax(
          Text, {"--target=i686-w64-windows-gnu",
                 "-Werror=incompatible-pointer-types",
                 "-Werror=incompatible-function-pointer-types"});
      continue;
    }
    Text += R"c(
uint32_t register_callback(void (*Callback)(const struct CallbackRecord *, volatile uint32_t *),
                           const struct CallbackRecord *Input, volatile uint32_t *Output) {
  Callback(Input, Output);
  return *Output + 3;
}
static void observed(const struct CallbackRecord *Input, volatile uint32_t *Output) {
  *Output = Input->Value ^ 0xA5;
}
int main(void) {
  struct CallbackRecord Input = {0x1234};
  volatile uint32_t Output = 0;
  uint64_t Result = callback_entry((uintptr_t)&observed, (uintptr_t)&Input, (uintptr_t)&Output);
  return Output != (0x1234 ^ 0xA5) || Result != (0x1234 ^ 0xA5) + 3;
}
)c";
    for (const auto Optimization : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Text, {Optimization, "-Werror=incompatible-pointer-types",
                 "-Werror=incompatible-function-pointer-types",
                 "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(LLVMCSourcePointers, DefinitionAndCallsShareObjectAndCallbackTypes) {
  for (const auto Arch : {Arch::X64, Arch::AArch64})
    for (const auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned Mode = 0; Mode != 7; ++Mode) {
        SCOPED_TRACE(static_cast<int>(Arch));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Mode);
        const bool Selected = Mode == 1;
        const bool Preserved = Mode == 2;
        const bool Alias = Mode == 3 || Mode >= 5;
        const bool PointerCarrier = Mode >= 5;
        llvm::LLVMContext C;
        llvm::Module M("source-pointer-calls", C);
        M.setDataLayout("e-p:64:64");
        llvm::IRBuilder<> B(C);
        auto *Word = B.getInt64Ty();
        auto *Unary = llvm::FunctionType::get(Word, {Word}, false);
        // The caller precedes its definitions, as a module's physical order
        // carries no authority over a source prototype.
        auto *Caller = llvm::Function::Create(
            Unary, llvm::GlobalValue::ExternalLinkage, "bridge_entry", M);
        llvm::Type *Address = Word;
        if (PointerCarrier)
          Address = B.getPtrTy();
        auto *RoundTrip = llvm::Function::Create(
            llvm::FunctionType::get(Address, {Address}, false),
            llvm::GlobalValue::ExternalLinkage, "round_trip", M);
        auto *Apply = llvm::Function::Create(
            llvm::FunctionType::get(Word, {Word, Word}, false),
            llvm::GlobalValue::ExternalLinkage, "apply_callback", M);
        auto *Callback = llvm::Function::Create(
            Unary, llvm::GlobalValue::ExternalLinkage, "add_seven", M);
        rewrite_source::setOriginalVA(*RoundTrip, 0x2000);
        rewrite_source::setOriginalVA(*Apply, 0x3000);
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Caller));
        auto *Pointer = B.CreateCall(
            RoundTrip,
            {PointerCarrier ? B.CreateIntToPtr(Caller->getArg(0), Address)
                            : Caller->getArg(0)});
        auto *Value = B.CreateLoad(
            Word,
            PointerCarrier ? Pointer : B.CreateIntToPtr(Pointer, B.getPtrTy()));
        B.CreateRet(
            B.CreateCall(Apply, {B.CreatePtrToInt(Callback, Word), Value}));
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", RoundTrip));
        B.CreateRet(RoundTrip->getArg(0));
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Apply));
        B.CreateRet(B.CreateCall(
            Unary, B.CreateIntToPtr(Apply->getArg(0), B.getPtrTy()),
            {Apply->getArg(1)}));
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Callback));
        B.CreateRet(B.CreateAdd(Callback->getArg(0), B.getInt64(7)));
        ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
        const auto Scalar = NdType::makeInt(8, false);
        const auto PointerType = NdType::makePtr(Scalar);
        // A source pointer narrower than its machine carrier cannot change
        // either side of the signature into the compiler's native pointer.
        if (Mode == 4 || Mode == 6)
          PointerType->Size = 4;
        if (Alias)
          PointerType->TypedefName = "WORD_POINTER";
        auto Function = std::make_shared<NdType>();
        Function->Kind = NdTypeKind::Func;
        Function->RetType = Scalar;
        Function->ParamTypes = {Scalar};
        PointerContext Debug;
        FunctionSym Round;
        Round.Addr = 0x2000;
        Round.Name = "round_trip";
        Round.ReturnType = PointerType;
        Round.Params = {{"address", PointerType}};
        Debug.Functions[Round.Addr] = Round;
        FunctionSym Call;
        Call.Addr = 0x3000;
        Call.Name = "apply_callback";
        Call.ReturnType = Scalar;
        Call.Params = {{"callback", NdType::makePtr(Function)},
                       {"value", Scalar}};
        Debug.Functions[Call.Addr] = Call;
        CEmitterOptions Options;
        Options.TheArch = Arch;
        Options.Format = Format;
        Options.PreserveLLVMFunctionTypes = Preserved;
        Options.RecordDefinitions = [Alias](const std::vector<TypeRef> &) {
          CRecordDefinitions Definitions;
          if (Alias) {
            Definitions.Text = "typedef uint64_t *WORD_POINTER;\n";
            Definitions.Identifiers = {"WORD_POINTER"};
          }
          return Definitions;
        };
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        ASSERT_TRUE(LLVMCEmitter().emit(M, Out, Options, &Debug, nullptr,
                                        Selected ? Caller : nullptr));
        Out.flush();
        if (Alias)
          EXPECT_EQ(
              Text.find("WORD_POINTER round_trip(WORD_POINTER address)") !=
                  std::string::npos,
              Mode != 6)
              << Text;
        if (Selected)
          Text += R"c(
uint64_t round_trip(uint64_t address) { return address; }
uint64_t apply_callback(uint64_t callback, uint64_t value) {
  return ((uint64_t (*)(uint64_t))(uintptr_t)callback)(value);
}
uint64_t add_seven(uint64_t value) { return value + 7; }
)c";
        Text += R"c(
int main(void) {
  uint64_t value = 11;
  if (bridge_entry((uintptr_t)&value) != 18) return 1;
  value = 71;
  return bridge_entry((uintptr_t)&value) != 78;
}
)c";
        for (const auto Optimization : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Text, {Optimization, "-Werror=int-conversion",
                     "-Werror=incompatible-pointer-types",
                     "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
}
TEST(LLVMCSourcePointers, InferredPointeesSurviveSerializationAndShareCalls) {
  for (unsigned Kind : {0u, 1u, 2u})
    for (unsigned Mode : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(Kind);
      SCOPED_TRACE(Mode);
      const bool Nested = Kind == 2;
      const bool Explicit = Mode == 1;
      const bool Preserve = Mode == 2;
      const bool Selected = Mode == 3;
      llvm::LLVMContext Context;
      llvm::Module Module("inferred-source-pointers", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> Builder(Context);
      const auto Scalar = NdType::makeInt(2, false);
      const auto Record = NdType::makeNamedRecord("PointerPayload", 64);
      auto Type = NdType::makePtr(Kind ? Record : Scalar);
      if (Nested)
        Type = NdType::makePtr(Type);
      auto *Entry = llvm::Function::Create(
          llvm::FunctionType::get(Builder.getInt16Ty(), {Builder.getInt64Ty()},
                                  false),
          llvm::GlobalValue::ExternalLinkage, "pointer_entry", Module);
      auto *Forward = llvm::Function::Create(
          llvm::FunctionType::get(Builder.getInt16Ty(), {Builder.getPtrTy()},
                                  false),
          llvm::GlobalValue::ExternalLinkage, "pointer_forward", Module);
      rewrite_source::setOriginalVA(*Forward, 0x2000);
      writeLLVMSourcePointerParameter(*Forward->getArg(0), Type);
      const auto Read = readLLVMSourcePointerParameter(*Forward->getArg(0));
      ASSERT_TRUE(Read);
      auto Leaf = Read;
      while (Leaf->Kind == NdTypeKind::Ptr)
        Leaf = Leaf->Pointee;
      if (Kind) {
        EXPECT_EQ(Leaf->Size, 0u);
        EXPECT_TRUE(Leaf->Fields.empty());
      }
      Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Entry));
      Builder.CreateRet(Builder.CreateCall(
          Forward,
          {Builder.CreateIntToPtr(Entry->getArg(0), Builder.getPtrTy())}));
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Forward));
      llvm::Value *Address = Forward->getArg(0);
      if (Nested)
        Address = Builder.CreateLoad(Builder.getPtrTy(), Address);
      Builder.CreateRet(Builder.CreateLoad(Builder.getInt16Ty(), Address));
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      std::string Serialized;
      llvm::raw_string_ostream IR(Serialized);
      Module.print(IR, nullptr);
      llvm::LLVMContext RestoredContext;
      llvm::SMDiagnostic Diagnostic;
      const auto Restored =
          llvm::parseAssemblyString(Serialized, Diagnostic, RestoredContext);
      ASSERT_TRUE(Restored);
      PointerContext Debug;
      if (Explicit) {
        FunctionSym Declared;
        Declared.Addr = 0x2000;
        Declared.ReturnType = Scalar;
        Declared.Params = {{"input", NdType::makePtr()}};
        Debug.Functions.emplace(Declared.Addr, Declared);
      }
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.Format = BinaryFormat::COFF;
      Options.PreserveLLVMFunctionTypes = Preserve;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(LLVMCEmitter().emit(
          *Restored, Out, Options, Explicit ? &Debug : nullptr, nullptr,
          Selected ? Restored->getFunction("pointer_entry") : nullptr));
      Out.flush();
      if (Explicit || Preserve || Selected)
        EXPECT_EQ(Text.find("PointerPayload"), std::string::npos) << Text;
      else
        EXPECT_NE(Text.find(std::string(Kind ? "PointerPayload" : "uint16_t") +
                            (Nested ? "** " : "* ")),
                  std::string::npos)
            << Text;
      if (Selected)
        Text +=
            std::string("\nuint16_t pointer_forward(void *input) { return ") +
            (Nested ? "**(uint16_t **)input; }\n" : "*(uint16_t *)input; }\n");
      Text += R"c(
struct PointerPayload { uint16_t value; };
int main(void) {
  struct PointerPayload value = {0x1234};
  struct PointerPayload *pointer = &value;
)c";
      Text += std::string("  return pointer_entry((uintptr_t)") +
              (Nested ? "&pointer" : "&value") + " ) != 0x1234;\n}\n";
      for (const auto Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Text, {Optimization, "-Werror=int-conversion",
                   "-Werror=incompatible-pointer-types", "-fsanitize=undefined",
                   "-fsanitize-trap=all"});
    }
}

TEST(LLVMCSourcePointers, PointerSpellingRetainsSourceABIDepthBoundary) {
  llvm::LLVMContext Context;
  llvm::Module Module("pointer-attribute-depth", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getVoidTy(), {Builder.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "depth_boundary", Module);
  auto &Argument = *Function->getArg(0);
  for (bool Record : {false, true})
    for (unsigned Depth : {16u, 17u, 18u}) {
      SCOPED_TRACE(Record);
      SCOPED_TRACE(Depth);
      auto Type = Record ? NdType::makeNamedRecord("DepthPayload", 0)
                         : NdType::makeInt(2, false);
      std::string Text = "[";
      for (unsigned I = 0; I < Depth; ++I) {
        Type = NdType::makePtr(Type);
        Text += "[\"ptr\",8,false,\"\"],";
      }
      Text += Record ? "[\"record\",0,false,\"DepthPayload\"]]"
                     : "[\"int\",2,false,\"\"]]";
      // The record leaf is checked at its pointer's depth; scalar leaves
      // consume another recursion level. Keep these expectations independent
      // of the implementation's limit expression.
      const bool Accepted = Depth == 16 || (Record && Depth == 17);
      writeLLVMSourcePointerParameter(Argument, Type);
      const auto Restored = readLLVMSourcePointerParameter(Argument);
      ASSERT_EQ(bool(Restored), Accepted);
      if (Restored) {
        auto Leaf = Restored;
        for (unsigned I = 0; I < Depth; ++I) {
          ASSERT_EQ(Leaf->Kind, NdTypeKind::Ptr);
          Leaf = Leaf->Pointee;
          ASSERT_TRUE(Leaf);
        }
        EXPECT_EQ(Leaf->Kind, Record ? NdTypeKind::Struct : NdTypeKind::Int);
        if (Record)
          EXPECT_EQ(Leaf->SourceName, "DepthPayload");
      }
      // Direct attributes must retain the semantic limit too, rather than
      // relying on the writer to reject an unsupported chain first.
      Argument.addAttr(
          llvm::Attribute::get(Context, LLVMSourcePointerParameter, Text));
      EXPECT_EQ(bool(readLLVMSourcePointerParameter(Argument)), Accepted);
    }
}

TEST(LLVMCSourcePointers, MalformedOrChangedPointerCarriersIgnoreSpelling) {
  llvm::LLVMContext Context;
  llvm::Module Module("pointer-attribute-boundary", Context);
  Module.setDataLayout("e-p:64:64-p1:32:32");
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(
          Builder.getVoidTy(),
          {Builder.getPtrTy(), Builder.getInt64Ty(), Builder.getPtrTy(1)},
          false),
      llvm::GlobalValue::ExternalLinkage, "boundary", Module);
  const auto Type = NdType::makePtr(NdType::makeInt(2, false));
  writeLLVMSourcePointerParameter(*Function->getArg(0), Type);
  const auto Good =
      Function->getAttributes().getParamAttr(0, LLVMSourcePointerParameter);
  ASSERT_TRUE(readLLVMSourcePointerParameter(*Function->getArg(0)));
  for (unsigned Index : {1u, 2u}) {
    Function->getArg(Index)->addAttr(Good);
    EXPECT_FALSE(readLLVMSourcePointerParameter(*Function->getArg(Index)));
  }
  Module.setDataLayout("e-p:32:32");
  EXPECT_FALSE(readLLVMSourcePointerParameter(*Function->getArg(0)));
  Module.setDataLayout("e-p:64:64");
  for (llvm::StringRef Text :
       {"invalid", "[]", "[[\"ptr\",8,false,\"\"]]",
        "[[\"ptr\",4,false,\"\"],[\"int\",2,false,\"\"]]",
        "[[\"ptr\",8,false,\"\"],[\"int\",3,false,\"\"]]",
        "[[\"ptr\",8,false,\"\"],[\"record\",8,false,\"Record\"]]",
        "[[\"ptr\",8,false,\"\"],[\"record\",0,false,\"bad;name\"]]",
        "[[\"ptr\",8,false,\"\"],[\"function\",0,false,\"\"]]"}) {
    Function->getArg(0)->addAttr(
        llvm::Attribute::get(Context, LLVMSourcePointerParameter, Text));
    EXPECT_FALSE(readLLVMSourcePointerParameter(*Function->getArg(0)))
        << Text.str();
  }
}
} // namespace
