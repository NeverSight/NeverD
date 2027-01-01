//===- LLVMCValueTests.cpp - Executable LLVM C value semantics
//-------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/LLVMC/LLVMCFrameLayout.h"
#include "../../../lib/backend/c/pass/LLVMC/LLVMCBitTests.h"
#include "../../../lib/backend/c/pass/LLVMC/LLVMCCommonBranches.h"
#include "../../../lib/backend/c/render/X86/X86Virtualization.h"
#include "../../HostCompiler.h"
#include "SourceCallExecution.h"
#include "WindowsQualifiedFixture.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/X86/I386SegmentPair.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/backend/llvm/X86/LLVMX86BitTest.h"
#include "neverd/backend/llvm/X86/LLVMX86DivRem.h"
#include "neverd/backend/llvm/X86/X86APXAtomic.h"
#include "neverd/backend/llvm/X86/X86RepStateAsm.h"
#include "neverd/backend/llvm/X86/X86SgxAsm.h"
#include "neverd/backend/llvm/X86/X86SystemStateAsm.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/NoFolder.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <array>
#include <cstdlib>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <tuple>

namespace {

// Inspect the original declarations before applying these test-only aliases.
// A mock must not replace a routine used internally by the host's own CRT.
std::string withRuntimeMocks(const std::string &Source) {
  constexpr const char Prefix[] =
#define LLVMC_FIXTURE_MOCK(Name) "#define " #Name " neverd_fixture_" #Name "\n"
#include "LLVMCFixtureMocks.def"
#undef LLVMC_FIXTURE_MOCK
      ;
  return Prefix + Source;
}

void compileAndRun(const std::string &Source,
                   llvm::StringRef Optimization = "-O2",
                   const std::string &ReferenceIR = {},
                   bool CheckUndefinedBehavior = false, bool NativeI386 = false,
                   const std::string &CompilerOverride = {},
                   const std::string &ReferenceC = {},
                   llvm::ArrayRef<llvm::StringRef> ExtraArguments = {}) {
#ifdef NEVERD_TEST_CLANG
  std::string Compiler = NEVERD_TEST_CLANG;
#else
  auto Program = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Program)) << "clang is required for emitted C execution";
  std::string Compiler = *Program;
#endif
  if (!CompilerOverride.empty())
    Compiler = CompilerOverride;
  if (const auto Reason = neverd::test::cannotRunC(Source))
    GTEST_SKIP() << *Reason;
  if (Source.find("_BitInt(") != std::string::npos &&
      !neverd::test::compilerHasWideBitInt(Compiler))
    GTEST_SKIP() << "this Clang lacks the _BitInt width the C spells";
  llvm::SmallString<128> SourcePath, BinaryPath, ErrorPath;
  llvm::SmallString<128> ReferencePath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-value", "ll",
                                                  ReferencePath));
  llvm::FileRemover RemoveReference(ReferencePath);
  llvm::SmallString<128> ReferenceCPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-reference", "c",
                                                  ReferenceCPath));
  llvm::FileRemover RemoveReferenceC(ReferenceCPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-value", "c",
                                                  SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-value", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-value", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(SourcePath, EC);
    ASSERT_FALSE(EC);
    OS << Source;
    if (NativeI386)
      // Linux enters _start without an ABI call's return-address slot.
      // Realign before calling C, including sanitizer-instrumented fixtures.
      OS << R"(
__attribute__((noreturn, force_align_arg_pointer)) void _start(void) {
  unsigned result = main();
  __asm__ __volatile__("int $0x80" : : "a"(1), "b"(result) : "memory");
  __builtin_unreachable();
}
)";
  }
  if (!ReferenceIR.empty()) {
    llvm::raw_fd_ostream OS(ReferencePath, EC);
    ASSERT_FALSE(EC);
    OS << ReferenceIR;
  }
  if (!ReferenceC.empty()) {
    llvm::raw_fd_ostream OS(ReferenceCPath, EC);
    ASSERT_FALSE(EC);
    OS << ReferenceC;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  llvm::SmallVector<llvm::StringRef, 12> Arguments{
      Compiler,
      CompilerOverride.empty() ? "-std=c11" : "-std=c23",
      Optimization,
      "-Werror=uninitialized",
      "-Werror=return-type",
      SourcePath,
      "-o",
      BinaryPath};
  Arguments.append(ExtraArguments.begin(), ExtraArguments.end());
  if (!CompilerOverride.empty()) {
    Arguments.push_back("-fno-lto");
    Arguments.push_back("-fno-builtin-mimalloc");
  }
  if (!ReferenceIR.empty())
    Arguments.push_back(ReferencePath);
  if (!ReferenceC.empty())
    Arguments.push_back(ReferenceCPath);
  if (NativeI386) {
    // This scalar projection needs no host 32-bit C library or sanitizer
    // runtime. The Linux i386 entry executes the actual 32-bit address model.
    for (llvm::StringRef Flag :
         {"-m32", "-ffreestanding", "-nostdlib", "-static", "-Wl,-e,_start"})
      Arguments.push_back(Flag);
  }
  if (CheckUndefinedBehavior) {
    Arguments.push_back("-fsanitize=undefined");
    Arguments.push_back("-fsanitize-trap=all");
  }
  std::string Error;
  int Result = llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt,
                                         Redirects, 30, 0, &Error);
  auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
  ASSERT_EQ(Result, 0) << Error << (Errors ? (*Errors)->getBuffer().str() : "")
                       << '\n'
                       << Source;
  Result = llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                     Redirects, 30, 0, &Error);
  ASSERT_EQ(Result, 0) << Error << '\n' << Source;
}

TEST(LLVMCValues, PublicObjectsInsideAMirrorKeepTheirLinkage) {
  using namespace neverd;
  struct CounterDebug : NullDebugContext {
    DataObjectSym Counter{"steps", 0x2008, 4, false, NdType::makeInt(4)};
    std::optional<DataObjectSym> resolveDataObject(va_t VA) const override {
      return VA == Counter.Addr ? std::optional(Counter) : std::nullopt;
    }
    bool hasInfo() const override { return true; }
  };
  enum Case { Public, Local, Unknown, Oversized, InvalidName, FunctionName };
  for (Case C :
       {Public, Local, Unknown, Oversized, InvalidName, FunctionName}) {
    SCOPED_TRACE(C);
    CounterDebug Debug;
    Debug.Counter.HasLinkerName = C != Local;
    if (C == Unknown)
      Debug.Counter.Type.reset();
    if (C == Oversized) {
      Debug.Counter.Size = 8;
      Debug.Counter.Type = NdType::makeInt(8);
    }
    if (C == InvalidName)
      Debug.Counter.Name = "steps\nextra";
    if (C == FunctionName)
      Debug.Counter.Name = "advance";
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
@__nd_codeptr_2000 = linkonce_odr global <{ i64, i32 }> <{ i64 1, i32 7 }>, align 8
define void @advance(i32 %n) {
  %p = getelementptr i8, ptr @__nd_codeptr_2000, i64 8
  %v = load i32, ptr %p
  %sum = add i32 %v, %n
  store i32 %sum, ptr %p
  ret void
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Symbol Data;
    Data.Name = Debug.Counter.Name;
    Data.Addr = Debug.Counter.Addr;
    Image.Symbols.push_back(Data);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, &Debug, &Image));
    if (C != Public) {
      EXPECT_EQ(Source.find(".globl "), std::string::npos) << Source;
      continue;
    }
    const std::string Driver = R"(
extern unsigned steps;
void advance(unsigned);
int main(void) {
  if (steps != 7) return 1;
  steps = 12;
  advance(3);
  return steps != 15;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, false, false, {}, Driver);
  }
}

TEST(LLVMCValues, DebugNamedCallbackSlotsKeepTheirLoadedTargets) {
  using namespace neverd;
  constexpr va_t Address = 0x140003000;
  class CallbackDebug : public NullDebugContext {
  public:
    std::optional<DataObjectSym> resolveDataObject(va_t VA) const override {
      if (VA == 0x140003000)
        return DataObjectSym{"runtime_callback", VA, 8, false};
      return std::nullopt;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    SCOPED_TRACE(unsigned(Format));
    llvm::LLVMContext Context;
    llvm::Module Module("debug_named_callback", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *Slot = new llvm::GlobalVariable(
        Module, B.getInt64Ty(), false, llvm::GlobalValue::ExternalLinkage,
        nullptr, (kNdDataPrefix + llvm::utohexstr(Address)).str());
    auto *Type =
        llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false);
    auto *Function =
        llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                               "call_runtime_callback", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Target =
        B.CreateIntToPtr(B.CreateLoad(B.getInt64Ty(), Slot), B.getPtrTy());
    B.CreateRet(B.CreateCall(Type, Target, {Function->getArg(0)}));
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = Format;
    Symbol Data;
    Data.Name = "runtime_callback";
    Data.Addr = Address;
    Image.Symbols.push_back(Data);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = Format;
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, &Debug, &Image));
    Source += R"(
uint64_t runtime_callback;
static unsigned calls;
static uint64_t first_target(uint64_t value) { ++calls; return value + 7; }
static uint64_t second_target(uint64_t value) { ++calls; return value ^ 0x55; }
int main(void) {
  runtime_callback = (uintptr_t)&first_target;
  if (call_runtime_callback(5) != 12) return 1;
  runtime_callback = (uintptr_t)&second_target;
  if (call_runtime_callback(5) != 0x50) return 2;
  return calls != 2;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, true);
  }
}

TEST(LLVMCValues, AnAddressPassedToASymbolOnlyDefinitionsIntegerConverts) {
  // A definition only the symbol table names, as Rust's standard library is
  // without DWARF types, keeps its LLVM integer parameters in C. A call that
  // passes a frame buffer's address there converts it to the integer, as C
  // passes no pointer to an integer parameter. The debug function alone, a
  // name with no parameters, typed no parameter of the definition.
  using namespace neverd;
  constexpr va_t CalleeAddress = 0x401000;
  class SymbolOnly : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t VA) const override {
      if (VA != 0x401000)
        return std::nullopt;
      FunctionSym Function;
      Function.Name = "consume_buffer";
      Function.Addr = VA;
      Function.Size = 16;
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  llvm::LLVMContext Context;
  llvm::Module Module("symbol_only_callee", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *CalleeType =
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false);
  auto *Callee = llvm::Function::Create(
      CalleeType, llvm::GlobalValue::ExternalLinkage, "consume_buffer", Module);
  rewrite_source::setOriginalVA(*Callee, CalleeAddress);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Callee));
  B.CreateRet(B.CreateLoad(B.getInt64Ty(),
                           B.CreateIntToPtr(Callee->getArg(0), B.getPtrTy())));
  auto *Caller = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {}, false),
      llvm::GlobalValue::ExternalLinkage, "fill_and_consume", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
  auto *Buffer = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 16));
  B.CreateStore(B.getInt64(0x1234), Buffer);
  B.CreateRet(B.CreateCall(Callee, {B.CreatePtrToInt(Buffer, B.getInt64Ty())}));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, &Debug, &Image));
  EXPECT_NE(Source.find("consume_buffer((uint64_t)(uintptr_t)("),
            std::string::npos)
      << Source;
  Source += R"(
int main(void) { return fill_and_consume() != 0x1234; }
)";
  compileAndRun(Source, "-O0", {}, true);
}

TEST(LLVMCValues, AnAddressInsertedAsAnIntegerMemberConverts) {
  // An AArch64 outlined routine returns a frame address in X0, its record's
  // first integer member. The member takes the integer the address converts
  // to: C assigns no pointer to an integer.
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::Module Module("address_member", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Pair = llvm::StructType::get(B.getInt64Ty(), B.getInt64Ty());
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Pair, {}, false),
      llvm::GlobalValue::ExternalLinkage, "frame_pair", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Buffer = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 16));
  B.CreateStore(B.getInt64(5), Buffer);
  llvm::Value *Result =
      B.CreateInsertValue(llvm::ConstantAggregateZero::get(Pair),
                          B.CreatePtrToInt(Buffer, B.getInt64Ty()), {0});
  Result = B.CreateInsertValue(Result, B.getInt64(7), {1});
  B.CreateRet(Result);
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options));
  EXPECT_NE(Source.find(".field_0 = (uint64_t)(uintptr_t)("), std::string::npos)
      << Source;
  Source += R"(
int main(void) {
  __typeof__(frame_pair()) pair = frame_pair();
  return pair.field_0 == 0 || pair.field_1 != 7;
}
)";
  compileAndRun(Source, "-O0", {}, true);
}

TEST(LLVMCValues, TwoImportsOfOneStemTakeTwoIdentifiers) {
  // A Mach-O image imports both `operator new` routines. A call proved the
  // aligned one's routine, and the GOT mirror named the other's symbol
  // first, which a call then calls. Each import's identifier is its own
  // and links by its symbol: one `operator_new` called both, and the
  // mirror's slot held the aligned routine's address.
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::Module Module("two_new", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Aligned = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty(), B.getInt64Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "_ZnwmSt11align_val_t", Module);
  auto *Plain = new llvm::GlobalVariable(Module, B.getInt8Ty(), false,
                                         llvm::GlobalValue::ExternalLinkage,
                                         nullptr, "_Znwm");
  data_symbol::markImport(*Plain);
  auto *Caller = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "allocate_both", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
  llvm::Value *First =
      B.CreateCall(Aligned, {Caller->getArg(0), B.getInt64(16)});
  llvm::Value *Second = B.CreateCall(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false), Plain,
      {Caller->getArg(0)});
  B.CreateRet(B.CreateAdd(First, Second));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::MachO;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options));
  EXPECT_NE(Source.find("operator_new_2() __asm__(\"__Znwm\")"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("operator_new_2(arg0)"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__asm__(\"__ZnwmSt11align_val_t\")"),
            std::string::npos)
      << Source;
}

TEST(LLVMCValues, AddressTakenAndCalledCopiesKeepTheirLinkSymbol) {
  // A direct call and a stored callback can have distinct LLVM declarations
  // for the same image routine. The C allocator disambiguates the second
  // after its address suffix, but the linker must still see the image name.
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto M = llvm::parseAssemblyString(R"ir(
    target datalayout = "e-p:64:64"
    declare i64 @memcpy(i64, i64, i64)
    declare i64 @saved_writer(i64, i64, i64)
    declare i64 @memmove(i64, i64, i64)
    define i64 @select_writer(ptr %out, i64 %dst, i64 %src) {
      store ptr @saved_writer, ptr %out
      %p = getelementptr ptr, ptr %out, i64 1
      store ptr @memmove, ptr %p
      %r = call i64 @memcpy(i64 %dst, i64 %src, i64 4)
      ret i64 %r
    }
  )ir",
                                     Error, Context);
  ASSERT_TRUE(M);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  constexpr va_t Copy = 0x401000;
  Image.addSymbol("memcpy", Copy, 16, true).Origin = NameOrigin::Stated;
  rewrite_source::setOriginalVA(*M->getFunction("memcpy"), Copy);
  rewrite_source::setOriginalVA(*M->getFunction("saved_writer"), Copy);
  ASSERT_FALSE(llvm::verifyModule(*M, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*M, Stream, Options, nullptr, &Image));
  const llvm::StringRef Text(Source);
  EXPECT_TRUE(Text.contains("#include <string.h>")) << Source;
  EXPECT_EQ(Text.count("__asm__(\"memcpy\")"), 2u) << Source;
}

TEST(LLVMCValues, AReadOnlyViewAWiderMirrorHoldsIsThatObject) {
  // The emitter mirrors a Mach-O header whole and also keeps an 8-byte view
  // of it, both at its address, which C names by one identifier. The unit
  // defines the object once: the view's bytes begin the mirror's.
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::Module Module("header_views", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  const uint8_t Header[16] = {0xCF, 0xFA, 0xED, 0xFE, 12, 0, 0, 1,
                              0,    0,    0,    0,    2,  0, 0, 0};
  auto *View = new llvm::GlobalVariable(
      Module, llvm::ArrayType::get(B.getInt8Ty(), 8), true,
      llvm::GlobalValue::LinkOnceODRLinkage,
      llvm::ConstantDataArray::get(Context, llvm::ArrayRef<uint8_t>(Header, 8)),
      "__nd_data_100000000.8.rodata");
  auto *Mirror = new llvm::GlobalVariable(
      Module, llvm::ArrayType::get(B.getInt8Ty(), 16), true,
      llvm::GlobalValue::LinkOnceODRLinkage,
      llvm::ConstantDataArray::get(Context, llvm::ArrayRef<uint8_t>(Header)),
      "__nd_data_100000000.rodata");
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {}, false),
      llvm::GlobalValue::ExternalLinkage, "header_words", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  llvm::Value *Magic = B.CreateLoad(B.getInt64Ty(), View);
  llvm::Value *Type = B.CreateLoad(
      B.getInt64Ty(), B.CreateConstGEP1_64(B.getInt8Ty(), Mirror, 8));
  B.CreateRet(B.CreateXor(Magic, Type));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::MachO;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options));
  // Each definition of an image object initializes its bytes.
  size_t Definitions = 0;
  for (size_t At = Source.find("] = {"); At != std::string::npos;
       At = Source.find("] = {", At + 1))
    ++Definitions;
  EXPECT_EQ(Definitions, 1u) << Source;
  Source += R"(
int main(void) {
  return header_words() !=
         (UINT64_C(0x0100000CFEEDFACF) ^ UINT64_C(0x0000000200000000));
}
)";
  compileAndRun(Source, "-O0", {}, true);
}

TEST(LLVMCValues, AMinGWConstructorKeepsItsArgument) {
  // mingw-w64's GCC C++ follows the Itanium ABI on COFF. Its constructor
  // `CleanupCounter(long)` reads as `CleanupCounter_ctor`, which no
  // Microsoft member rule describes: the call passes `this` and the count,
  // where the MSVC constructor rule kept `this` alone.
  using namespace neverd;
  constexpr va_t CtorAddress = 0x140001000;
  llvm::LLVMContext Context;
  llvm::Module Module("mingw_ctor", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Ctor = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getInt64Ty(), B.getInt32Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage,
      "_ZN12_GLOBAL__N_114CleanupCounterC2El", Module);
  rewrite_source::setOriginalVA(*Ctor, CtorAddress);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Ctor));
  B.CreateStore(Ctor->getArg(1),
                B.CreateIntToPtr(Ctor->getArg(0), B.getPtrTy()));
  B.CreateRetVoid();
  auto *Use = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {B.getInt32Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "count_scope", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Use));
  auto *Counter = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 4));
  B.CreateCall(Ctor,
               {B.CreatePtrToInt(Counter, B.getInt64Ty()), Use->getArg(0)});
  B.CreateRet(B.CreateLoad(B.getInt32Ty(), Counter));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Symbol Name;
  Name.Name = "_ZN12_GLOBAL__N_114CleanupCounterC2El";
  Name.Addr = CtorAddress;
  Name.IsFunc = true;
  Image.Symbols.push_back(Name);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options, nullptr, &Image));
  const size_t Call = Source.find("CleanupCounter_ctor((uint64_t)");
  ASSERT_NE(Call, std::string::npos) << Source;
  EXPECT_NE(Source.substr(Call, Source.find(';', Call) - Call).find(", "),
            std::string::npos)
      << Source;
  Source += R"(
int main(void) { return count_scope(5) != 5; }
)";
  compileAndRun(Source, "-O0", {}, true);
}

TEST(LLVMCValues, ACxxRoutineSpelledAsALibraryRoutineTakesItsAddress) {
  // mingw-w64 defines an inline C++ `fprintf(FILE *, const char *, ...)`,
  // symbol `_Z7fprintfP6_iobufPKcz`, whose name reads as stdio.h's routine.
  // The unit, which includes stdio.h for puts, defines it under its address,
  // as the image's own copy of a C library routine: one `fprintf` is the
  // header's.
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::Module Module("cxx_fprintf", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Wrapper = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {B.getInt64Ty(), B.getInt64Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "_Z7fprintfP6_iobufPKcz", Module);
  rewrite_source::setOriginalVA(*Wrapper, 0x1400140C0);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Wrapper));
  B.CreateRet(B.getInt32(7));
  auto *Puts = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "puts", Module);
  auto *Text = B.CreateGlobalString("wrapped", "text", 0, &Module);
  auto *Use = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {}, false),
      llvm::GlobalValue::ExternalLinkage, "print_wrapped", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Use));
  B.CreateCall(Puts, {Text});
  B.CreateRet(B.CreateCall(Wrapper, {B.getInt64(0), B.getInt64(0)}));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Stream, Options));
  EXPECT_NE(Source.find("fprintf_1400140C0("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("uint32_t fprintf("), std::string::npos) << Source;
  Source += R"(
int main(void) { return print_wrapped() != 7; }
)";
  compileAndRun(Source, "-O0", {}, true);
}

TEST(LLVMCValues, PrefetchKeepsComputedAndSegmentedMemoryOperands) {
  if (!neverd::test::hostRunsX86())
    GTEST_SKIP() << "the prefetch instructions need an x86 host";
  llvm::LLVMContext Context;
  llvm::Module Module("prefetch_addresses", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  for (const char *Mnemonic : {"prefetcht0", "prefetcht1", "prefetcht2",
                               "prefetchnta", "prefetchw", "prefetchwt1"}) {
    for (const std::string Segment : {"", "fs", "gs"}) {
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), {B.getInt64Ty()}, false),
          llvm::GlobalValue::ExternalLinkage,
          "probe_" + std::string(Mnemonic) + Segment, Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
      llvm::Value *Address = F->getArg(0);
      if (Segment.empty()) {
        auto *Bytes = llvm::ArrayType::get(B.getInt8Ty(), 160);
        auto *Buffer = B.CreateAlloca(Bytes, nullptr, "buffer");
        Address = B.CreatePtrToInt(
            B.CreateInBoundsGEP(Bytes, Buffer,
                                {B.getInt32(0), B.getInt32(104)}),
            B.getInt64Ty());
      }
      const auto Text = std::string(Mnemonic) + " " +
                        (Segment.empty() ? "" : "%" + Segment + ":") + "($0)";
      auto *Asm =
          llvm::InlineAsm::get(F->getFunctionType(), Text, "r,~{memory}", true);
      B.CreateCall(Asm, {Address});
      B.CreateRetVoid();
    }
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
  // Only baseline read-prefetch instructions execute. The remaining hints
  // and FS/GS forms are assembled without assuming host features or bases.
  Source += R"(
int main(void) {
  probe_prefetcht0(0); probe_prefetcht1(0);
  probe_prefetcht2(0); probe_prefetchnta(0);
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
  for (const char *Segment : {"fs", "gs"})
    EXPECT_NE(Source.find(std::string("prefetchw %%") + Segment + ":(%0)"),
              std::string::npos)
        << Source;
}

// An atomic store keeps its order in C, as an atomic load does: through a
// pointer, and into a local whose address the function publishes.
TEST(LLVMCValues, AtomicStoresKeepTheirOrder) {
  llvm::LLVMContext Context;
  llvm::Module Module("atomic_stores", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(
          B.getInt32Ty(), {B.getPtrTy(), B.getPtrTy(), B.getInt32Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "publish", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  auto Store = [&](llvm::Value *Value, llvm::Value *Address,
                   llvm::AtomicOrdering Ordering) {
    auto *Instruction = B.CreateStore(Value, Address);
    Instruction->setAtomic(Ordering);
    Instruction->setAlignment(llvm::Align(4));
  };
  llvm::Value *Words = F->getArg(0);
  llvm::Value *Value = F->getArg(2);
  Store(Value, Words, llvm::AtomicOrdering::Release);
  Store(B.CreateAdd(Value, B.getInt32(1)),
        B.CreateConstInBoundsGEP1_64(B.getInt32Ty(), Words, 1),
        llvm::AtomicOrdering::SequentiallyConsistent);
  Store(B.CreateAdd(Value, B.getInt32(2)),
        B.CreateConstInBoundsGEP1_64(B.getInt32Ty(), Words, 2),
        llvm::AtomicOrdering::Monotonic);
  auto *Local = B.CreateAlloca(B.getInt32Ty(), nullptr, "local");
  B.CreateStore(Local, F->getArg(1));
  Store(B.CreateAdd(Value, B.getInt32(3)), Local,
        llvm::AtomicOrdering::Release);
  auto *Load = B.CreateLoad(B.getInt32Ty(), Local);
  Load->setAtomic(llvm::AtomicOrdering::Acquire);
  Load->setAlignment(llvm::Align(4));
  B.CreateRet(Load);
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
  EXPECT_EQ(llvm::StringRef(Source).count("__atomic_store("), 4u) << Source;
  EXPECT_EQ(llvm::StringRef(Source).count("__ATOMIC_RELEASE"), 2u) << Source;
  EXPECT_EQ(llvm::StringRef(Source).count("__ATOMIC_SEQ_CST"), 1u) << Source;
  EXPECT_EQ(llvm::StringRef(Source).count("__ATOMIC_RELAXED"), 1u) << Source;
  Source += R"(
int main(void) {
  uint32_t words[3] = {0, 0, 0};
  void *published = 0;
  if (publish(words, &published, 40) != 43)
    return 1;
  return words[0] != 40 || words[1] != 41 || words[2] != 42;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, SignedSourceParametersKeepUnsignedBounds) {
  llvm::LLVMContext Context;
  llvm::Module Module("signed_bounds", Context);
  llvm::IRBuilder<> B(Context);
  for (unsigned Width : {32u, 64u}) {
    auto *Ty = B.getIntNTy(Width);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {Ty}, false),
        llvm::GlobalValue::ExternalLinkage, "outside" + std::to_string(Width),
        Module);
    F->addParamAttr(
        0, llvm::Attribute::get(Context, neverd::LLVMSourceSignedParameter));
    auto *Index = F->getArg(0);
    Index->setName("index");
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    // cmp w0,#32; b.hs trap, before and after LLVM canonicalization.
    auto *Outside = Width == 32 ? B.CreateICmpULE(B.getInt32(32), Index)
                                : B.CreateICmpUGT(Index, B.getInt64(31));
    B.CreateRet(B.CreateZExt(Outside, B.getInt32Ty()));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
  ASSERT_NE(Source.find("outside32(int32_t "), std::string::npos) << Source;
  ASSERT_NE(Source.find("outside64(int64_t "), std::string::npos) << Source;
  Source += R"(
int main(void) {
  if (outside32(31) || outside64(31)) return 1;
  if (!outside32(32) || !outside64(32)) return 2;
  if (!outside32(-1) || !outside64(-1)) return 3;
  if (!outside32(INT32_MIN) || !outside64(INT64_MIN)) return 4;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, RoundedArithmeticWrapsBeforeLogicalRightShifts) {
  llvm::LLVMContext Context;
  llvm::Module Module("rounded_arithmetic", Context);
  llvm::IRBuilder<> B(Context);
  auto *I32 = B.getInt32Ty();
  for (unsigned Width : {9u, 17u}) {
    auto *Ty = B.getIntNTy(Width);
    for (bool Add : {true, false}) {
      const std::string Name = (Add ? "sum" : "diff") + std::to_string(Width);
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(I32, {I32, I32}, false),
          llvm::GlobalValue::ExternalLinkage, Name, Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
      auto *X = B.CreateTrunc(F->getArg(0), Ty);
      auto *Y = B.CreateTrunc(F->getArg(1), Ty);
      auto *Word = Add ? B.CreateAdd(X, Y) : B.CreateSub(X, Y);
      B.CreateRet(B.CreateZExt(B.CreateLShr(Word, 1), I32));
    }
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
  Source += R"(
int main(void) {
  for (uint32_t x = 0; x < 512; ++x)
    for (uint32_t y = 0; y < 512; ++y) {
      if (sum9(x, y) != (((x + y) & 511u) >> 1) ||
          diff9(x, y) != (((x - y) & 511u) >> 1)) return 1;
      uint32_t a = 257u * x, b = 263u * y;
      if (sum17(a, b) != (((a + b) & 131071u) >> 1) ||
          diff17(a, b) != (((a - b) & 131071u) >> 1)) return 2;
    }
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, RepeatedVolatileByteStoresStayObservable) {
  llvm::LLVMContext Context;
  llvm::Module Module("volatile_bytes", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "write_byte", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  for (unsigned Value : {0x12, 0xfe})
    B.CreateStore(B.getInt8(Value), F->getArg(0), true);
  B.CreateRetVoid();
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
  EXPECT_EQ(llvm::StringRef(Source).count("*(volatile uint8_t*)"), 2u)
      << Source;
  Source += R"(
int main(void) {
  uint8_t bytes[] = {1, 2, 3};
  write_byte(bytes + 1);
  return bytes[0] != 1 || bytes[1] != 0xfe || bytes[2] != 3;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, SegmentedPairRejectsChangedAssemblyContracts) {
  const neverd::I386SegmentPair Pair{neverd::NdMemoryAddressSpace::X86FS};
  for (unsigned Mutation = 0; Mutation != 5; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("segmented_pair", Context);
    Module.setDataLayout("e-p:32:32");
    llvm::IRBuilder<> B(Context);
    auto *Word = B.getInt32Ty();
    auto *Type = llvm::FunctionType::get(
        B.getInt64Ty(), {Word, Word, Word, B.getInt64Ty()}, false);
    auto *F = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                     "segmented_pair", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Asm = llvm::InlineAsm::get(
        Type, Mutation == 0 ? Pair.assembly() + " # changed" : Pair.assembly(),
        Mutation == 1 ? "=A,r,{cx},{bx},0,~{memory},~{flags}"
                      : Pair.Constraints,
        Mutation != 2);
    auto *Call = B.CreateCall(
        Asm, {F->getArg(0), F->getArg(1), F->getArg(2), F->getArg(3)});
    if (Mutation == 3)
      Call->setMemoryEffects(llvm::MemoryEffects::none());
    B.CreateRet(Call);
    neverd::CEmitterOptions Options;
    Options.TheArch = Mutation == 4 ? neverd::Arch::X64 : neverd::Arch::X86;
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Stream, Options),
                 std::invalid_argument);
  }
}

TEST(LLVMCValues, PrefetchRejectsChangedAssemblyContracts) {
  for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("prefetch_contract", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), {B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "prefetch_contract", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Asm = llvm::InlineAsm::get(
        F->getFunctionType(), Mutation == 0 ? "prefetchw $0" : "prefetchw ($0)",
        Mutation == 1 ? "r" : "r,~{memory}", true,
        /*isAlignStack=*/Mutation == 2,
        Mutation == 3 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
    auto *Call = B.CreateCall(Asm, {F->getArg(0)});
    if (Mutation == 4)
      Call->setMemoryEffects(llvm::MemoryEffects::none());
    B.CreateRetVoid();
    neverd::CEmitterOptions Options;
    Options.TheArch = Mutation == 5 ? neverd::Arch::X86 : neverd::Arch::X64;
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Stream, Options),
                 std::invalid_argument);
  }
}

TEST(LLVMCValues, NativeSHA256KeepsVectorInputsAndInstructionFeatures) {
  if (!llvm::sys::getHostCPUFeatures().lookup("sha"))
    GTEST_SKIP() << "SHA-256 native oracle requires the host SHA feature";
  llvm::LLVMContext Context;
  llvm::Module Module("native_sha256", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  for (const auto &[ID, Name, Arguments] :
       {std::tuple{llvm::Intrinsic::x86_sha256msg1, "message1", 2u},
        std::tuple{llvm::Intrinsic::x86_sha256msg2, "message2", 2u},
        std::tuple{llvm::Intrinsic::x86_sha256rnds2, "rounds2", 3u}}) {
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(
            B.getVoidTy(),
            {B.getPtrTy(), B.getPtrTy(), B.getPtrTy(), B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Vector = llvm::FixedVectorType::get(B.getInt32Ty(), 4);
    llvm::SmallVector<llvm::Value *> Inputs;
    for (unsigned I = 0; I < Arguments; ++I)
      Inputs.push_back(
          B.CreateAlignedLoad(Vector, F->getArg(I), llvm::Align(1)));
    B.CreateAlignedStore(B.CreateIntrinsic(ID, {}, Inputs), F->getArg(3),
                         llvm::Align(1));
    B.CreateRetVoid();
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.Format = neverd::BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  EXPECT_NE(Source.find("target(\"sha\")"), std::string::npos);
  Options.TheArch = neverd::Arch::AArch64;
  std::string Refused;
  llvm::raw_string_ostream RefusedOut(Refused);
  EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, RefusedOut, Options),
               std::runtime_error);
  Source += R"(
static uint32_t rotate(uint32_t x, unsigned n) {
  return (x >> n) | (x << (32 - n));
}

static uint32_t sigma0(uint32_t x) {
  return rotate(x, 7) ^ rotate(x, 18) ^ (x >> 3);
}
static uint32_t sigma1(uint32_t x) {
  return rotate(x, 17) ^ rotate(x, 19) ^ (x >> 10);
}
int main(void) {
  uint32_t x[4], y[4], z[4], result[4], expected[4];
  uint32_t seed = 0x781ab3e7;
  for (unsigned test = 0; test != 4096; ++test) {
    for (unsigned i = 0; i != 4; ++i) {
      seed = seed * 1664525U + 1013904223U;
      x[i] = seed;
      seed = seed * 1664525U + 1013904223U;
      y[i] = seed;
      seed = seed * 1664525U + 1013904223U;
      z[i] = seed;
    }
    message1(x, y, z, result);
    for (unsigned i = 0; i != 4; ++i)
      if (result[i] != x[i] + sigma0(i == 3 ? y[0] : x[i + 1]))
        return 1;
    expected[0] = x[0] + sigma1(y[2]);
    expected[1] = x[1] + sigma1(y[3]);
    expected[2] = x[2] + sigma1(expected[0]);
    expected[3] = x[3] + sigma1(expected[1]);
    message2(x, y, z, result);
    for (unsigned i = 0; i != 4; ++i)
      if (result[i] != expected[i])
        return 2;
    uint32_t a = y[3], b = y[2], c = x[3], d = x[2];
    uint32_t e = y[1], f = y[0], g = x[1], h = x[0];
    for (unsigned i = 0; i != 2; ++i) {
      uint32_t t1 = h + (rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)) +
                    ((e & f) ^ (~e & g)) + z[i];
      uint32_t t2 = (rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)) +
                    ((a & b) ^ (a & c) ^ (b & c));
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    rounds2(x, y, z, result);
    if (result[0] != f || result[1] != e || result[2] != b || result[3] != a)
      return 3;
  }
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, SHAFeaturesComposeWithNativeInstructionFallbacks) {
  for (bool SGX : {false, true})
    for (bool AMX : {false, true})
      for (bool REP : {false, true})
        for (bool Atomic : {false, true}) {
          SCOPED_TRACE(SGX);
          SCOPED_TRACE(AMX);
          SCOPED_TRACE(REP);
          SCOPED_TRACE(Atomic);
          llvm::LLVMContext Context;
          llvm::Module Module("mixed_native_features", Context);
          Module.setDataLayout("e-p:64:64-i64:64");
          llvm::IRBuilder<> B(Context);
          auto *F = llvm::Function::Create(
              llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false),
              llvm::GlobalValue::ExternalLinkage, "mixed_features", Module);
          B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
          if (SGX) {
            const auto ID =
                llvm::Intrinsic::lookupIntrinsicID("llvm.x86.encls");
            if (ID)
              B.CreateIntrinsic(
                  ID, {},
                  {B.getInt64(0), B.getInt64(0), B.getInt64(0), B.getInt64(0)});
            else {
              const auto P = *neverd::x86SgxAsm(neverd::Intrinsic::X86Encls,
                                                neverd::Arch::X64);
              auto *Result = llvm::StructType::get(
                  Context, {B.getInt64Ty(), B.getInt64Ty(), B.getInt16Ty()});
              auto *Type =
                  llvm::FunctionType::get(Result,
                                          {B.getInt64Ty(), B.getInt64Ty(),
                                           B.getInt64Ty(), B.getInt64Ty()},
                                          false);
              auto *Asm =
                  llvm::InlineAsm::get(Type, P.Text, P.Constraints, true);
              B.CreateCall(Asm, {B.getInt64(0), B.getInt64(0), B.getInt64(0),
                                 B.getInt64(0)});
            }
          }
          if (AMX)
            B.CreateIntrinsic(llvm::Intrinsic::x86_tilezero, {},
                              {B.getInt8(0)});
          if (REP) {
            const auto ID =
                llvm::Intrinsic::lookupIntrinsicID("llvm.x86.rep.cmps.state");
            auto *Address = B.CreatePtrToInt(F->getArg(0), B.getInt64Ty());
            if (ID)
              B.CreateIntrinsic(ID, {},
                                {Address, Address, B.getInt64(0), B.getInt8(0),
                                 B.getInt16(0x4000), B.getInt32(1),
                                 B.getInt32(64), B.getInt32(0), B.getInt32(0)});
            else {
              const auto Kind = neverd::Intrinsic::X86RepCmpsState;
              const auto Descriptor = *neverd::x86RepDescriptor(
                  Kind, neverd::Arch::X64, 1, 8, 0, false);
              const auto P =
                  *neverd::x86RepAsm(Kind, neverd::Arch::X64, Descriptor);
              auto *Result = llvm::StructType::get(
                  Context, {B.getInt64Ty(), B.getInt64Ty(), B.getInt64Ty(),
                            B.getInt64Ty()});
              auto *Type = llvm::FunctionType::get(
                  Result,
                  {B.getInt64Ty(), B.getInt64Ty(), B.getInt64Ty(),
                   B.getInt32Ty(), B.getInt64Ty()},
                  false);
              auto *Asm =
                  llvm::InlineAsm::get(Type, P.Text, P.Constraints, true);
              B.CreateCall(Asm, {Address, Address, B.getInt64(0), B.getInt32(0),
                                 B.getInt64(0x4000)});
            }
          }
          if (Atomic) {
            const auto P = *neverd::x86APXAtomicPlan(
                neverd::Intrinsic::ApxRaoAdd, 8, 64, 0);
            const auto ID = llvm::Intrinsic::lookupIntrinsicID(P.llvmName());
            auto *Address = B.CreatePtrToInt(F->getArg(0), B.getInt64Ty());
            if (ID)
              B.CreateIntrinsic(
                  ID, {},
                  {Address, B.getInt64(1), B.getInt32(64), B.getInt32(0)});
            else {
              auto *Type = llvm::FunctionType::get(
                  B.getVoidTy(), {B.getInt64Ty(), B.getInt64Ty()}, false);
              auto *Asm = llvm::InlineAsm::get(Type, P.assembly(),
                                               P.constraints(), true);
              B.CreateCall(Asm, {Address, B.getInt64(1)});
            }
          }
          auto *Vector = llvm::FixedVectorType::get(B.getInt32Ty(), 4);
          auto *Input =
              B.CreateAlignedLoad(Vector, F->getArg(0), llvm::Align(1));
          auto *Result = B.CreateIntrinsic(llvm::Intrinsic::x86_sha256msg1, {},
                                           {Input, Input});
          B.CreateAlignedStore(Result, F->getArg(0), llvm::Align(1));
          B.CreateRetVoid();
          ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
          neverd::CEmitterOptions Options;
          Options.TheArch = neverd::Arch::X64;
          Options.Format = neverd::BinaryFormat::ELF;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Output, Options));
          EXPECT_EQ(Source.find("NEVERD_X86_APX_ATOMIC") != std::string::npos,
                    Atomic);
          EXPECT_NE(
              Source.find(REP ? "target(\"sha,sahf\")" : "target(\"sha\")"),
              std::string::npos);
          if (SGX && AMX)
            EXPECT_NE(Source.find(REP ? "target(\"sha,amx-tile,sgx,sahf\")"
                                      : "target(\"sha,amx-tile,sgx\")"),
                      std::string::npos);
          // Every capability branch must retain SHA and REP comparison flags,
          // including SGX/AMX assembly fallbacks. These functions are not run.
          for (llvm::StringRef Level : {"-O0", "-O2"})
            compileAndRun(Source + "\nint main(void) { return 0; }\n", Level);
        }
}

TEST(LLVMCValues, RtmFeaturesComposeWithShaAcrossNativeAndAssemblyCalls) {
  for (const bool Native : {false, true}) {
    SCOPED_TRACE(Native);
    llvm::LLVMContext Context;
    llvm::Module Module("mixed_rtm_features", Context);
    Module.setDataLayout("e-p:64:64-i64:64");
    llvm::IRBuilder<> B(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, "mixed_rtm_features", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    if (Native) {
      B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
          &Module, llvm::Intrinsic::x86_xend));
    } else {
      const auto P =
          *neverd::x86SystemStateAsm(neverd::Intrinsic::Xend, neverd::Arch::X64,
                                     0, neverd::NdMemoryAddressSpace::Default);
      auto *Type = llvm::FunctionType::get(B.getVoidTy(), false);
      auto *Asm = llvm::InlineAsm::get(Type, P.Text, P.Constraints, true);
      B.CreateCall(Asm);
    }
    auto *Vector = llvm::FixedVectorType::get(B.getInt32Ty(), 4);
    auto *Input = B.CreateAlignedLoad(Vector, F->getArg(0), llvm::Align(1));
    auto *Result =
        B.CreateIntrinsic(llvm::Intrinsic::x86_sha256msg1, {}, {Input, Input});
    B.CreateAlignedStore(Result, F->getArg(0), llvm::Align(1));
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.Format = neverd::BinaryFormat::ELF;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Output, Options));
    EXPECT_NE(Source.find("target(\"rtm,sha\")"), std::string::npos) << Source;
    // Select the builtin branch even on a stock compiler. Compile the body,
    // but do not attempt XEND without a hardware transaction.
    Source = "#define NEVERD_X86_SYSTEM_STATE(native, ...) native\n" + Source +
             "\nint main(void) { return 0; }\n";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level);
  }
}

TEST(LLVMCValues, ByteShufflesKeepLaneBoundariesAndEveryMaskBit) {
  llvm::LLVMContext Context;
  llvm::Module Module("byte_shuffles", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  std::string Main = R"(
int main(void) {
  uint8_t input[64], mask[64], output[64];
  for (unsigned trial = 0; trial != 256; ++trial) {
    for (unsigned i = 0; i != 64; ++i) {
      input[i] = (uint8_t)(i * 37 + trial * 17);
      mask[i] = (uint8_t)(trial + i * 31);
    }
)";
  for (const auto &[Count, ID] :
       {std::pair{16u, llvm::Intrinsic::x86_ssse3_pshuf_b_128},
        std::pair{32u, llvm::Intrinsic::x86_avx2_pshuf_b},
        std::pair{64u, llvm::Intrinsic::x86_avx512_pshuf_b_512}}) {
    const std::string Name = "shuffle_" + std::to_string(Count);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(
            B.getVoidTy(), {B.getPtrTy(), B.getPtrTy(), B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Vector = llvm::FixedVectorType::get(B.getInt8Ty(), Count);
    auto *Input = B.CreateAlignedLoad(Vector, F->getArg(0), llvm::Align(1));
    auto *Mask = B.CreateAlignedLoad(Vector, F->getArg(1), llvm::Align(1));
    auto *Result = B.CreateIntrinsic(ID, {}, {Input, Mask});
    B.CreateAlignedStore(Result, F->getArg(2), llvm::Align(1));
    B.CreateRetVoid();
    Main += Name + "(input, mask, output);\n";
    Main += "for (unsigned i = 0; i != " + std::to_string(Count) + "; ++i) {\n";
    Main += R"(
      unsigned expected = (mask[i] & 128) ? 0
          : input[(i / 16) * 16 + mask[i] % 16];
      if (output[i] != expected) return 1;
    }
)";
  }
  Main += "} return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source + Main, Level, {}, true);
}

TEST(LLVMCValues, VectorTrailingZeroElementsPreserveLaneOrderAndZeroPolicy) {
  llvm::LLVMContext Context;
  llvm::Module Module("trailing_zero_elements", Context);
  Module.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  llvm::IRBuilder<> B(Context);
  std::string Main = "\nint main(void) { uint32_t values[16];\n";
  for (unsigned Count : {4u, 7u, 16u})
    for (unsigned Bits : {1u, 8u, 32u})
      for (bool ZeroPoison : {false, true}) {
        const std::string Name = "count_" + std::to_string(Count) + "_" +
                                 std::to_string(Bits) + "_" +
                                 std::to_string(ZeroPoison);
        auto *F = llvm::Function::Create(
            llvm::FunctionType::get(B.getInt32Ty(), {B.getPtrTy()}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
        auto *LaneType = B.getIntNTy(Bits);
        auto *VectorType = llvm::FixedVectorType::get(LaneType, Count);
        llvm::Value *Vector = llvm::PoisonValue::get(VectorType);
        for (unsigned I = 0; I < Count; ++I) {
          auto *Pointer =
              B.CreateGEP(B.getInt32Ty(), F->getArg(0), B.getInt32(I));
          auto *Lane = B.CreateLoad(B.getInt32Ty(), Pointer);
          Vector = B.CreateInsertElement(
              Vector, B.CreateTruncOrBitCast(Lane, LaneType), I);
        }
        B.CreateRet(B.CreateIntrinsic(llvm::Intrinsic::experimental_cttz_elts,
                                      {B.getInt32Ty(), VectorType},
                                      {Vector, B.getInt1(ZeroPoison)}));
        Main += "for (unsigned mask = " + std::to_string(ZeroPoison ? 1 : 0) +
                "; mask != " + std::to_string(1u << Count) + "; ++mask) {\n";
        Main += "unsigned expected = 0;\n";
        Main += "for (unsigned i = 0; i != " + std::to_string(Count) +
                "; ++i) values[i] = (mask & (1u << i)) ? 129 : 0;\n";
        Main += "while (expected != " + std::to_string(Count) +
                " && values[expected] == 0) ++expected;\n";
        Main += "if (" + Name + "(values) != expected) return 1; }\n";
      }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Before;
  llvm::raw_string_ostream BeforeOS(Before);
  Module.print(BeforeOS, nullptr);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, {}));
  std::string After;
  llvm::raw_string_ostream AfterOS(After);
  Module.print(AfterOS, nullptr);
  EXPECT_EQ(Before, After);
  EXPECT_EQ(Source.find("experimental_cttz"), std::string::npos);
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source + Main, Level, {}, true);
}

TEST(LLVMCValues, LateConditionalArmKeepsItsEarlierJoin) {
  // The division precondition split leaves the conditional at the end of
  // the function. Its optional work is next in layout, but its join is not.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @llvm.trap()
define i32 @choose_path(i32 %input, ptr %out) {
entry:
  %fast = icmp eq i32 %input, 0
  br i1 %fast, label %join, label %check
join:
  %v = load volatile i32, ptr %out
  ret i32 %v
check:
  %skip = icmp eq i32 %input, 1
  br i1 %skip, label %unrelated, label %gate
gate:
  %bad = icmp slt i32 %input, 0
  br i1 %bad, label %fault, label %late
work:
  store volatile i32 17, ptr %out
  br label %join
unrelated:
  ret i32 91
fault:
  call void @llvm.trap()
  unreachable
late:
  %update = icmp eq i32 %input, 2
  br i1 %update, label %work, label %join
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  EXPECT_NE(Source.find("__builtin_trap"), std::string::npos) << Source;
  Source += R"c(
int main(void) {
  int x = 7;
  if (choose_path(0, &x) != 7 || choose_path(1, &x) != 91) return 1;
  if (choose_path(3, &x) != 7 || x != 7) return 2;
  if (choose_path(2, &x) != 17 || x != 17) return 3;
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);
}

TEST(LLVMCValues, OrderedPointerComparisonsUseAllAddressBits) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define i32 @compare_words(ptr %p, ptr %q) {
  %a = icmp ugt ptr %p, inttoptr (i64 -4096 to ptr)
  %b = icmp ult ptr %p, %q
  %c = icmp sge ptr %p, %q
  %x = zext i1 %a to i32
  %y = select i1 %b, i32 2, i32 0
  %z = select i1 %c, i32 4, i32 0
  %xy = or i32 %x, %y
  %r = or i32 %xy, %z
  ret i32 %r
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"c(
int main(void) {
  const uintptr_t values[] = {0, 1, 0xffffffffULL, (uintptr_t)0x100000000ULL,
                              UINTPTR_MAX - 4095, UINTPTR_MAX - 4094, UINTPTR_MAX};
  for (unsigned i = 0; i < 7; ++i)
    for (unsigned j = 0; j < 7; ++j) {
      uintptr_t a = values[i], b = values[j];
      unsigned wanted = (a > UINTPTR_MAX - 4095) | ((a < b) << 1) |
                        (((intptr_t)a >= (intptr_t)b) << 2);
      if (compare_words((void *)a, (void *)b) != wanted) return 1;
    }
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);
}

TEST(LLVMCValues, NestedReleaseUsesTheOuterPrintedContinuation) {
  // Only the read block defines local. The cold arm is physically after
  // exit in LLVM, but printed *inside* the outer conditional in C.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @probe(i32)
define void @update(i32 %key, i32 %flags, ptr %out, i32 %enable) {
entry:
  %skip = icmp eq i32 %enable, 0
  br i1 %skip, label %exit, label %work
work:
  %hot = icmp ne i32 %flags, 0
  br i1 %hot, label %common, label %read
read:
  %local = load volatile i32, ptr %out
  %test = icmp eq i32 %key, 1
  br i1 %test, label %cold, label %check
check:
  %stop = icmp eq i32 %local, 0
  br i1 %stop, label %exit, label %common
common:
  %bits = phi i32 [ %flags, %work ], [ %local, %check ], [ %local, %cold ]
  %bit = and i32 %bits, 64
  %clear = icmp eq i32 %bit, 0
  br i1 %clear, label %exit, label %set
set:
  store volatile i32 88, ptr %out
  br label %exit
exit:
  call void @probe(i32 50)
  ret void
cold:
  call void @probe(i32 %local)
  %more = icmp ne i32 %local, 0
  br i1 %more, label %common, label %exit
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"c(
static unsigned visits;
static uint32_t observed[2];
void probe(uint32_t value) {
  if (visits == 2) __builtin_trap();
  observed[visits++] = value;
}
int main(void) {
  for (unsigned enable = 0; enable < 2; ++enable)
    for (unsigned key = 0; key < 2; ++key)
      for (unsigned flags = 0; flags < 66; flags += 32)
        for (unsigned value = 0; value < 66; value += 32) {
          uint32_t out = value;
          visits = 0;
          update(key, flags, &out, enable);
          unsigned cold = enable && !flags && key;
          if (visits != 1 + cold || observed[cold] != 50) return 1;
          if (cold && observed[0] != value) return 2;
          if (out != ((enable && ((flags ? flags : value) & 64)) ? 88 : value))
            return 3;
        }
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);
}

TEST(LLVMCValues, RejoiningConditionKeepsStoresAndOutgoingLoads) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define i32 @checked(i32 %skip, i32 %take, ptr %base) {
entry:
  %early = icmp ne i32 %skip, 0
  br i1 %early, label %join, label %check
check:
  %flag = getelementptr i32, ptr %base, i64 1
  store i32 17, ptr %flag
  %slot = getelementptr i32, ptr %base, i64 2
  %word = load i32, ptr %slot
  %late = icmp ne i32 %take, 0
  br i1 %late, label %work, label %join
join:
  ret i32 0
work:
  ret i32 %word
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"c(
int main(void) {
  uint32_t data[] = { 0, 1, 77 };
  if (checked(1, 1, data) || data[1] != 1) return 1;
  if (checked(0, 0, data) || data[1] != 17) return 2;
  data[1] = 2;
  if (checked(0, 1, data) != 77 || data[1] != 17) return 3;
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);
}

TEST(LLVMCValues, SameTargetSkipsKeepTheLastFalseEdge) {
  // Both guards branch to done. Only the first false edge falls
  // through: the second must jump back to work, not into unrelated.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define i32 @skip_pair(i32 %route, i32 %a, i32 %b, ptr %out) {
entry:
  %direct = icmp eq i32 %route, 0
  br i1 %direct, label %work, label %check
work:
  store volatile i32 17, ptr %out
  br label %done
done:
  %value = load volatile i32, ptr %out
  ret i32 %value
check:
  %other = icmp eq i32 %route, 1
  br i1 %other, label %unrelated, label %first
first:
  %left = icmp ne i32 %a, 0
  br i1 %left, label %done, label %second
second:
  %right = icmp ne i32 %b, 0
  br i1 %right, label %done, label %work
unrelated:
  store volatile i32 99, ptr %out
  ret i32 99
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"c(
int main(void) {
  for (int r = 0; r < 3; ++r)
    for (int a = 0; a < 2; ++a)
      for (int b = 0; b < 2; ++b) {
        int value = 7;
        int expect = r == 1 ? 99 : (r == 0 || !(a || b)) ? 17 : 7;
        if (skip_pair(r, a, b, &value) != expect || value != expect)
          return 1;
      }
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);
}

TEST(LLVMCValues, SameTargetBranchesGroupCompoundSkipConditions) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @taken_step()
declare void @tail_step()
declare void @skip_step()
define void @skip_when(i32 %a, i32 %b, i32 %c) {
entry:
  %masked = and i32 %a, 255
  %first = icmp eq i32 %masked, 7
  %second = icmp ult i32 %b, 11
  %both = and i1 %first, %second
  br i1 %both, label %skip, label %check
check:
  %last = icmp ult i32 %c, 13
  br i1 %last, label %skip, label %work
work:
  call void @taken_step()
  br label %tail
tail:
  call void @tail_step()
  ret void
skip:
  call void @skip_step()
  ret void
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  source_call_execution_test::checkSyntax(Source,
                                          {"-Werror=logical-op-parentheses"});
}

TEST(LLVMCValues, VmrunContextKeepsGuestRegisterOutputs) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @llvm.x86.vmrun.context(ptr, i32) convergent noduplicate
define i64 @vmrun_rcx_result(ptr %context) {
  %rcx = getelementptr i8, ptr %context, i64 40
  store i64 4660, ptr %rcx, align 8
  call void @llvm.x86.vmrun.context(ptr %context, i32 64)
  %result = load i64, ptr %rcx, align 8
  ret i64 %result
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
  Module->setDataLayout("e-p:64:64-i64:64-i128:128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  neverd::LLVMCEmitter Emitter;
  ASSERT_TRUE(Emitter.emit(*Module, OS, Options));
  if (const char *Directory =
          std::getenv("NEVERD_ISA_REGRESSION_ARTIFACT_DIR")) {
    std::error_code EC;
    llvm::raw_fd_ostream Artifact(std::string(Directory) + "/vmrun-context.c",
                                  EC);
    ASSERT_FALSE(EC);
    Artifact << Source;
  }
  EXPECT_NE(Source.find("__builtin_ia32_vmrun_context"), std::string::npos);
  EXPECT_EQ(Source.find("__asm__"), std::string::npos);
  // A controlled completion checks the C projection's data dependency. The
  // separate SVM guest fixture executes the native compiler-owned transition.
  const std::string Harness = R"c(
#include <stdint.h>
#include <stdlib.h>
static void complete_vmrun(void *context, unsigned width) {
  uint64_t *state=(uint64_t *)context;
  if (width!=64 || state[5]!=0x1234) abort();
  state[5]=0x5678;
}
#define __builtin_ia32_vmrun_context complete_vmrun
)c" + Source + R"c(
int main(void) {
  uint64_t context[18]={0};
  return vmrun_rcx_result(context)!=0x5678;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Harness, Opt);
  auto &Block = Module->getFunction("vmrun_rcx_result")->getEntryBlock();
  auto *Call = llvm::cast<llvm::CallInst>(&*std::next(Block.begin(), 2));
  EXPECT_THROW((void)neverd::renderX86VirtualizationNativeCall(
                   neverd::Arch::X86, *Call, "", false, {"context", "64"}),
               std::invalid_argument);
  Call->setArgOperand(
      1, llvm::ConstantInt::get(llvm::Type::getInt32Ty(Context), 16));
  EXPECT_THROW((void)neverd::renderX86VirtualizationNativeCall(
                   neverd::Arch::X64, *Call, "", false, {"context", "16"}),
               std::invalid_argument);
  Call->setArgOperand(
      1, llvm::ConstantInt::get(llvm::Type::getInt32Ty(Context), 64));
  Call->setMemoryEffects(llvm::MemoryEffects::readOnly());
  EXPECT_THROW((void)neverd::renderX86VirtualizationNativeCall(
                   neverd::Arch::X64, *Call, "", false, {"context", "64"}),
               std::invalid_argument);
  Call->setMemoryEffects(llvm::MemoryEffects::argMemOnly());
  EXPECT_THROW((void)neverd::renderX86VirtualizationNativeCall(
                   neverd::Arch::X64, *Call, "", false, {"context", "64"}),
               std::invalid_argument);
}

TEST(LLVMCValues, NativeVirtualizationKeepsStatusAndFailedReadPrior) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.vmread.reg"))
    GTEST_SKIP() << "requires the qualified native virtualization SDK";
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare {i64, i8} @llvm.x86.vmread.reg(i64, i64)
declare i8 @llvm.x86.vmwrite(i64, i64)
define {i64, i8} @raw_read(i64 %field, i64 %prior) {
  %result = call {i64, i8} @llvm.x86.vmread.reg(i64 %field, i64 %prior)
  ret {i64, i8} %result
}
define i8 @raw_write(i64 %field, i64 %value) {
  %result = call i8 @llvm.x86.vmwrite(i64 %field, i64 %value)
  ret i8 %result
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
  Module->setDataLayout("e-p:64:64-i64:64-i128:128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  // Controlled completion tests the projection's status conversion separately
  // from the native builtin/backend transport tests. No VMX instruction runs.
  std::string Source = R"c(
#include <stdint.h>
#define NEVERD_X86_VIRTUALIZATION(native, ...) native
#define __builtin_ia32_vmread_reg mock_read
#define __builtin_ia32_vmwrite mock_write
static unsigned char completion;
static unsigned calls, bad;
static const uint64_t field_bits = UINT64_C(0xf1e2d3c44002a5b6);
static const uint64_t value_bits = UINT64_C(0x9172536485a6b7c8);
static unsigned long long mock_read(unsigned long long field,
                                    unsigned long long prior,
                                    unsigned char *status) {
  ++calls; bad |= field != field_bits; *status = completion;
  return completion ? prior : value_bits;
}
static unsigned char mock_write(unsigned long long field,
                                unsigned long long value) {
  ++calls; bad |= field != field_bits || value != value_bits;
  return completion;
}
)c";
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  neverd::HighExpr Write;
  Write.Kind = neverd::ExprKind::Call;
  Write.IntrinsicId = neverd::Intrinsic::VmxWrite;
  Write.Type = neverd::NdType::makeInt(2);
  Write.Operands = {neverd::HighExpr::makeConst(0, 8),
                    neverd::HighExpr::makeConst(0, 8)};
  neverd::HighExpr Read;
  Read.Kind = neverd::ExprKind::Call;
  Read.IntrinsicId = neverd::Intrinsic::VmxRead;
  Read.Type = neverd::NdType::makeInt(16);
  Read.Operands = {neverd::HighExpr::makeConst(0, 8)};
  Source += "\nstatic uint16_t lifted_write(void) { return " +
            neverd::renderX86VirtualizationExpression(
                neverd::Arch::X64, Write, {"field_bits", "value_bits"}) +
            "; }\nstatic __uint128_t lifted_read(void) { return " +
            neverd::renderX86VirtualizationExpression(neverd::Arch::X64, Read,
                                                      {"field_bits"}) +
            "; }\n";
  Source += R"c(
int main(void) {
  const unsigned short flags[] = {0, 0x100, 1};
  const uint64_t prior = UINT64_C(0x18273645aabbccdd);
  for (completion = 0; completion < 3; ++completion) {
    calls = bad = 0;
    if (raw_write(field_bits, value_bits) != completion) return 1;
    __auto_type raw = raw_read(field_bits, prior);
    if (raw.field_0 != (completion ? prior : value_bits) ||
        raw.field_1 != completion) return 2;
    if (lifted_write() != flags[completion]) return 3;
    __uint128_t packed = lifted_read();
    if ((uint64_t)packed != (completion ? 0 : value_bits) ||
        (packed >> 64) != flags[completion]) return 4;
    if (calls != 4 || bad) return 5;
  }
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);

  const auto *ReadCall = llvm::cast<llvm::CallInst>(
      &Module->getFunction("raw_read")->getEntryBlock().front());
  EXPECT_THROW(
      (void)neverd::renderX86VirtualizationNativeCall(
          neverd::Arch::X86, *ReadCall, "result", true, {"field", "prior"}),
      std::invalid_argument);
  EXPECT_THROW((void)neverd::renderX86VirtualizationNativeCall(
                   neverd::Arch::X64, *ReadCall, "", true, {"field", "prior"}),
               std::invalid_argument);
  auto *WriteCall = llvm::cast<llvm::CallInst>(
      &Module->getFunction("raw_write")->getEntryBlock().front());
  for (const auto Effects :
       {llvm::MemoryEffects::none(), llvm::MemoryEffects::readOnly(),
        llvm::MemoryEffects::writeOnly()}) {
    WriteCall->setMemoryEffects(Effects);
    EXPECT_THROW(
        (void)neverd::renderX86VirtualizationNativeCall(
            neverd::Arch::X64, *WriteCall, "result", true, {"field", "value"}),
        std::invalid_argument);
  }
  WriteCall->setMemoryEffects(llvm::MemoryEffects::unknown());
  WriteCall->setDoesNotReturn();
  EXPECT_THROW(
      (void)neverd::renderX86VirtualizationNativeCall(
          neverd::Arch::X64, *WriteCall, "result", true, {"field", "value"}),
      std::invalid_argument);
}

TEST(LLVMCValues, NativeDescriptorReadKeepsExplicitPrior) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux x86-64 descriptor queries";
#endif
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.lsl.reg64"))
    GTEST_SKIP() << "requires the qualified native descriptor SDK";
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare {i64, i8} @llvm.x86.lsl.reg64(i16, i64)
declare {i64, i8} @llvm.x86.lar.reg64(i16, i64)
define {i64, i8} @limit_query(i16 %selector, i64 %prior) {
  %result = call {i64, i8} @llvm.x86.lsl.reg64(i16 %selector, i64 %prior)
  ret {i64, i8} %result
}
define {i64, i8} @rights_query(i16 %selector, i64 %prior) {
  %result = call {i64, i8} @llvm.x86.lar.reg64(i16 %selector, i64 %prior)
  ret {i64, i8} %result
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
  Module->setDataLayout("e-p:64:64-i64:64-i128:128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  // Force the assembly projection of the native tuple, including its explicit
  // prior. Compare against an independently initialized native destination.
  std::string Source =
      "#define NEVERD_X86_SYSTEM_STATE(native, ...) __VA_ARGS__\n";
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  Source += R"c(
int main(void) {
  unsigned short cs;
  __asm__ volatile("mov %%cs, %0" : "=r"(cs));
  const unsigned short selectors[] = {0, 3, cs};
  for (unsigned i = 0; i < 3; ++i) {
    unsigned long long prior = 0xabcdef0123456789ULL + i;
    unsigned long long expected = prior;
    unsigned char zf;
    __asm__ volatile("lsl %w2, %0; setz %1"
                     : "+&r"(expected), "=q"(zf) : "r"(selectors[i]) : "cc", "memory");
    __auto_type limit = limit_query(selectors[i], prior);
    if (limit.field_0 != expected || limit.field_1 != zf) return 1;
    expected = prior;
    __asm__ volatile("lar %w2, %0; setz %1"
                     : "+&r"(expected), "=q"(zf) : "r"(selectors[i]) : "cc", "memory");
    __auto_type rights = rights_query(selectors[i], prior);
    // LAR leaves bits 19:16 undefined on success; failure preserves all bits.
    unsigned long long mask = zf ? ~0xf0000ULL : ~0ULL;
    if (((rights.field_0 ^ expected) & mask) || rights.field_1 != zf) return 2;
  }
  return 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt);
}

TEST(LLVMCValues, NativeDescriptorAddressesKeepSegmentWidthAndPrior) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux x86-64 descriptor queries";
#endif
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.lar.mem16.address"))
    GTEST_SKIP() << "requires the explicit descriptor-address SDK";
  llvm::LLVMContext Context;
  llvm::Module Module("descriptor-addresses", Context);
  Module.setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
  Module.setDataLayout("e-p:64:64-i64:64-i128:128");
  std::string Checks;
  unsigned Cases = 0;
  for (const bool Limit : {false, true})
    for (const unsigned Width : {16, 32, 64})
      for (const unsigned AddressBits : {32, 64})
        for (const unsigned Segment : {0, 0x65}) {
          const std::string Op = Limit ? "lsl" : "lar";
          const auto Name = Op + std::to_string(Width) + "_" +
                            std::to_string(AddressBits) + "_" +
                            std::to_string(Segment);
          auto *Function = llvm::Function::Create(
              llvm::FunctionType::get(llvm::Type::getInt64Ty(Context),
                                      {llvm::Type::getInt64Ty(Context),
                                       llvm::Type::getInt64Ty(Context),
                                       llvm::PointerType::getUnqual(Context)},
                                      false),
              llvm::GlobalValue::ExternalLinkage, Name, Module);
          llvm::IRBuilder<> B(
              llvm::BasicBlock::Create(Context, "entry", Function));
          const auto IID = llvm::Intrinsic::lookupIntrinsicID(
              "llvm.x86." + Op + ".mem" + std::to_string(Width) + ".address");
          ASSERT_NE(IID, llvm::Intrinsic::not_intrinsic);
          auto *Callee = llvm::Intrinsic::getOrInsertDeclaration(&Module, IID);
          auto *Call = B.CreateCall(
              Callee,
              {Function->getArg(0), B.getInt32(AddressBits),
               B.getInt32(Segment),
               B.CreateZExtOrTrunc(Function->getArg(1), B.getIntNTy(Width))});
          B.CreateStore(B.CreateExtractValue(Call, 1), Function->getArg(2));
          B.CreateRet(B.CreateZExtOrTrunc(B.CreateExtractValue(Call, 0),
                                          B.getInt64Ty()));
          const auto Type = "uint" + std::to_string(Width) + "_t";
          std::string Bytes = Segment ? "0x65," : "";
          if (AddressBits == 32)
            Bytes += "0x67,";
          if (Width == 16)
            Bytes += "0x66,";
          if (Width == 64)
            Bytes += "0x48,";
          Bytes += Limit ? "0x0f,0x03,0x03" : "0x0f,0x02,0x03";
          Checks += "{ uint64_t offset = " +
                    std::string(Segment ? "0x205ULL" : "(uintptr_t)selector") +
                    (AddressBits == 32 ? " | 0x9182736400000000ULL" : "") +
                    "; " + Type + " expected = (" + Type +
                    ")prior; "
                    "uint8_t expected_zf, actual_zf;\n"
                    "__asm__ volatile(\".byte " +
                    Bytes +
                    "; setz %1\" : \"+a\"(expected), \"=qm\"(expected_zf)"
                    " : \"b\"(offset) : \"cc\", \"memory\");\n"
                    "uint64_t actual = " +
                    Name +
                    "(offset, prior, &actual_zf);\n"
                    "uint64_t mask = " +
                    std::string(!Limit && Width != 16
                                    ? "expected_zf ? ~0xf0000ULL : ~0ULL"
                                    : "~0ULL") +
                    "; if (((actual ^ expected) & mask) || "
                    "actual_zf != expected_zf) return " +
                    std::to_string(++Cases) + "; }\n";
        }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source = "#define _GNU_SOURCE\n";
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  Source += R"c(
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
int main(void) {
  uint16_t *selector = mmap(0, 4096, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
  if (selector == MAP_FAILED) return 100;
  unsigned long saved_gs = 0;
  if (syscall(SYS_arch_prctl, 0x1004, &saved_gs)) return 101;
  if (syscall(SYS_arch_prctl, 0x1001, (uintptr_t)selector - 0x205)) return 102;
  uint16_t cs;
  __asm__ volatile("mov %%cs, %0" : "=r"(cs));
  for (unsigned i = 0; i < 2; ++i) {
    *selector = i ? cs : 0;
    const uint64_t prior = 0xabcdef0123456789ULL;
)c";
  Source += Checks;
  Source += R"c(
  }
  if (syscall(SYS_arch_prctl, 0x1001, saved_gs)) return 103;
  return munmap(selector, 4096) != 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"}) {
    compileAndRun("#define NEVERD_X86_SYSTEM_STATE(native, ...) __VA_ARGS__\n" +
                      Source,
                  Opt);
    if (::testing::Test::HasFailure())
      return;
    const char *NeverC = std::getenv("NEVERD_TEST_NEVERC");
    if (NeverC && llvm::sys::fs::exists(NeverC))
      compileAndRun(Source, Opt, {}, false, false, NeverC);
  }
  RecordProperty("descriptor_address_hardware_queries_per_compiler",
                 2 * 2 * Cases);
}

TEST(LLVMCValues, TargetIndexWidthKeepsNegativeFrameOffsets) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386/x64 execution";
#else
  for (bool NativeI386 : {false, true}) {
    SCOPED_TRACE(NativeI386);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
define i32 @probe() {
  %frame = alloca [152 x i8], align 16
  %top = getelementptr i8, ptr %frame, i64 72
  %back = getelementptr i32, ptr %top, i64 -3
  store volatile i32 739, ptr %back, align 4
  %read = getelementptr i8, ptr %frame, i64 60
  %value = load volatile i32, ptr %read, align 4
  ret i32 %value
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setTargetTriple(
        llvm::Triple(NativeI386 ? "i386-linux-gnu" : "x86_64-linux-gnu"));
    Module->setDataLayout(NativeI386 ? "e-p:32:32" : "e-p:64:64");
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = NativeI386 ? neverd::Arch::X86 : neverd::Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
    Source += "\nint main(void) { return probe() != 739; }\n";
    for (const char *Opt : {"-O0", "-O2"})
      compileAndRun(Source, Opt, {}, false, NativeI386);
  }
#endif
}

TEST(LLVMCValues, X87MemoryViewsRetainBitsAndTenByteExtents) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386/x64 binary80 execution";
#else
  const char *IR = R"ir(
declare void @copy_ten(ptr, ptr)
define void @load_float_from_integer(ptr %input, ptr %output) {
  %storage = alloca i80, align 16
  call void @copy_ten(ptr %storage, ptr %input)
  %value = load x86_fp80, ptr %storage, align 1
  store x86_fp80 %value, ptr %output, align 1
  ret void
}
define void @store_float_in_integer(ptr %input, ptr %output) {
  %storage = alloca i80, align 16
  %value = load x86_fp80, ptr %input, align 1
  store x86_fp80 %value, ptr %storage, align 1
  call void @copy_ten(ptr %output, ptr %storage)
  ret void
}
define void @load_integer_from_float(ptr %input, ptr %output) {
  %storage = alloca x86_fp80, align 16
  call void @copy_ten(ptr %storage, ptr %input)
  %value = load i80, ptr %storage, align 1
  store i80 %value, ptr %output, align 1
  ret void
}
define void @store_integer_in_float(ptr %input, ptr %output) {
  %storage = alloca x86_fp80, align 16
  %value = load i80, ptr %input, align 1
  store i80 %value, ptr %storage, align 1
  call void @copy_ten(ptr %output, ptr %storage)
  ret void
}
define void @direct_mixed_view(ptr %input, ptr %output) {
  %storage = alloca i80, align 16
  %bits = load i80, ptr %input, align 1
  store i80 %bits, ptr %storage, align 1
  %value = load x86_fp80, ptr %storage, align 1
  store x86_fp80 %value, ptr %output, align 1
  ret void
}
)ir";
  for (bool NativeI386 : {false, true})
    for (bool PreserveTypes : {false, true})
      for (bool Unaligned : {false, true}) {
        SCOPED_TRACE(NativeI386);
        SCOPED_TRACE(PreserveTypes);
        SCOPED_TRACE(Unaligned);
        llvm::LLVMContext Context;
        llvm::SMDiagnostic Error;
        auto Module = llvm::parseAssemblyString(IR, Error, Context);
        ASSERT_TRUE(Module) << Error.getMessage().str();
        Module->setTargetTriple(
            llvm::Triple(NativeI386 ? "i386-linux-gnu" : "x86_64-linux-gnu"));
        Module->setDataLayout(NativeI386 ? "e-p:32:32-i128:128-f80:32"
                                         : "e-p:64:64-i128:128-f80:128");
        ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
        neverd::CEmitterOptions Options;
        Options.TheArch = NativeI386 ? neverd::Arch::X86 : neverd::Arch::X64;
        Options.PreserveLLVMFunctionTypes = PreserveTypes;
        Options.UseUnalignedPointers = Unaligned;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
        std::string Main = R"(
void copy_ten(void *destination, void *source) {
  for (unsigned i=0; i<10; ++i)
    ((unsigned char *)destination)[i] = ((unsigned char *)source)[i];
}
)";
        std::string Generated, References;
        for (auto &Function : *Module) {
          if (Function.isDeclaration())
            continue;
          const std::string Name = Function.getName().str();
          Generated += (Generated.empty() ? "" : ", ") + Name;
          References += (References.empty() ? "ref_" : ", ref_") + Name;
          Function.setName("ref_" + Name);
          Main += "extern void ref_" + Name + "(void *, void *);\n";
        }
        Main += "typedef void (*operation)(void *, void *);\n"
                "static operation generated[] = {" +
                Generated +
                "};\n"
                "static operation reference[] = {" +
                References + "};\n";
        Main += R"(
int main(void) {
  const uint64_t significands[] = {0, 0, 1, UINT64_C(0x8000000000000000),
    UINT64_C(0x8000000000000008), UINT64_C(0xffffffffffffffff)};
  const uint16_t exponents[] = {0, 0x8000, 0, 1, 0x3fff, 0x7ffe};
  unsigned char input[32], actual[32], expected[32];
  for (unsigned v=0; v<sizeof(exponents)/sizeof(exponents[0]); ++v) {
    for (unsigned i=0; i<32; ++i) input[i] = 0xa5;
    for (unsigned i=0; i<8; ++i) input[1+i] = significands[v] >> (8*i);
    input[9] = exponents[v]; input[10] = exponents[v] >> 8;
    for (unsigned f=0; f<sizeof(generated)/sizeof(generated[0]); ++f) {
      for (unsigned i=0; i<32; ++i) actual[i] = expected[i] = 0xa5;
      reference[f](input+1, expected+3);
      generated[f](input+1, actual+3);
      for (unsigned i=0; i<32; ++i)
        if (actual[i] != expected[i] ||
            actual[i] != (i>=3 && i<13 ? input[i-2] : 0xa5)) return 1;
    }
  }
  return 0;
}
)";
        std::string Reference;
        llvm::raw_string_ostream ReferenceOut(Reference);
        Module->print(ReferenceOut, nullptr);
        for (const char *Optimization : {"-O0", "-O2"}) {
          SCOPED_TRACE(Optimization);
          compileAndRun(Source + Main, Optimization, Reference,
                        /*CheckUndefinedBehavior=*/true, NativeI386);
        }
      }
#endif
}

TEST(LLVMCValues, X87FiniteConstantsKeepExtendedPrecisionAndRange) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386/x64 binary80 execution";
#else
  struct Encoding {
    uint64_t Significand;
    uint16_t SignExponent;
  };
  const Encoding Cases[] = {{0, 0},
                            {0, 0x8000},
                            {1, 0},
                            {UINT64_C(0x7fffffffffffffff), 0},
                            {UINT64_C(0x8000000000000000), 1},
                            {UINT64_C(0x8000000000000000), 0x3fff},
                            {UINT64_C(0x8000000000000001), 0x3fff},
                            {UINT64_C(0x8000000000000008), 0xbfff},
                            {UINT64_C(0x8000000000000000), 0x2000},
                            {UINT64_C(0x8000000000000000), 0x5000},
                            {UINT64_C(0xffffffffffffffff), 0x7ffe},
                            {UINT64_C(0xffffffffffffffff), 0xfffe}};
  for (bool NativeI386 : {false, true})
    for (bool PreserveTypes : {false, true}) {
      SCOPED_TRACE(NativeI386);
      SCOPED_TRACE(PreserveTypes);
      llvm::LLVMContext Context;
      llvm::Module Module("x87-finite-constants", Context);
      Module.setTargetTriple(
          llvm::Triple(NativeI386 ? "i386-linux-gnu" : "x86_64-linux-gnu"));
      Module.setDataLayout(NativeI386 ? "e-p:32:32-i128:128-f80:32"
                                      : "e-p:64:64-i128:128-f80:128");
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                  {llvm::PointerType::getUnqual(Context)},
                                  false),
          llvm::GlobalValue::ExternalLinkage, "finite_constants", Module);
      llvm::IRBuilder<> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      std::string Expected;
      unsigned Offset = 0;
      for (const auto &Value : Cases) {
        const uint64_t Words[] = {Value.Significand, Value.SignExponent};
        auto *Constant = llvm::ConstantFP::get(
            Context, llvm::APFloat(llvm::APFloat::x87DoubleExtended(),
                                   llvm::APInt(80, Words)));
        auto *Global = new llvm::GlobalVariable(
            Module, Constant->getType(), true,
            llvm::GlobalValue::PrivateLinkage, Constant,
            "finite_value_" + std::to_string(Offset));
        // Exercise literals in expressions and in static initializers.
        for (bool ReadGlobal : {false, true}) {
          llvm::Value *Stored =
              ReadGlobal ? Builder.CreateLoad(Constant->getType(), Global)
                         : static_cast<llvm::Value *>(Constant);
          auto *Address = Builder.CreateConstGEP1_64(
              Builder.getInt8Ty(), Function->getArg(0), Offset);
          Builder.CreateStore(Stored, Address)->setAlignment(llvm::Align(1));
          for (unsigned Byte = 0; Byte != 10; ++Byte) {
            const auto Bits = Byte < 8 ? Value.Significand >> (8 * Byte)
                                       : Value.SignExponent >> (8 * (Byte - 8));
            Expected +=
                (Expected.empty() ? "" : ",") + std::to_string(Bits & 0xff);
          }
          Offset += 10;
        }
      }
      Builder.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      neverd::CEmitterOptions Options;
      Options.TheArch = NativeI386 ? neverd::Arch::X86 : neverd::Arch::X64;
      Options.PreserveLLVMFunctionTypes = PreserveTypes;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
      Function->setName("reference_constants");
      std::string Reference;
      llvm::raw_string_ostream ReferenceOut(Reference);
      Module.print(ReferenceOut, nullptr);
      const std::string Main = "\nextern void reference_constants(void *);\n"
                               "static const unsigned char payload[] = {" +
                               Expected + "};\n" + R"(
int main(void) {
  unsigned char actual[sizeof(payload)+2], reference[sizeof(actual)];
  for (unsigned i=0; i<sizeof(actual); ++i) actual[i] = reference[i] = 0xa5;
  finite_constants(actual+1);
  reference_constants(reference+1);
  for (unsigned i=0; i<sizeof(actual); ++i)
    if (actual[i] != reference[i] ||
        actual[i] != (i && i<=sizeof(payload) ? payload[i-1] : 0xa5)) return 1;
  return 0;
}
)";
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(Optimization);
        compileAndRun(Source + Main, Optimization, Reference,
                      /*CheckUndefinedBehavior=*/true, NativeI386);
      }
    }
#endif
}

TEST(LLVMCValues, FreezePreservesX86RegisterAndFaultingDivide) {
  for (auto A : {neverd::Arch::X86, neverd::Arch::X64}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
declare { i32, i32 } @llvm.x86.udivrem32(i32, i32, i32) convergent noduplicate nounwind
define i32 @remainder(i32 %d) {
  %x = call i32 asm sideeffect "# x86 guest entry", "={eax},~{memory}"()
  %low = freeze i32 %x
  %pair = call { i32, i32 } @llvm.x86.udivrem32(i32 %low, i32 0, i32 %d)
  %r = extractvalue { i32, i32 } %pair, 1
  %result = freeze i32 %r
  ret i32 %result
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setDataLayout(A == neverd::Arch::X86 ? "e-p:32:32" : "e-p:64:64");
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = A;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
    EXPECT_NE(Text.find("%%eax"), std::string::npos) << Text;
    EXPECT_NE(Text.find("divl %2"), std::string::npos) << Text;
    EXPECT_NE(Text.find(".field_1"), std::string::npos) << Text;
  }
}

TEST(LLVMCValues, X86NativeDivideRejectsChangedContractsAndTargets) {
  for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("invalid-native-divide", Context);
    Module.setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getVoidTy(), false),
        llvm::GlobalValue::ExternalLinkage, "invalid_divide", Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Word = Builder.getIntNTy(Mutation == 4 ? 32 : 64);
    auto *Pair = llvm::StructType::get(Context, {Word, Word});
    llvm::SmallVector<llvm::Type *, 3> Types(3, Word);
    if (Mutation == 5)
      Types[2] = Builder.getInt16Ty();
    if (Mutation == 6)
      Types.pop_back();
    auto *Assembly = llvm::InlineAsm::get(
        llvm::FunctionType::get(Pair, Types, false),
        neverd::x86DivRemAssembly({64, true}),
        Mutation == 0   ? "={ax},={dx},{ax},{dx},r"
        : Mutation == 6 ? "={ax},={dx},{ax},{dx},~{flags}"
                        : neverd::X86DivRemAsmConstraints,
        /*hasSideEffects=*/Mutation != 1,
        /*isAlignStack=*/Mutation == 2,
        Mutation == 3 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
    llvm::SmallVector<llvm::Value *, 3> Arguments;
    for (auto *Type : Types)
      Arguments.push_back(llvm::ConstantInt::get(Type, 1));
    auto *Call = Builder.CreateCall(Assembly, Arguments);
    Builder.CreateRetVoid();
    if (Mutation < 7) {
      EXPECT_DEATH((void)neverd::classifyX86DivRemAsm(*Call),
                   "invalid native x86 divide assembly contract");
      continue;
    }
    neverd::CEmitterOptions Options;
    Options.TheArch = Mutation == 7 ? neverd::Arch::AArch64 : neverd::Arch::X86;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_DEATH((void)neverd::LLVMCEmitter().emit(Module, Out, Options),
                 "native x86 divide target/type mismatch");
  }
}

TEST(LLVMCValues, X86NativeDivideKeepsBothResultsAndDeadResultFaults) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386/x64 execution";
#else
  for (bool NativeI386 : {false, true}) {
    SCOPED_TRACE(NativeI386);
    llvm::LLVMContext Context;
    llvm::Module Module("native-divide", Context);
    Module.setTargetTriple(
        llvm::Triple(NativeI386 ? "i386-linux-gnu" : "x86_64-linux-gnu"));
    Module.setDataLayout(NativeI386 ? "e-p:32:32" : "e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    std::string Prototypes, Body;
    for (unsigned Bits : {32U, 64U}) {
      if (NativeI386 && Bits == 64)
        continue;
      auto *Word = Builder.getIntNTy(Bits);
      const uint64_t Mask = Bits == 32 ? UINT32_MAX : UINT64_MAX;
      for (bool Signed : {false, true})
        for (bool Live : {false, true}) {
          const std::string Name = "divide_" + std::to_string(Bits) + "_" +
                                   std::to_string(Signed) + "_" +
                                   std::to_string(Live);
          auto *Function = llvm::Function::Create(
              llvm::FunctionType::get(
                  Builder.getVoidTy(),
                  {Builder.getInt64Ty(), Builder.getInt64Ty(),
                   Builder.getInt64Ty(), Builder.getPtrTy()},
                  false),
              llvm::GlobalValue::ExternalLinkage, Name, Module);
          Builder.SetInsertPoint(
              llvm::BasicBlock::Create(Context, "entry", Function));
          auto *Pair = llvm::StructType::get(Context, {Word, Word});
          auto *Assembly = llvm::InlineAsm::get(
              llvm::FunctionType::get(Pair, {Word, Word, Word}, false),
              neverd::x86DivRemAssembly({Bits, Signed}),
              neverd::X86DivRemAsmConstraints, true);
          auto *Result = Builder.CreateCall(
              Assembly, {Builder.CreateZExtOrTrunc(Function->getArg(0), Word),
                         Builder.CreateZExtOrTrunc(Function->getArg(1), Word),
                         Builder.CreateZExtOrTrunc(Function->getArg(2), Word)});
          if (Live)
            for (unsigned Index : {0U, 1U}) {
              auto *Value = Builder.CreateZExtOrTrunc(
                  Builder.CreateExtractValue(Result, Index),
                  Builder.getInt64Ty());
              Builder.CreateStore(
                  Value, Builder.CreateConstGEP1_64(
                             Builder.getInt64Ty(), Function->getArg(3), Index));
            }
          Builder.CreateRetVoid();
          Prototypes += "extern void ref_" + Name +
                        "(uint64_t, uint64_t, uint64_t, void *);\n";
          Body += "{ const uint64_t mask = UINT64_C(" + std::to_string(Mask) +
                  ");\nstatic const uint64_t cases[][5] = {\n";
          Body += Signed ? "{43,0,6,7,1}, "
                           "{UINT64_MAX-42,UINT64_MAX,6,UINT64_MAX-6,UINT64_"
                           "MAX}, {43,0,UINT64_MAX-5,UINT64_MAX-6,1}\n"
                         : "{42,0,6,7,0}, {43,0,6,7,1}, {17,1,3," +
                               std::to_string(
                                   Bits == 32 ? UINT64_C(1431655771)
                                              : UINT64_C(6148914691236517211)) +
                               "ULL,0}\n";
          Body += "};\nfor (unsigned i=0; i<3; ++i) {\n"
                  "uint64_t actual[2]={71,73}, expected[2]={71,73};\n" +
                  Name + "(cases[i][0],cases[i][1],cases[i][2],actual);\nref_" +
                  Name +
                  "(cases[i][0],cases[i][1],cases[i][2],expected);\n"
                  "if (actual[0]!=expected[0] || actual[1]!=expected[1]) "
                  "return 1;\n";
          Body += Live ? "if (actual[0]!=(cases[i][3]&mask) || "
                         "actual[1]!=(cases[i][4]&mask)) return 2;\n"
                       : "if (actual[0]!=71 || actual[1]!=73) return 3;\n";
          Body += "}\n";
          if (!NativeI386) {
            for (const std::string &Operation : {Name, "ref_" + Name}) {
              Body += "if (check_fault(" + Operation + ",42,0,0)) return 4;\n";
              Body += "if (check_fault(" + Operation + ",UINT64_C(" +
                      std::to_string(Signed ? UINT64_C(1) << (Bits - 1) : 0) +
                      "),UINT64_C(" + std::to_string(Signed ? Mask : 1) +
                      "),UINT64_C(" + std::to_string(Signed ? Mask : 1) +
                      "))) return 5;\n";
            }
          }
          Body += "}\n";
        }
    }
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = NativeI386 ? neverd::Arch::X86 : neverd::Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    for (auto &Function : Module)
      Function.setName("ref_" + Function.getName());
    std::string Reference;
    llvm::raw_string_ostream ReferenceOut(Reference);
    Module.print(ReferenceOut, nullptr);
    std::string Main = Prototypes;
    if (!NativeI386)
      Main += R"(
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
static void divide_fault(int code) { _Exit(code == SIGFPE ? 0 : 99); }
static int check_fault(void (*operation)(uint64_t,uint64_t,uint64_t,void*),
                       uint64_t low, uint64_t high, uint64_t divisor) {
  pid_t child = fork();
  if (child == -1) return 1;
  if (!child) {
    if (signal(SIGFPE, divide_fault) == SIG_ERR) _Exit(2);
    uint64_t result[2];
    operation(low, high, divisor, result);
    _Exit(3);
  }
  int status;
  return waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status);
}
)";
    Main += "\nint main(void) {\n" + Body + "return 0;\n}\n";
    for (const char *Optimization : {"-O0", "-O2"}) {
      SCOPED_TRACE(Optimization);
      compileAndRun(Source + Main, Optimization, Reference,
                    /*CheckUndefinedBehavior=*/true, NativeI386);
    }
  }
#endif
}

#include "../x86/X86NativeBitTestTests.inc"
#include "../x86/X86NativeDivisionTests.inc"

TEST(LLVMCValues, NativeAssemblyKeepsOperandSnapshotsAcrossBranches) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386/x64 execution";
#else
  for (bool NativeI386 : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("native-operand-snapshot", Context);
    Module.setTargetTriple(
        llvm::Triple(NativeI386 ? "i386-linux-gnu" : "x86_64-linux-gnu"));
    Module.setDataLayout(NativeI386 ? "e-p:32:32" : "e-p:64:64-i128:128");
    llvm::IRBuilder<> Builder(Context);
    std::string Prototypes, Body;
    for (unsigned Bits : {32U, 64U}) {
      if (NativeI386 && Bits == 64)
        continue;
      auto *Word = Builder.getIntNTy(Bits);
      auto *Wide = Builder.getIntNTy(Bits * 2);
      const uint64_t Mask = Bits == 32 ? UINT32_MAX : UINT64_MAX;
      for (bool Signed : {false, true}) {
        const std::string Name =
            "snapshot_" + std::to_string(Bits) + "_" + std::to_string(Signed);
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Builder.getInt64Ty(),
                                    {Builder.getPtrTy(), Builder.getInt1Ty()},
                                    false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
        auto *Left = llvm::BasicBlock::Create(Context, "left", Function);
        auto *Right = llvm::BasicBlock::Create(Context, "right", Function);
        auto *Join = llvm::BasicBlock::Create(Context, "join", Function);
        Builder.SetInsertPoint(Entry);
        auto *Slot = Builder.CreateAlloca(Wide);
        auto *Source =
            Builder.CreateLoad(Builder.getInt64Ty(), Function->getArg(0));
        auto *Divisor = Builder.CreateZExtOrTrunc(Source, Wide);
        Builder.CreateStore(Divisor, Slot);
        // The source is overwritten after the snapshot. Re-reading guest
        // memory at the asm call would divide by zero instead of by Source.
        Builder.CreateStore(Builder.getInt64(0), Function->getArg(0));
        Builder.CreateCondBr(Function->getArg(1), Left, Right);
        for (auto *Block : {Left, Right}) {
          Builder.SetInsertPoint(Block);
          auto *Marker = Builder.CreateConstGEP1_64(Builder.getInt64Ty(),
                                                    Function->getArg(0), 1);
          Builder
              .CreateStore(Builder.getInt64(Block == Left ? 71 : 73), Marker)
              ->setVolatile(true);
          Builder.CreateBr(Join);
        }
        Builder.SetInsertPoint(Join);
        auto *Pair = llvm::StructType::get(Context, {Word, Word});
        auto *Assembly = llvm::InlineAsm::get(
            llvm::FunctionType::get(Pair, {Word, Word, Word}, false),
            neverd::x86DivRemAssembly({Bits, Signed}),
            neverd::X86DivRemAsmConstraints, true);
        auto *Result = Builder.CreateCall(
            Assembly,
            {llvm::ConstantInt::get(Word, (Signed ? uint64_t(-43) : 43) & Mask),
             llvm::ConstantInt::get(Word, Signed ? Mask : 0),
             Builder.CreateTrunc(Builder.CreateLoad(Wide, Slot), Word)});
        auto *Quotient = Builder.CreateZExtOrTrunc(
            Builder.CreateExtractValue(Result, 0), Builder.getInt64Ty());
        auto *Remainder = Builder.CreateZExtOrTrunc(
            Builder.CreateExtractValue(Result, 1), Builder.getInt64Ty());
        Builder.CreateRet(Builder.CreateXor(
            Quotient, Builder.CreateShl(Remainder, Builder.getInt64(8))));
        Prototypes += "extern uint64_t ref_" + Name + "(void*, uint8_t);\n";
        Body += "for(unsigned choose=0;choose<2;++choose) {\n"
                "uint64_t actual[2]={6,0}, expected[2]={6,0};\n"
                "uint64_t a=" +
                Name + "(actual,choose), b=ref_" + Name +
                "(expected,choose);\nif(a!=b || a!=" +
                std::to_string(((Signed ? uint64_t(-7) : 7) & Mask) ^
                               (((Signed ? UINT64_MAX : 1) & Mask) << 8)) +
                "ULL || actual[0]!=0 || expected[0]!=0 || "
                "actual[1]!=(choose?71:73) || expected[1]!=actual[1]) return "
                "1;\n}\n";
      }
    }
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = NativeI386 ? neverd::Arch::X86 : neverd::Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    for (auto &Function : Module)
      Function.setName("ref_" + Function.getName());
    std::string Reference;
    llvm::raw_string_ostream ReferenceOut(Reference);
    Module.print(ReferenceOut, nullptr);
    const std::string Main =
        Prototypes + "\nint main(void) {\n" + Body + "return 0;\n}\n";
    for (const char *Optimization : {"-O0", "-O2"})
      compileAndRun(Source + Main, Optimization, Reference,
                    /*CheckUndefinedBehavior=*/true, NativeI386);
  }
#endif
}

TEST(LLVMCValues, RepeatedParameterFieldAddressesPreserveMemoryObservations) {
  const char *IR = R"ir(
target datalayout = "e-p:64:64"
declare void @observe_field(ptr, ptr)
define i64 @field_addresses(ptr %base, ptr %alias, i1 %choose) {
entry:
  %forward_field_address = getelementptr i8, ptr %base, i64 11
  %backward_field_address = getelementptr i8, ptr %base, i64 -7
  %before = load i64, ptr %forward_field_address, align 1
  call void @observe_field(ptr %forward_field_address, ptr %alias)
  br i1 %choose, label %left, label %right
left:
  %changed = load i64, ptr %forward_field_address, align 1
  store i64 %changed, ptr %backward_field_address, align 1
  br label %join
right:
  %other = load i64, ptr %backward_field_address, align 1
  store i64 %other, ptr %forward_field_address, align 1
  br label %join
join:
  %after = load i64, ptr %forward_field_address, align 1
  %result = xor i64 %before, %after
  ret i64 %result
}
)ir";
  for (auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(IR, Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    neverd::CEmitterOptions Options;
    Options.TheArch = Arch;
    Options.PreserveLLVMFunctionTypes = true;
    Options.UseUnalignedPointers = true;
    Options.ScalarPointers =
        neverd::CEmitterOptions::ScalarPointerSpelling::AliasTypes;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
    EXPECT_EQ(Source.find("forward_field_address"), std::string::npos);
    EXPECT_EQ(Source.find("backward_field_address"), std::string::npos);
    Module->getFunction("field_addresses")->setName("reference_fields");
    std::string Reference;
    llvm::raw_string_ostream ReferenceOut(Reference);
    Module->print(ReferenceOut, nullptr);
    const std::string Main = R"(
#include <string.h>
static unsigned observations;
void observe_field(void *field, void *alias) {
  uint64_t value;
  memcpy(&value, field, 8);
  value ^= UINT64_C(0x8765432101020304);
  memcpy(alias, &value, 8);
  ++observations;
}
extern uint64_t reference_fields(void *, void *, _Bool);
int main(void) {
  unsigned char actual[96], expected[96];
  for (unsigned input = 0; input < 2048; ++input) {
    for (unsigned i = 0; i < sizeof(actual); ++i)
      actual[i] = expected[i] = (unsigned char)(input * 31 + i * 17);
    unsigned base = 16 + (input % 8);
    unsigned alias = base + ((input & 8) ? 11 : 3);
    observations = 0;
    uint64_t want = reference_fields(expected + base, expected + alias, input & 1);
    uint64_t got = field_addresses(actual + base, actual + alias, input & 1);
    if (got != want || memcmp(actual, expected, sizeof(actual)) || observations != 2)
      return 1;
  }
  return 0;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source + Main, Level, Reference, true);
  }
}

TEST(LLVMCValues, DeepForwardedBitAssemblyRetainsEveryDefinition) {
  llvm::LLVMContext Context;
  llvm::Module Module("forwarded-packed-bits", Context);
  Module.setDataLayout("e-p:64:64");
  Module.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Fn = llvm::Function::Create(llvm::FunctionType::get(I64, {I64}, false),
                                    llvm::GlobalValue::ExternalLinkage,
                                    "forwarded_bits", Module);
  llvm::IRBuilder<llvm::NoFolder> B(
      llvm::BasicBlock::Create(Context, "entry", Fn));
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 152),
                               nullptr, "frame");
  auto *Base = B.CreatePtrToInt(
      B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72)), I64, "rsp_init");
  auto *Slot = B.CreateIntToPtr(B.CreateSub(Base, B.getInt64(8)), B.getPtrTy());
  llvm::Value *Packed = B.getInt64(0);
  for (unsigned Bit = 0; Bit < 64; ++Bit) {
    auto *Value = B.CreateAnd(B.CreateLShr(Fn->getArg(0), B.getInt64(Bit)),
                              B.getInt64(1));
    auto *Shifted = B.CreateShl(Value, B.getInt64(Bit));
    auto *Selected = B.CreateSelect(B.getTrue(), Shifted, B.getInt64(0));
    Packed = B.CreateOr(Packed, Selected);
  }
  B.CreateStore(Packed, Slot);
  B.CreateRet(B.CreateLoad(I64, Slot));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  const std::string Driver = R"(
int main(void) {
  const uint64_t inputs[] = {0, 1, UINT64_MAX, UINT64_C(0x1234567887654321), UINT64_C(1) << 63};
  for (unsigned i = 0; i < 5; ++i)
    if (forwarded_bits(inputs[i]) != inputs[i]) return 1;
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Driver, Optimization, {}, true);
}

TEST(LLVMCValues, RawMemoryUpdatesPreserveWrappedResultsAndUnalignedBytes) {
  using namespace llvm;
  LLVMContext Context;
  Module Module("scalar-memory-updates", Context);
  Module.setDataLayout("e-p:64:64");
  Module.setTargetTriple(Triple(sys::getDefaultTargetTriple()));
  std::string Declarations, Checks;
  std::vector<std::pair<Function *, std::string>> Functions;
  for (unsigned Width : {8, 16, 32, 64}) {
    auto *Type = IntegerType::get(Context, Width);
    for (auto Op : {Instruction::Add, Instruction::Sub, Instruction::And,
                    Instruction::Or, Instruction::Xor}) {
      for (unsigned Kind = 0; Kind != 3; ++Kind) {
        const APInt Bits = Kind == 0   ? APInt(Width, 1)
                           : Kind == 1 ? APInt::getAllOnes(Width)
                                       : APInt::getSignMask(Width);
        for (bool Capture : {false, true}) {
          const std::string Name =
              "update_" + std::to_string(Width) + "_" + std::to_string(Op) +
              "_" + std::to_string(Kind) + "_" + std::to_string(Capture);
          auto *Function = Function::Create(
              FunctionType::get(Type::getInt64Ty(Context),
                                {PointerType::getUnqual(Context)}, false),
              GlobalValue::ExternalLinkage, Name, Module);
          Functions.emplace_back(Function, Name);
          IRBuilder<NoFolder> B(BasicBlock::Create(Context, "entry", Function));
          auto *Old =
              B.CreateAlignedLoad(Type, Function->getArg(0), Align(1), "old");
          auto *Step = ConstantInt::get(Context, Bits);
          // Commutative forms exercise both operand orders.
          Value *Next = Op != Instruction::Sub && Kind == 1
                            ? B.CreateBinOp(Op, Step, Old, "updated")
                            : B.CreateBinOp(Op, Old, Step, "updated");
          B.CreateAlignedStore(Next, Function->getArg(0), Align(1));
          B.CreateRet(Capture ? B.CreateZExtOrTrunc(Next, B.getInt64Ty())
                              : B.getInt64(85));
          Declarations += "uint64_t ref_" + Name + "(void *);\n";
          Checks += "memcpy(a + offset, &cases[n], sizeof(cases[n]));\n"
                    "memcpy(b, a, sizeof(a));\nif (" +
                    Name + "(a + offset) != ref_" + Name +
                    "(b + offset) || memcmp(a, b, sizeof(a))) return 1;\n";
        }
      }
    }
  }
  ASSERT_FALSE(verifyModule(Module, &errs()));
  std::string Original, Reference;
  raw_string_ostream OriginalOS(Original), ReferenceOS(Reference);
  Module.print(OriginalOS, nullptr);
  for (auto &[Fn, Name] : Functions)
    Fn->setName("ref_" + Name);
  Module.print(ReferenceOS, nullptr);
  for (auto &[Fn, Name] : Functions)
    Fn->setName(Name);
  const std::string Driver = "#include <string.h>\n" + Declarations + R"(
int main(void) {
  const uint64_t cases[] = {0, 1, 127, 128, 255, 65535, UINT32_MAX,
      UINT64_MAX, UINT64_C(1) << 63, UINT64_C(0x123456789abcdef0)};
  for (unsigned n = 0; n < sizeof(cases) / sizeof(cases[0]); ++n)
    for (unsigned offset = 1; offset < 4; ++offset) {
      uint8_t a[24], b[24];
      for (unsigned j = 0; j < sizeof(a); ++j) a[j] = (uint8_t)(j * 17);
      memcpy(a + offset, &cases[n], sizeof(cases[n]));
      memcpy(b, a, sizeof(a));
)" + Checks + R"(
    }
  return 0;
}
)";
  for (bool PointerSpelling : {false, true}) {
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    Options.UseUnalignedPointers = PointerSpelling;
    Options.ScalarPointers =
        neverd::CEmitterOptions::ScalarPointerSpelling::AliasTypes;
    std::string Source;
    raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    for (StringRef Op : {"+=", "-=", "&=", "|=", "^="})
      EXPECT_EQ(Source.find(Op.str()) != std::string::npos, PointerSpelling);
    std::string Unchanged;
    raw_string_ostream UnchangedOS(Unchanged);
    Module.print(UnchangedOS, nullptr);
    EXPECT_EQ(Unchanged, Original);
    for (StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source + Driver, Level, Reference, true);
  }
}

TEST(LLVMCValues, AbsoluteGuestStoresDoNotInventHostObjectBounds) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64"
define i32 @guest_store(i1 %enabled, i32 %value) {
entry:
  br i1 %enabled, label %write, label %done
write:
  store i32 %value, ptr inttoptr (i64 -140737488351232 to ptr), align 1
  br label %done
done:
  ret i32 %value
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  Module->setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  Options.UseUnalignedPointers = false;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  // The guest mapping belongs to its invocation environment. The host test
  // only executes the disabled path; its compiler must retain the write
  // without claiming the numeric address names a zero-sized host object.
  const std::string Driver = R"(
int main(void) {
  return guest_store(0, 731) != 731;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun("#pragma clang diagnostic error \"-Wfortify-source\"\n" +
                      Source + Driver,
                  Optimization, {}, true);
}

TEST(LLVMCValues, RawMemoryUpdatesRetainObserversAliasesAndOrderedAccesses) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare void @mutate(ptr)
define i64 @alias_store(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = add i64 %old, 1
  store i64 83, ptr %q, align 1
  store i64 %new, ptr %p, align 1
  ret i64 %new
}
define i64 @call_observer(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = sub i64 %old, 1
  call void @mutate(ptr %q)
  store i64 %new, ptr %p, align 1
  ret i64 %new
}
define i64 @call_before_update(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  call void @mutate(ptr %q)
  %new = add i64 %old, 1
  store i64 %new, ptr %p, align 1
  ret i64 %new
}
define i64 @store_before_update(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  store i64 47, ptr %q, align 1
  %new = add i64 %old, 1
  store i64 %new, ptr %p, align 1
  ret i64 %new
}
define i64 @read_observer(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = add i64 %old, 1
  %read = load volatile i64, ptr %q, align 8
  store i64 %new, ptr %p, align 1
  %result = xor i64 %read, %new
  ret i64 %result
}
define i64 @earlier_result(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = add i64 %old, 1
  %early = xor i64 %new, 5
  store i64 %new, ptr %p, align 1
  ret i64 %early
}
define i64 @old_snapshot(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = add i64 %old, 1
  store i64 %new, ptr %p, align 1
  %result = xor i64 %old, %new
  ret i64 %result
}
define i64 @different_address(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = add i64 %old, 1
  store i64 %new, ptr %q, align 1
  ret i64 %new
}
define i64 @volatile_update(ptr %p, ptr %q) {
  %old = load volatile i64, ptr %p, align 8
  %new = add i64 %old, 1
  store volatile i64 %new, ptr %p, align 8
  ret i64 %new
}
define i64 @atomic_update(ptr %p, ptr %q) {
  %old = load atomic i64, ptr %p seq_cst, align 8
  %new = add i64 %old, 1
  store atomic i64 %new, ptr %p seq_cst, align 8
  ret i64 %new
}
define i64 @changed_width(ptr %p, ptr %q) {
  %old = load i64, ptr %p, align 1
  %new = add i64 %old, 1
  %narrow = trunc i64 %new to i32
  store i32 %narrow, ptr %p, align 1
  ret i64 %new
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module);
  Module->setDataLayout("e-p:64:64");
  Module->setTargetTriple(Triple(sys::getDefaultTargetTriple()));
  std::string Declarations, Checks;
  std::vector<std::pair<Function *, std::string>> Functions;
  for (auto &Fn : *Module) {
    if (Fn.isDeclaration())
      continue;
    const auto Name = Fn.getName().str();
    Functions.emplace_back(&Fn, Name);
    Declarations += "uint64_t ref_" + Name + "(void *, void *);\n";
    Checks += "if (" + Name + "(a, a + other) != ref_" + Name +
              "(b, b + other) || memcmp(a, b, sizeof(a))) return 1;\n";
  }
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  Options.ScalarPointers =
      neverd::CEmitterOptions::ScalarPointerSpelling::AliasTypes;
  std::string Source;
  raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  EXPECT_EQ(Source.find(" += "), std::string::npos);
  EXPECT_EQ(Source.find(" -= "), std::string::npos);
  for (auto &[Fn, Name] : Functions)
    Fn->setName("ref_" + Name);
  std::string Reference;
  raw_string_ostream ReferenceOS(Reference);
  Module->print(ReferenceOS, nullptr);
  const std::string Driver = "#include <string.h>\n" + Declarations + R"(
void mutate(void *p) { uint64_t x = 97; memcpy(p, &x, sizeof(x)); }
int main(void) {
  for (unsigned n = 0; n < 64; ++n)
    for (unsigned other = 0; other < 2; ++other) {
      uint64_t a[3] = {UINT64_MAX - n, (uint64_t)n * 17, 0x98765432};
      uint64_t b[3]; memcpy(b, a, sizeof(a));
)" + Checks + R"(
    }
  return 0;
}
)";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source + Driver, Level, Reference, true);
}

TEST(LLVMCValues, ArrayResultsKeepBothWordsAcrossExternalCalls) {
  llvm::LLVMContext Context;
  llvm::Module Module("array-result", Context);
  Module.setDataLayout("e-p:64:64");
  Module.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  if (Module.getTargetTriple().isOSWindows() ||
      !(Module.getTargetTriple().isAArch64() ||
        Module.getTargetTriple().getArch() == llvm::Triple::x86_64))
    GTEST_SKIP()
        << "Raw array/C record ABI comparison requires AArch64 or SysV x64";
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Pair = llvm::ArrayType::get(Word, 2);
  auto *Provider = llvm::Function::Create(
      llvm::FunctionType::get(Pair, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "external_pair", Module);
  auto *Score = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "read_pair", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Score));
  auto *Result = B.CreateCall(Provider, {Score->getArg(0)}, "pair");
  B.CreateRet(B.CreateXor(B.CreateExtractValue(Result, {0}),
                          B.CreateExtractValue(Result, {1})));
  auto *Second = llvm::Function::Create(Score->getFunctionType(),
                                        llvm::GlobalValue::ExternalLinkage,
                                        "read_second", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Second));
  B.CreateRet(
      B.CreateExtractValue(B.CreateCall(Provider, {Second->getArg(0)}), {1}));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  EXPECT_EQ(Source.find("uint64_t* external_pair"), std::string::npos);
  EXPECT_NE(Source.find(".elements[1]"), std::string::npos);
  std::string FunctionSource;
  llvm::raw_string_ostream FunctionOut(FunctionSource);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, FunctionOut, Options, nullptr,
                                          nullptr, Score));
  // The provider is compiled directly from LLVM in a separate translation
  // unit. This catches a pointer-return ABI even if the C were syntactically
  // valid, and makes a repeated external call observable.
  const std::string Reference = R"(
@calls = global i64 0
define [2 x i64] @external_pair(i64 %x) {
  %n = load i64, ptr @calls
  %next = add i64 %n, 1
  store i64 %next, ptr @calls
  %hi = xor i64 %x, -9223372036854775808
  %lo = add i64 %x, 17
  %a = insertvalue [2 x i64] poison, i64 %lo, 0
  %b = insertvalue [2 x i64] %a, i64 %hi, 1
  ret [2 x i64] %b
}
)";
  const std::string Main = R"(
extern uint64_t calls;
int main(void) {
  const uint64_t values[] = {0, 1, 17, UINT64_MAX, UINT64_C(1) << 63};
  for (unsigned i = 0; i < 5; ++i) {
    uint64_t x = values[i], n = calls;
    if (read_pair(x) != ((x + 17) ^ (x ^ (UINT64_C(1) << 63)))) return 1;
    if (calls != n + 1) return 2;
  }
  return 0;
}
)";
  std::string FullMain = Main;
  const std::string CallCheck = "if (calls != n + 1) return 2;";
  FullMain.insert(FullMain.find(CallCheck) + CallCheck.size(), R"(
    if (read_second(x) != (x ^ (UINT64_C(1) << 63))) return 3;
    if (calls != n + 2) return 4;
)");
  for (llvm::StringRef Optimization : {"-O0", "-O2"}) {
    compileAndRun(Source + FullMain, Optimization, Reference);
    compileAndRun(FunctionSource + Main, Optimization, Reference);
  }
}

TEST(LLVMCValues, ArrayArgumentsAndReturnsInteroperateWithLLVMCallers) {
  llvm::LLVMContext Context;
  llvm::Module Module("array-argument", Context);
  Module.setDataLayout("e-p:64:64");
  Module.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  if (Module.getTargetTriple().isOSWindows() ||
      !(Module.getTargetTriple().isAArch64() ||
        Module.getTargetTriple().getArch() == llvm::Triple::x86_64))
    GTEST_SKIP()
        << "Raw array/C record ABI comparison requires AArch64 or SysV x64";
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Pair = llvm::ArrayType::get(Word, 2);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(Pair, {Pair, Word}, false),
      llvm::GlobalValue::ExternalLinkage, "c_pair", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Fn));
  auto *First = B.CreateExtractValue(Fn->getArg(0), {0});
  auto *Second = B.CreateExtractValue(Fn->getArg(0), {1});
  auto *A = B.CreateInsertValue(llvm::PoisonValue::get(Pair),
                                B.CreateAdd(Second, Fn->getArg(1)), {0});
  B.CreateRet(B.CreateInsertValue(A, B.CreateXor(First, Fn->getArg(1)), {1}));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  const std::string Reference = R"(
declare [2 x i64] @c_pair([2 x i64], i64)
define i64 @call_c_pair(i64 %x, i64 %y, i64 %z) {
  %a = insertvalue [2 x i64] poison, i64 %x, 0
  %b = insertvalue [2 x i64] %a, i64 %y, 1
  %r = call [2 x i64] @c_pair([2 x i64] %b, i64 %z)
  %lo = extractvalue [2 x i64] %r, 0
  %hi = extractvalue [2 x i64] %r, 1
  %v = sub i64 %lo, %hi
  ret i64 %v
}
)";
  Source += R"(
extern uint64_t call_c_pair(uint64_t, uint64_t, uint64_t);
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_MAX, UINT64_C(1) << 63};
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned j = 0; j < 4; ++j)
      for (unsigned k = 0; k < 4; ++k)
        if (call_c_pair(values[i], values[j], values[k]) !=
            (values[j] + values[k]) - (values[i] ^ values[k])) return 1;
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, Reference);
}

TEST(LLVMCValues, NestedAggregateInsertExtractSelectAndPhiHaveValueSemantics) {
  llvm::LLVMContext Context;
  llvm::Module Module("aggregate-values", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Pair = llvm::ArrayType::get(Word, 2);
  auto *Record = llvm::StructType::get(Context, {Word, Pair});
  auto *Array = llvm::ArrayType::get(Record, 2);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word, Word}, false),
      llvm::GlobalValue::ExternalLinkage, "aggregate_value", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Fn);
  auto *Yes = llvm::BasicBlock::Create(Context, "yes", Fn);
  auto *No = llvm::BasicBlock::Create(Context, "no", Fn);
  auto *Merge = llvm::BasicBlock::Create(Context, "merge", Fn);
  llvm::IRBuilder<llvm::NoFolder> B(Entry);
  auto *A = B.CreateInsertValue(llvm::Constant::getNullValue(Array),
                                Fn->getArg(0), {1, 1, 0}, "first");
  auto *C = B.CreateInsertValue(A, Fn->getArg(1), {1, 1, 1}, "second");
  auto *Flag = B.CreateICmpULT(Fn->getArg(0), Fn->getArg(1));
  B.CreateCondBr(Flag, Yes, No);
  B.SetInsertPoint(Yes);
  B.CreateBr(Merge);
  B.SetInsertPoint(No);
  B.CreateBr(Merge);
  B.SetInsertPoint(Merge);
  auto *Phi = B.CreatePHI(Array, 2, "merged");
  Phi->addIncoming(A, Yes);
  Phi->addIncoming(C, No);
  auto *Selected = B.CreateSelect(Flag, C, Phi, "selected");
  B.CreateRet(B.CreateXor(B.CreateExtractValue(Selected, {1, 1, 0}),
                          B.CreateExtractValue(Selected, {1, 1, 1})));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  Source += R"(
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_MAX, UINT64_C(1) << 63};
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned j = 0; j < 4; ++j)
      if (aggregate_value(values[i], values[j]) != (values[i] ^ values[j]))
        return 1;
  return 0;
}


)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, UnprovedArrayBoundaryABIsFailBeforeWritingSource) {
  for (unsigned Mode = 0; Mode < 11; ++Mode) {
    llvm::LLVMContext Context;
    llvm::Module Module("unsupported-array-abi", Context);
    Module.setTargetTriple(llvm::Triple(
        Mode == 0 ? "x86_64-pc-windows-msvc" : "aarch64-unknown-linux-gnu"));
    Module.setDataLayout("e-p:64:64");
    llvm::Type *Element = Mode == 1 ? llvm::Type::getInt32Ty(Context)
                                    : llvm::Type::getInt64Ty(Context);
    llvm::Type *Result = llvm::ArrayType::get(Element, Mode == 2 ? 3 : 2);
    if (Mode == 3)
      Result =
          llvm::StructType::get(Context, llvm::ArrayRef<llvm::Type *>{Result});
    if (Mode == 4)
      Module.setTargetTriple(llvm::Triple());
    if (Mode == 5)
      Module.setDataLayout("e-p:32:32");
    llvm::SmallVector<llvm::Type *> Parameters;
    if (Mode >= 7) {
      Parameters.push_back(Result);
      if (Mode == 7)
        Parameters.append(7, llvm::Type::getInt64Ty(Context));
      if (Mode == 8)
        Parameters.push_back(llvm::Type::getDoubleTy(Context));
    }
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(Result, Parameters, Mode == 9),
        llvm::GlobalValue::ExternalLinkage, "external_array", Module);
    if (Mode == 6)
      Fn->setCallingConv(llvm::CallingConv::Fast);
    if (Mode == 10)
      Fn->addParamAttr(0, llvm::Attribute::InReg);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                 std::runtime_error);
    EXPECT_TRUE(Source.empty());
  }
}

TEST(LLVMCValues, NonfiniteScalarAndAggregateConstantsPreserveTheirBits) {
  llvm::LLVMContext Context;
  llvm::Module Module("nonfinite-constants", Context);
  Module.setDataLayout("e-p:64:64");
  const uint64_t FloatBits[] = {0x7FC12345, 0xFFA54321, 0x7F800000,
                                0xFF800000, 0x80000000, 0};
  const uint64_t DoubleBits[] = {0x7FF8123456789ABCULL, 0xFFF1FEDCBA987654ULL,
                                 0x7FF0000000000000ULL, 0xFFF0000000000000ULL,
                                 0x8000000000000000ULL, 0};
  for (bool Double : {false, true}) {
    auto *Element = Double ? llvm::Type::getDoubleTy(Context)
                           : llvm::Type::getFloatTy(Context);
    const auto &Semantics =
        Double ? llvm::APFloat::IEEEdouble() : llvm::APFloat::IEEEsingle();
    llvm::SmallVector<llvm::Constant *> Values;
    for (uint64_t Bits : Double ? DoubleBits : FloatBits)
      Values.push_back(llvm::ConstantFP::get(
          Context,
          llvm::APFloat(Semantics, llvm::APInt(Double ? 64 : 32, Bits))));
    auto *Array = llvm::ArrayType::get(Element, Values.size());
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                {llvm::PointerType::getUnqual(Context)}, false),
        llvm::GlobalValue::ExternalLinkage,
        Double ? "double_bits" : "float_bits", Module);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Fn));
    B.CreateStore(llvm::ConstantArray::get(Array, Values), Fn->getArg(0));
    B.CreateRetVoid();
    auto *Scalar =
        llvm::Function::Create(llvm::FunctionType::get(Element, {}, false),
                               llvm::GlobalValue::ExternalLinkage,
                               Double ? "double_nan" : "float_nan", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Scalar));
    B.CreateRet(Values[0]);
  }
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  uint32_t f[6], fs; uint64_t d[6], ds;
  const uint32_t ef[] = {0x7FC12345, 0xFFA54321, 0x7F800000, 0xFF800000, 0x80000000, 0};
  const uint64_t ed[] = {0x7FF8123456789ABCULL, 0xFFF1FEDCBA987654ULL,
                         0x7FF0000000000000ULL, 0xFFF0000000000000ULL, 0x8000000000000000ULL, 0};
  float_bits(f); double_bits(d);
  float fv = float_nan(); double dv = double_nan();
  __builtin_memcpy(&fs, &fv, 4); __builtin_memcpy(&ds, &dv, 8);
  if (fs != ef[0] || ds != ed[0]) return 1;
  for (unsigned i = 0; i < 6; ++i) if (f[i] != ef[i] || d[i] != ed[i]) return 2;
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, HFAArrayBoundariesRequireOrdinaryAAPCS64Parameters) {
  for (unsigned Mode = 0; Mode < 9; ++Mode) {
    SCOPED_TRACE(Mode);
    llvm::LLVMContext Context;
    llvm::Module Module("hfa-array-boundary", Context);
    Module.setTargetTriple(llvm::Triple(Mode == 1 ? "x86_64-pc-windows-msvc"
                                                  : "aarch64-pc-windows-msvc"));
    Module.setDataLayout("e-p:64:64");
    auto *Float = llvm::Type::getFloatTy(Context);
    llvm::Type *HFA = llvm::ArrayType::get(Float, Mode == 2 ? 5 : 2);
    if (Mode == 3)
      HFA = llvm::ArrayType::get(HFA, 2);
    llvm::SmallVector<llvm::Type *> Params(7, Float);
    Params.push_back(HFA);
    Params.push_back(Float);
    Params.push_back(llvm::Type::getInt32Ty(Context));
    Params.push_back(HFA);
    if (Mode == 4)
      Params.push_back(
          llvm::ArrayType::get(llvm::Type::getInt64Ty(Context), 2));
    auto *Result = Mode == 5 ? HFA : Float;
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(Result, Params, Mode == 6),
        llvm::GlobalValue::ExternalLinkage, "hfa_boundary", Module);
    if (Mode == 7)
      Fn->setCallingConv(llvm::CallingConv::Fast);
    if (Mode == 8)
      Fn->addParamAttr(7, llvm::Attribute::InReg);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::AArch64;
    Options.Format = neverd::BinaryFormat::COFF;
    Options.PreserveLLVMFunctionTypes = true;
    if (Mode == 0) {
      EXPECT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
      EXPECT_FALSE(Source.empty());
    } else {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, Options),
                   std::runtime_error);
      EXPECT_TRUE(Source.empty());
    }
  }
}

TEST(LLVMCValues, DarwinVariadicArraysValidateEveryActualOperand) {
  enum class Mode {
#define LLVMC_VARIADIC_CASE(Name, Triple, Accepted) Name,
#include "LLVMCVariadicArrayFixtures.def"
  };
  const struct {
    Mode Mutation;
    const char *Triple;
    bool Accepted;
  } Cases[] = {
#define LLVMC_VARIADIC_CASE(Name, Triple, Accepted)                            \
  {Mode::Name, Triple, Accepted},
#include "LLVMCVariadicArrayFixtures.def"
  };
#define LLVMC_VARIADIC_VALUE(Type, Name, Value) constexpr Type Name = Value;
#include "LLVMCVariadicArrayFixtures.def"
  for (const auto &Case : Cases) {
    SCOPED_TRACE(static_cast<unsigned>(Case.Mutation));
    llvm::LLVMContext Context;
    llvm::Module Module(kVariadicCaller, Context);
    Module.setTargetTriple(llvm::Triple(Case.Triple));
    Module.setDataLayout(kVariadicLayout);
    auto *Void = llvm::Type::getVoidTy(Context);
    auto *Word = llvm::Type::getInt64Ty(Context);
    auto *Pointer = llvm::PointerType::getUnqual(Context);
    const bool Floating = Case.Mutation == Mode::HFATail ||
                          Case.Mutation == Mode::HFAPrefix ||
                          Case.Mutation == Mode::LargeHFA;
    llvm::Type *Array = llvm::ArrayType::get(
        Floating ? llvm::Type::getFloatTy(Context) : Word,
        Case.Mutation == Mode::LargeHFA ? kVariadicLargeHFAElements
        : Floating                      ? kVariadicHFAElements
                                        : kVariadicPairWords);
    if (Case.Mutation == Mode::NestedArray)
      Array = llvm::ArrayType::get(Array, kVariadicPairWords);
    llvm::Type *Prefix = Case.Mutation == Mode::HFAPrefix ? Array : Word;
    auto *CalleeType = llvm::FunctionType::get(Void, {Prefix}, true);
    auto *Caller = llvm::Function::Create(
        llvm::FunctionType::get(Void, {Pointer}, false),
        llvm::GlobalValue::ExternalLinkage, kVariadicCaller, Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, kVariadicEntry, Caller));
    llvm::SmallVector<llvm::Value *> Arguments{
        llvm::Constant::getNullValue(Prefix),
        llvm::Constant::getNullValue(Array)};
    if (Case.Mutation == Mode::UnpromotedFloat)
      Arguments.push_back(
          llvm::Constant::getNullValue(llvm::Type::getFloatTy(Context)));
    if (Case.Mutation == Mode::UnpromotedInteger)
      Arguments.push_back(
          llvm::Constant::getNullValue(llvm::Type::getInt8Ty(Context)));
    auto *Call = Builder.CreateCall(CalleeType, Caller->getArg(0), Arguments);
    if (Case.Mutation == Mode::FastConvention)
      Call->setCallingConv(llvm::CallingConv::Fast);
    if (Case.Mutation == Mode::InRegTail)
      Call->addParamAttr(1, llvm::Attribute::InReg);
    Builder.CreateRetVoid();
    neverd::CEmitterOptions Options;
    Options.TheArch = Case.Mutation == Mode::DarwinX64 ? neverd::Arch::X64
                                                       : neverd::Arch::AArch64;
    Options.Format = Case.Mutation == Mode::Linux ? neverd::BinaryFormat::ELF
                                                  : neverd::BinaryFormat::MachO;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (Case.Accepted) {
      EXPECT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
      EXPECT_FALSE(Source.empty());
    } else {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, Options),
                   std::runtime_error);
      EXPECT_TRUE(Source.empty());
    }
  }
}

TEST(LLVMCValues, AggregateCopiesPreserveUnalignedMemoryAndArrayStorage) {
  llvm::LLVMContext Context;
  llvm::Module Module("aggregate-memory", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Ptr = llvm::PointerType::getUnqual(Context);
  auto *Pair = llvm::ArrayType::get(Word, 2);
  auto *Global = new llvm::GlobalVariable(
      Module, Pair, false, llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantArray::get(Pair, {llvm::ConstantInt::get(Word, 5),
                                      llvm::ConstantInt::get(Word, 11)}),
      "array_storage");
  auto *Touch = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {Ptr}, false),
      llvm::GlobalValue::ExternalLinkage, "touch_words", Module);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Ptr, Ptr, Word}, false),
      llvm::GlobalValue::ExternalLinkage, "copy_aggregate", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Fn));
  auto *Local = B.CreateAlloca(Pair, nullptr, "local_array");
  auto *Input = B.CreateAlignedLoad(Pair, Fn->getArg(1), llvm::Align(1));
  auto *Updated = B.CreateInsertValue(Input, Fn->getArg(2), {1});
  B.CreateStore(Updated, Local);
  B.CreateCall(Touch, {Local});
  auto *Observed = B.CreateLoad(Pair, Local);
  B.CreateAlignedStore(Observed, Fn->getArg(0), llvm::Align(1));
  auto *Known = B.CreateLoad(Pair, Global);
  B.CreateRet(B.CreateXor(B.CreateExtractValue(Known, {1}),
                          B.CreateExtractValue(Observed, {0})));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  Source += R"(
#include <string.h>
void touch_words(void *p) {
  uint64_t x;
  memcpy(&x, p, 8); x ^= UINT64_C(0x0102030405060708); memcpy(p, &x, 8);
}
int main(void) {
  for (unsigned offset = 1; offset < 8; ++offset) {
    uint8_t src[32], dst[32], expected[32];
    memset(src, 0x73, sizeof(src)); memset(dst, 0xa5, sizeof(dst));
    memcpy(expected, dst, sizeof(dst));
    uint64_t a = UINT64_C(0xfedcba9876543210), b = UINT64_MAX - offset;
    memcpy(src + offset, &a, 8);
    uint64_t changed = a ^ UINT64_C(0x0102030405060708);
    memcpy(expected + offset, &changed, 8);
    memcpy(expected + offset + 8, &b, 8);
    if (copy_aggregate(dst + offset, src + offset, b) != (changed ^ 11)) return 1;
    if (memcmp(dst, expected, sizeof(dst))) return 2;
    uint64_t unchanged; memcpy(&unchanged, src + offset, 8);
    if (unchanged != a) return 3;
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, CompoundComparisonsPreserveConstantsAndPolarity) {
  llvm::LLVMContext Context;
  llvm::Module Module("compound-comparisons", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(Word, {Word, Word}, false);
  std::string Main = R"(
int main(void) {
  const uint64_t values[] = {0, 1, 3, 5, 7, UINT64_MAX, UINT64_MAX / 2,
                            UINT64_MAX / 2 + 1};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    for (unsigned j = 0; j < sizeof(values) / sizeof(values[0]); ++j) {
      uint64_t x = values[i], y = values[j];
)";
  for (unsigned Mode = 0; Mode != 6; ++Mode)
    for (unsigned Negated = 0; Negated != 4; ++Negated) {
      const std::string Name =
          "compare_" + std::to_string(Mode) + "_" + std::to_string(Negated);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
      auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
      auto *Yes = llvm::BasicBlock::Create(Context, "yes", Function);
      auto *No = llvm::BasicBlock::Create(Context, "no", Function);
      llvm::IRBuilder<llvm::NoFolder> B(Entry);
      llvm::Value *X = Function->getArg(0), *Y = Function->getArg(1);
      llvm::Value *Left = nullptr, *Right = nullptr;
      std::string LeftText, RightText;
      if (Mode == 0) {
        Left = B.CreateICmpEQ(X, B.getInt64(5));
        Right = B.CreateICmpEQ(B.CreateAnd(Y, B.getInt64(3)), B.getInt64(0));
        LeftText = "x == 5";
        RightText = "(y & 3) == 0";
      } else if (Mode == 1) {
        Left = B.CreateICmpULT(X, Y);
        Right = B.CreateICmpEQ(B.CreateSub(X, Y), B.getInt64(0));
        LeftText = "x < y";
        RightText = "x == y";
      } else if (Mode < 4) {
        Left = Mode == 2 ? B.CreateICmpSLT(X, B.getInt64(0))
                         : B.CreateICmpSLT(B.getInt64(0), X);
        Right = B.CreateICmpEQ(X, B.getInt64(0));
        LeftText = Mode == 2 ? "(x >> 63) != 0" : "(x >> 63) == 0 && x != 0";
        RightText = "x == 0";
      } else {
        auto *P = B.CreateICmpEQ(X, B.getInt64(0));
        auto *Q = B.CreateICmpEQ(Y, B.getInt64(0));
        auto *Flag = Mode == 4 ? B.CreateAnd(P, Q) : B.CreateXor(P, Q);
        auto *Wide = B.CreateZExt(Flag, Word);
        Left = B.CreateICmpSLT(Wide, B.getInt64(0));
        Right = B.CreateICmpEQ(Wide, B.getInt64(0));
        LeftText = "0"; // The widened Boolean is always nonnegative.
        RightText =
            Mode == 4 ? "!((x == 0) && (y == 0))" : "!((x == 0) != (y == 0))";
      }
      if (Negated & 1) {
        Left = B.CreateICmpEQ(Left, B.getFalse());
        LeftText = "!(" + LeftText + ")";
      }
      if (Negated & 2) {
        Right = B.CreateICmpEQ(Right, B.getFalse());
        RightText = "!(" + RightText + ")";
      }
      B.CreateCondBr(Mode >= 2 ? B.CreateOr(Left, Right)
                               : B.CreateAnd(Left, Right),
                     Yes, No);
      B.SetInsertPoint(Yes);
      B.CreateRet(B.getInt64(7));
      B.SetInsertPoint(No);
      B.CreateRet(B.getInt64(11));
      Main += "if (" + Name + "(x, y) != ((" + LeftText + ")" +
              (Mode >= 2 ? " || " : " && ") + "(" + RightText +
              ") ? 7 : 11)) return " + std::to_string(Mode * 4 + Negated + 1) +
              ";\n";
    }
  Main += "} return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, EscapedByteStringsPreserveAdjacentDigitsWhenExecuted) {
  std::string Bytes;
  for (unsigned Byte = 0; Byte < 256; ++Byte)
    for (char Digit : llvm::StringRef("0123456789abcdefABCDEF")) {
      Bytes += static_cast<char>(Byte);
      Bytes += Digit;
    }
  Bytes += "?"
           "?/"
           "?"
           "?=";
  std::string Source = "static const unsigned char actual[] = \"" +
                       neverd::escapeCString(Bytes) + "\";\n";
  Source += "static const unsigned char expected[] = {";
  for (unsigned char Byte : Bytes)
    Source += std::to_string(Byte) + ",";
  Source += "};\nint main(void) {\n"
            "if (sizeof(actual) != sizeof(expected) + 1) return 1;\n"
            "for (unsigned i = 0; i < sizeof(expected); ++i)\n"
            "  if (actual[i] != expected[i]) return 2;\n"
            "return actual[sizeof(expected)] != 0;\n}\n";
  compileAndRun(Source);
}

TEST(LLVMCValues, CrossBlockStoredExpressionsKeepExpansionBounded) {
  llvm::LLVMContext Context;
  llvm::Module Module("cross-block-home-expansion", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(Word, {Word}, false);
  std::string Main = R"(
int main(void) {
  const uint64_t values[] = {0, 1, 7, UINT64_MAX, UINT64_MAX / 3};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
)";
  for (bool Reverse : {false, true})
    for (bool Derived : {false, true}) {
      const std::string Name = std::string("cross_block_") +
                               (Reverse ? "reverse_" : "forward_") +
                               (Derived ? "derived" : "direct");
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
      auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
      llvm::IRBuilder<llvm::NoFolder> B(Entry);
      auto *Slot = B.CreateAlloca(Word, nullptr, "home");
      llvm::Value *Value = B.CreateAdd(Function->getArg(0), B.getInt64(0));
      for (unsigned I = 0; I < 32; ++I) {
        auto *Next = llvm::BasicBlock::Create(Context, "next", Function);
        if (Reverse)
          Next->moveAfter(Entry);
        B.CreateBr(Next);
        B.SetInsertPoint(Next);
        // Cover both a stored foreign definition and a local expression
        // whose operand has not been measured by this block's index.
        B.CreateStore(Derived ? B.CreateAdd(Value, B.getInt64(1)) : Value,
                      Slot);
        auto *Read = B.CreateLoad(Word, Slot);
        Value = B.CreateAdd(Read, Read);
      }
      B.CreateRet(Value);
      Main += "{ uint64_t expected = values[i];\n"
              "for (unsigned n = 0; n < 32; ++n) expected = (expected + " +
              std::to_string(Derived ? 1 : 0) +
              ") * UINT64_C(2);\n"
              "if (" +
              Name + "(values[i]) != expected) return 1; }\n";
    }
  Main += "} return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  ASSERT_LT(Source.size(), 65536u);
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, ACallWhoseNarrowedResultMeetsItselfRunsOnce) {
  // `call f; test eax, eax; js` narrows the result and ands it with itself.
  // The narrowed value has two uses, so the call that feeds it runs once.
  llvm::LLVMContext Context;
  llvm::Module Module("call-anded-with-itself", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Half = llvm::Type::getInt32Ty(Context);
  auto *Probe = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                       llvm::GlobalValue::ExternalLinkage,
                                       "probe", Module);
  auto *Function = llvm::Function::Create(llvm::FunctionType::get(Half, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "check", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
  auto *Yes = llvm::BasicBlock::Create(Context, "yes", Function);
  auto *No = llvm::BasicBlock::Create(Context, "no", Function);
  llvm::IRBuilder<llvm::NoFolder> B(Entry);
  auto *Status = B.CreateTrunc(B.CreateCall(Probe), Half, "status");
  B.CreateCondBr(B.CreateICmpSGE(B.CreateAnd(Status, Status), B.getInt32(0)),
                 Yes, No);
  B.SetInsertPoint(Yes);
  B.CreateRet(B.getInt32(1));
  B.SetInsertPoint(No);
  B.CreateRet(B.getInt32(0));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
static unsigned calls;
uint64_t probe(void) { return ++calls == 1 ? 5 : 0x80000000u; }
int main(void) { return check() == 1 && calls == 1 ? 0 : 1; }
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, MutableHomesKeepBranchValuesAndEarlierReads) {
  llvm::LLVMContext Context;
  llvm::Module Module("mutable-home-joins", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(Word, {Word, Word}, false);
  for (bool Reverse : {false, true}) {
    const auto Name = Reverse ? "join_reverse" : "join_forward";
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Left = llvm::BasicBlock::Create(Context, "left", Function);
    auto *Join = llvm::BasicBlock::Create(Context, "join", Function);
    auto *Right = llvm::BasicBlock::Create(Context, "right", Function);
    if (Reverse)
      Right->moveBefore(Left);
    llvm::IRBuilder<llvm::NoFolder> B(Entry);
    auto *Slot = B.CreateAlloca(Word, nullptr, "home");
    B.CreateStore(Function->getArg(0), Slot);
    auto *Saved = B.CreateLoad(Word, Slot, "before_branch");
    B.CreateCondBr(B.CreateICmpNE(Function->getArg(1), B.getInt64(0)), Left,
                   Right);
    B.SetInsertPoint(Left);
    B.CreateStore(B.getInt64(9), Slot);
    B.CreateBr(Join);
    B.SetInsertPoint(Right);
    B.CreateStore(B.CreateAdd(Saved, B.getInt64(1)), Slot);
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    auto *Selected = B.CreateLoad(Word, Slot, "selected");
    B.CreateStore(B.getInt64(99), Slot);
    B.CreateRet(B.CreateAdd(Selected, Saved));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  const uint64_t values[] = {0, 1, 7, 99, UINT64_MAX, UINT64_MAX - 8};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    for (unsigned branch = 0; branch < 2; ++branch) {
      uint64_t value = values[i];
      uint64_t expected = value + (branch ? 9 : value + 1);
      if (join_forward(value, branch) != expected) return 1;
      if (join_reverse(value, branch) != expected) return 2;
    }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, PartialAccessAtTheBaseOfAScalarKeepsTheOtherBytes) {
  llvm::LLVMContext Context;
  llvm::Module Module("partial-home", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Half = llvm::Type::getInt32Ty(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word, Half, Word}, false),
      llvm::GlobalValue::ExternalLinkage, "partial_home", Module);
  llvm::IRBuilder<llvm::NoFolder> B(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Slot = B.CreateAlloca(Word, nullptr, "home");
  auto *Other = B.CreateAlloca(Word, nullptr, "other");
  B.CreateStore(Function->getArg(0), Slot);
  auto *Choice = B.CreateSelect(
      B.CreateICmpNE(Function->getArg(2), B.getInt64(0)), Slot, Other);
  B.CreateStore(Function->getArg(2), Choice);
  B.CreateStore(Function->getArg(1), Slot);
  B.CreateRet(B.CreateLoad(Word, Slot));

  auto *Read = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "partial_read", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Read));
  auto *Storage = B.CreateAlloca(Word, nullptr, "storage");
  B.CreateStore(Read->getArg(0), Storage);
  auto *Base = B.CreateGEP(B.getInt8Ty(), Storage, B.getInt64(0));
  B.CreateRet(B.CreateZExt(B.CreateLoad(Half, Base), Word));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  uint64_t first = UINT64_C(0x76543210fedcba98);
  uint64_t second = UINT64_C(0xcba9876543211234);
  uint32_t prefix;
  __builtin_memcpy(&prefix, &first, sizeof(prefix));
  if (partial_read(first) != prefix) return 1;
  for (unsigned i = 0; i < 256; ++i) {
    uint32_t replacement = UINT32_C(0x89abcd00) | i;
    uint64_t alias = i & 1 ? second : 0;
    uint64_t expected = alias ? alias : first;
    __builtin_memcpy(&expected, &replacement, sizeof(replacement));
    if (partial_home(first, replacement, alias) != expected) return 2;
  }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, PartialAliasStoresCannotForwardAWholeSlotLoad) {
  llvm::LLVMContext Context;
  llvm::Module Module("mutable-home-partial-alias", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "partial_alias", Module);
  llvm::IRBuilder<llvm::NoFolder> B(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Slot = B.CreateAlloca(Word, nullptr, "home");
  B.CreateStore(Function->getArg(0), Slot);
  auto *Before = B.CreateLoad(Word, Slot, "before");
  auto *Byte = B.CreateGEP(B.getInt8Ty(), Slot, B.getInt64(1));
  B.CreateStore(B.getInt8(0x5a), Byte)->setAlignment(llvm::Align(1));
  auto *After = B.CreateLoad(Word, Slot, "after");
  B.CreateRet(B.CreateXor(Before, After));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  for (unsigned byte = 0; byte < 256; ++byte) {
    uint64_t input = UINT64_C(0x123456789abc00ef) | ((uint64_t)byte << 8);
    uint64_t changed = input;
    ((unsigned char *)&changed)[1] = 0x5a;
    if (partial_alias(input) != (input ^ changed)) return 1;
  }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, SelfStoredAddressPreventsLocalLoadForwarding) {
  llvm::LLVMContext Context;
  llvm::Module Module("self-stored-address", Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Pointer, {}, false),
      llvm::GlobalValue::ExternalLinkage, "self_alias", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Slot = B.CreateAlloca(Pointer, nullptr, "home");
  B.CreateStore(Slot, Slot);
  auto *Alias = B.CreateLoad(Pointer, Slot);
  B.CreateStore(llvm::ConstantPointerNull::get(Pointer), Alias);
  B.CreateRet(B.CreateLoad(Pointer, Slot));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + "\nint main(void) { return self_alias() != 0; }\n",
                  Optimization);
}

TEST(LLVMCValues, IntegerAddressStoresPreservePointerBits) {
  llvm::LLVMContext Context;
  llvm::Module Module("integer-address-stores", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Signature = llvm::FunctionType::get(Word, {Word, Pointer}, false);
  std::string Main = R"(
int main(void) {
  _Alignas(8) uint32_t slot32;
  uint64_t slot64;
  const uint64_t values[] = {0, 1, UINT64_C(0x123456789abcdef0), UINT64_MAX};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
)";
  for (unsigned Width : {32u, 64u}) {
    auto *Integer = llvm::Type::getIntNTy(Context, Width);
    for (unsigned Alignment : {1u, 8u}) {
      const std::string Name = "address_store_" + std::to_string(Width) + "_" +
                               std::to_string(Alignment);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
      llvm::IRBuilder<llvm::NoFolder> B(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 64));
      Frame->setAlignment(llvm::Align(16));
      auto *Data = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(32));
      // Cover both aligned external storage and an unaligned byte backing;
      // neither proves a C effective type for these pointer-bit stores.
      llvm::Value *Slot =
          Alignment == 8 ? static_cast<llvm::Value *>(Function->getArg(1))
                         : B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(3));
      B.CreateStore(Function->getArg(0), Data)->setAlignment(llvm::Align(8));
      auto *Address = B.CreatePtrToInt(Data, Integer);
      B.CreateStore(Address, Slot)->setAlignment(llvm::Align(Alignment));
      auto *Bits = B.CreateLoad(Integer, Slot);
      Bits->setAlignment(llvm::Align(Alignment));
      if (Width == 64) {
        auto *Value = B.CreateLoad(Word, B.CreateIntToPtr(Bits, Pointer));
        Value->setAlignment(llvm::Align(8));
        B.CreateRet(Value);
      } else {
        B.CreateRet(B.CreateSelect(B.CreateICmpEQ(Bits, Address),
                                   Function->getArg(0),
                                   B.CreateNot(Function->getArg(0))));
      }
      Main += "if (" + Name + "(values[i], &slot" + std::to_string(Width) +
              ") != values[i]) return 1;\n";
    }
  }
  Main += "} return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, ByteBackingArraysRetainExplicitAlignment) {
  llvm::LLVMContext Context;
  llvm::Module Module("aligned-byte-backing", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(Word, {}, false);
  std::string Main = "int main(void) {\n";
  for (unsigned Alignment : {16u, 64u, 4096u}) {
    const std::string Name = "aligned_bytes_" + std::to_string(Alignment);
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    llvm::IRBuilder<llvm::NoFolder> B(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 33));
    Frame->setAlignment(llvm::Align(Alignment));
    B.CreateRet(
        B.CreateAnd(B.CreatePtrToInt(Frame, Word), B.getInt64(Alignment - 1)));
    Main += "if (" + Name + "() != 0) return 1;\n";
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, WideIntegerAddressStoresRetainExtendedBits) {
  llvm::LLVMContext Context;
  llvm::Module Module("wide-integer-address-stores", Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Signature = llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                            {Pointer, Pointer}, false);
  for (unsigned Alignment : {1u, 16u}) {
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage,
        "wide_address_" + std::to_string(Alignment), Module);
    llvm::IRBuilder<llvm::NoFolder> B(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Low = B.CreatePtrToInt(Function->getArg(0), B.getInt32Ty());
    auto *Extended = B.CreateSExt(Low, B.getInt128Ty());
    B.CreateStore(Extended, Function->getArg(1))
        ->setAlignment(llvm::Align(Alignment));
    B.CreateRetVoid();
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  const uintptr_t values[] = {0, 1, UINT32_C(0x7fffffff),
                              UINT32_C(0x80000000), UINT32_MAX};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
    _Alignas(16) __uint128_t aligned = 0;
    unsigned char storage[17];
    __uint128_t copied = 0;
    wide_address_16((void *)values[i], &aligned);
    wide_address_1((void *)values[i], storage + 1);
    __builtin_memcpy(&copied, storage + 1, sizeof(copied));
    const uint64_t high = values[i] & UINT32_C(0x80000000) ? UINT64_MAX : 0;
    const uint64_t low = high ? (uint64_t)values[i] | UINT64_C(0xffffffff00000000)
                              : (uint64_t)values[i];
    if ((uint64_t)(aligned >> 64) != high || (uint64_t)aligned != low) return 1;
    if ((uint64_t)(copied >> 64) != high || (uint64_t)copied != low) return 2;
  }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, ByteBackingArraysPreserveBaseAndPartialAccesses) {
  llvm::LLVMContext Context;
  llvm::Module Module("byte-backing-accesses", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "byte_backing", Module);
  llvm::IRBuilder<llvm::NoFolder> B(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 16));
  Frame->setAlignment(llvm::Align(8));
  B.CreateStore(Function->getArg(0), Frame)->setAlignment(llvm::Align(8));
  auto *Before = B.CreateLoad(Word, Frame);
  Before->setAlignment(llvm::Align(8));
  auto *Byte = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(3));
  B.CreateStore(B.getInt8(0x5a), Byte)->setAlignment(llvm::Align(1));
  auto *After = B.CreateLoad(Word, Frame);
  After->setAlignment(llvm::Align(8));
  B.CreateRet(B.CreateXor(Before, After));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  for (unsigned byte = 0; byte < 256; ++byte) {
    uint64_t input = UINT64_C(0x1234567800abcdef) | ((uint64_t)byte << 24);
    uint64_t changed = input;
    ((unsigned char *)&changed)[3] = 0x5a;
    if (byte_backing(input) != (input ^ changed)) return 1;
  }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, ScalarBitCountsNormalizeConstantsAndDynamicInputs) {
  llvm::LLVMContext Context;
  llvm::Module Module("bit-count-widths", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(Word, {Word}, false);
  std::string Main = "int main(void) {\n";
  for (unsigned Width : {1u, 8u, 16u, 24u, 32u, 40u, 48u, 56u, 64u}) {
    auto *Type = llvm::Type::getIntNTy(Context, Width);
    for (auto ID : {llvm::Intrinsic::ctpop, llvm::Intrinsic::ctlz,
                    llvm::Intrinsic::cttz}) {
      for (bool Constant : {false, true}) {
        const std::string Name = "count_" + std::to_string(ID) + "_" +
                                 std::to_string(Width) +
                                 (Constant ? "_c" : "_v");
        auto *Function = llvm::Function::Create(
            Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
        llvm::IRBuilder<> B(
            llvm::BasicBlock::Create(Context, "entry", Function));
        llvm::Value *Input =
            Constant ? llvm::ConstantInt::getAllOnesValue(Type)
                     : B.CreateTruncOrBitCast(Function->getArg(0), Type);
        auto *Intrinsic =
            llvm::Intrinsic::getOrInsertDeclaration(&Module, ID, {Type});
        llvm::SmallVector<llvm::Value *, 2> Args{Input};
        if (ID != llvm::Intrinsic::ctpop)
          Args.push_back(B.getFalse());
        B.CreateRet(B.CreateZExtOrTrunc(B.CreateCall(Intrinsic, Args), Word));
        Main += "{ const unsigned bits = " + std::to_string(Width) + ";\n";
        Main += "uint64_t mask = UINT64_MAX >> (64 - bits);\n";
        Main += "for (unsigned i = 0; i <= bits + 1; ++i) {\n";
        Main += "uint64_t input = i == bits + 1 ? UINT64_MAX : i == bits ? 0 : "
                "UINT64_C(1) << i;\n";
        Main += Constant ? "uint64_t value = mask;\n"
                         : "uint64_t value = input & mask;\n";
        Main += "unsigned expected = 0;\n";
        if (ID == llvm::Intrinsic::ctpop)
          Main += "for (; value; value >>= 1) expected += value & 1;\n";
        else if (ID == llvm::Intrinsic::ctlz)
          Main += "while (expected < bits && !(value & (UINT64_C(1) << (bits - "
                  "expected - 1)))) ++expected;\n";
        else
          Main += "while (expected < bits && !(value & (UINT64_C(1) << "
                  "expected))) ++expected;\n";
        Main += "if (" + Name + "(input) != expected) return 1;\n} }\n";
      }
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, WideIntegerConstantsRetainBothHalvesWhenExecuted) {
  llvm::LLVMContext Context;
  llvm::Module Module("wide-constants", Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Signature = llvm::FunctionType::get(
      llvm::Type::getVoidTy(Context),
      {llvm::Type::getInt1Ty(Context), Pointer, Pointer}, false);
  std::string Main = "int main(void) { __uint128_t actual, copy;\n";
  unsigned Index = 0;
  for (unsigned Width : {65u, 96u, 128u}) {
    for (uint64_t High :
         {uint64_t(0), uint64_t(1), uint64_t(1) << 63, ~uint64_t(0)}) {
      llvm::APInt Value(128, High);
      Value = ((Value << 64) | llvm::APInt(128, 0xfedcba9876543210ULL))
                  .trunc(Width);
      std::string Name = "constant" + std::to_string(Index++);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
      llvm::IRBuilder<> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      // Keep a nonstandard-width local value live without changing the width
      // of a memory access: both observable stores are exactly 128 bits.
      auto *Chosen = Builder.CreateSelect(
          Function->getArg(0), llvm::ConstantInt::get(Context, Value),
          llvm::ConstantInt::get(Context, llvm::APInt(Width, 0)), "chosen");
      for (unsigned Argument : {1u, 2u})
        Builder.CreateStore(
            Builder.CreateZExtOrTrunc(Chosen, Builder.getInt128Ty()),
            Function->getArg(Argument));
      Builder.CreateRetVoid();
      auto Extended = Value.zextOrTrunc(128);
      Main += "actual = copy = 0; " + Name + "(1, &actual, &copy);\n";
      Main += "if ((uint64_t)actual != " +
              std::to_string(Extended.extractBitsAsZExtValue(64, 0)) +
              "ULL || (uint64_t)(actual >> 64) != " +
              std::to_string(Extended.extractBitsAsZExtValue(64, 64)) +
              "ULL || actual != copy) return " + std::to_string(Index) + ";\n";
      Main += Name + "(0, &actual, &copy);\n";
      Main += "if (actual || copy) return 100;\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(Source + Main);
}

TEST(LLVMCValues, I386WideCarriersRetainWrappingShiftsAndSignedComparison) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
  llvm::LLVMContext Context;
  llvm::Module Module("i386-wide-carriers", Context);
  Module.setTargetTriple(llvm::Triple("i386-unknown-linux-gnu"));
  Module.setDataLayout("e-p:32:32-i64:64-n8:16:32-S128");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  auto *Signature = llvm::FunctionType::get(
      B.getInt64Ty(),
      {B.getInt64Ty(), B.getInt64Ty(), B.getInt32Ty(), B.getPtrTy()}, false);
  std::string Main = "int main(void) { uint32_t negative;\n";
  for (const unsigned Width : {65u, 96u, 128u}) {
    auto *Wide = B.getIntNTy(Width);
    const std::string Name = "wide" + std::to_string(Width);
    auto *F = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Value = B.CreateOr(B.CreateZExt(F->getArg(0), Wide),
                             B.CreateShl(B.CreateZExt(F->getArg(1), Wide),
                                         llvm::ConstantInt::get(Wide, 64)));
    Value = B.CreateAdd(Value, llvm::ConstantInt::get(Wide, 7));
    B.CreateStore(
        B.CreateZExt(B.CreateICmpSLT(Value, llvm::ConstantInt::get(Wide, 0)),
                     B.getInt32Ty()),
        F->getArg(3));
    B.CreateRet(B.CreateTrunc(
        B.CreateAShr(Value, B.CreateZExt(F->getArg(2), Wide)), B.getInt64Ty()));
    for (const uint64_t Low : {uint64_t(0), uint64_t(0xfffffffffffffff9ULL)})
      for (const uint64_t High :
           {uint64_t(0), uint64_t(1) << (Width - 65), ~uint64_t(0)})
        for (const unsigned Shift : {0u, 1u, 31u, 63u, 64u, Width - 1}) {
          const llvm::APInt Packed =
              llvm::APInt(Width, Low) | (llvm::APInt(Width, High) << 64);
          const llvm::APInt Sum = Packed + 7;
          const auto Expected = Sum.ashr(Shift).trunc(64).getZExtValue();
          Main += "negative = 99; if (" + Name + "(" + std::to_string(Low) +
                  "ULL, " + std::to_string(High) + "ULL, " +
                  std::to_string(Shift) +
                  ", &negative) != " + std::to_string(Expected) +
                  "ULL || negative != " + (Sum.isNegative() ? "1" : "0") +
                  ") return 1;\n";
        }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X86;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  for (const char *Optimization : {"-O0", "-O2"})
    ASSERT_NO_FATAL_FAILURE(
        compileAndRun(Source + Main, Optimization, {}, true, true));
#else
  GTEST_SKIP() << "32-bit scalar C execution requires Linux i386 support";
#endif
}

TEST(LLVMCValues, FoldedIntegerViewsAndArithmeticKeepTheirWidths) {
  llvm::LLVMContext Context;
  llvm::Module Module("folded-integer-widths", Context);
  auto *Signature =
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                              {llvm::PointerType::getUnqual(Context)}, false);
  std::string Main = "int main(void) { __uint128_t actual;\n";
  enum class Case {
    ZeroExtend,
    SignExtend,
    Truncate,
    Add,
    Subtract,
    SignedAdd
  };
  unsigned Index = 0;
  for (unsigned Width : {8u, 16u, 32u, 64u}) {
    for (Case Kind : {Case::ZeroExtend, Case::SignExtend, Case::Truncate,
                      Case::Add, Case::Subtract, Case::SignedAdd}) {
      const std::string Name = "folded" + std::to_string(Index++);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
      // Keep the casts and arithmetic as instructions so the C emitter owns
      // their folding; IRBuilder's normal constant folder would hide a bug.
      llvm::IRBuilder<llvm::NoFolder> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Type = Builder.getIntNTy(Width);
      const llvm::APInt Ones = llvm::APInt::getAllOnes(Width);
      auto Constant = [&](const llvm::APInt &Bits) {
        return llvm::ConstantInt::get(Context, Bits);
      };
      llvm::Value *Value = nullptr;
      llvm::APInt Expected(Width, 0);
      bool Signed = false;
      switch (Kind) {
      case Case::ZeroExtend:
        Value = Constant(Ones);
        Expected = Ones;
        break;
      case Case::SignExtend:
        Expected = llvm::APInt::getSignedMinValue(Width);
        Value = Constant(Expected);
        Signed = true;
        break;
      case Case::Truncate: {
        const llvm::APInt Wide(128,
                               {0x1234567812345600ULL, 0xfedcba9876543210ULL});
        Value = Builder.CreateTrunc(Constant(Wide), Type, "narrowed");
        Expected = Wide.trunc(Width);
        break;
      }
      case Case::Add:
        Value = Builder.CreateAdd(
            Constant(Ones), Constant(llvm::APInt(Width, 1)), "wrapped_add");
        break;
      case Case::Subtract:
        Value = Builder.CreateSub(Constant(llvm::APInt(Width, 0)),
                                  Constant(llvm::APInt(Width, 1)),
                                  "wrapped_subtract");
        Expected = Ones;
        break;
      case Case::SignedAdd:
        Value = Builder.CreateAdd(
            Constant(llvm::APInt::getSignedMaxValue(Width)),
            Constant(llvm::APInt(Width, 1)), "signed_boundary");
        Expected = llvm::APInt::getSignedMinValue(Width);
        Signed = true;
        break;
      }
      Value = Signed ? Builder.CreateSExtOrTrunc(Value, Builder.getInt64Ty())
                     : Builder.CreateZExtOrTrunc(Value, Builder.getInt64Ty());
      Value = Signed ? Builder.CreateSExt(Value, Builder.getInt128Ty())
                     : Builder.CreateZExt(Value, Builder.getInt128Ty());
      Builder.CreateStore(Value, Function->getArg(0));
      Builder.CreateRetVoid();
      Expected = Signed ? Expected.sext(128) : Expected.zext(128);
      Main += Name + "(&actual);\n";
      Main += "if ((uint64_t)actual != " +
              std::to_string(Expected.extractBitsAsZExtValue(64, 0)) +
              "ULL || (uint64_t)(actual >> 64) != " +
              std::to_string(Expected.extractBitsAsZExtValue(64, 64)) +
              "ULL) return " + std::to_string(Index) + ";\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(Source + Main);
}

TEST(LLVMCValues, RuntimeIntegerCastChainsKeepTruncationAndSignedness) {
  llvm::LLVMContext Context;
  llvm::Module Module("runtime-integer-widths", Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Wide = llvm::Type::getInt128Ty(Context);
  auto *Signature = llvm::FunctionType::get(
      llvm::Type::getVoidTy(Context), {Wide, Pointer, Pointer, Pointer}, false);
  std::string Main = "int main(void) { __uint128_t zero, sign, copy;\n";
  auto Literal = [](const llvm::APInt &Value) {
    return "(((__uint128_t)" +
           std::to_string(Value.extractBitsAsZExtValue(64, 64)) +
           "ULL << 64) | " +
           std::to_string(Value.extractBitsAsZExtValue(64, 0)) + "ULL)";
  };
  for (unsigned Width :
       {1u, 7u, 8u, 9u, 16u, 31u, 32u, 63u, 64u, 65u, 96u, 127u}) {
    const std::string Name = "cast" + std::to_string(Width);
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    llvm::IRBuilder<llvm::NoFolder> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Narrowed = Builder.CreateTrunc(Function->getArg(0),
                                         Builder.getIntNTy(Width), "narrowed");
    auto *Zero = Builder.CreateZExt(Narrowed, Wide, "zero_extended");
    auto *Sign = Builder.CreateSExt(Narrowed, Wide, "sign_extended");
    Builder.CreateStore(Zero, Function->getArg(1));
    Builder.CreateStore(Sign, Function->getArg(2));
    Builder.CreateStore(Zero, Function->getArg(3));
    Builder.CreateRetVoid();
    for (const llvm::APInt &Input :
         {llvm::APInt(128, 0), llvm::APInt::getAllOnes(128),
          llvm::APInt::getOneBitSet(128, Width - 1),
          llvm::APInt::getOneBitSet(128, Width)}) {
      const llvm::APInt Bits = Input.trunc(Width);
      Main += Name + "(" + Literal(Input) + ", &zero, &sign, &copy);\n";
      Main += "if (zero != " + Literal(Bits.zext(128)) +
              " || sign != " + Literal(Bits.sext(128)) +
              " || copy != zero) return 1;\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(Source + Main);
}

TEST(LLVMCValues, SwitchCasesPreserveTheirSelectorBitPattern) {
  llvm::LLVMContext Context;
  llvm::Module Module("switch-bit-patterns", Context);
  auto *Wide = llvm::Type::getInt128Ty(Context);
  auto *Signature =
      llvm::FunctionType::get(llvm::Type::getInt32Ty(Context), {Wide}, false);
  auto Literal = [](const llvm::APInt &Value) {
    const auto WideValue = Value.zextOrTrunc(128);
    return "(((__uint128_t)" +
           std::to_string(WideValue.extractBitsAsZExtValue(64, 64)) +
           "ULL << 64) | " +
           std::to_string(WideValue.extractBitsAsZExtValue(64, 0)) + "ULL)";
  };
  std::string Main = "int main(void) {\n";
  for (unsigned Width :
       {1u, 2u, 7u, 8u, 9u, 16u, 31u, 32u, 63u, 64u, 65u, 96u, 127u, 128u}) {
    const std::string Name = "switch_bits" + std::to_string(Width);
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Default = llvm::BasicBlock::Create(Context, "otherwise", Function);
    llvm::IRBuilder<llvm::NoFolder> Builder(Entry);
    auto *Selector = Builder.CreateZExtOrTrunc(
        Function->getArg(0), Builder.getIntNTy(Width), "selector");
    auto *Switch = Builder.CreateSwitch(Selector, Default);
    const auto HighBit = llvm::APInt::getSignedMinValue(Width);
    const auto Ones = llvm::APInt::getAllOnes(Width);
    const auto AddCase = [&](const llvm::APInt &Value, unsigned Result) {
      auto *Block = llvm::BasicBlock::Create(Context, "matched", Function);
      Switch->addCase(llvm::ConstantInt::get(Context, Value), Block);
      Builder.SetInsertPoint(Block);
      Builder.CreateRet(Builder.getInt32(Result));
    };
    AddCase(llvm::APInt(Width, 0), 11);
    AddCase(HighBit, 23);
    if (HighBit != Ones)
      AddCase(Ones, 37);
    Builder.SetInsertPoint(Default);
    Builder.CreateRet(Builder.getInt32(49));

    // Exercise the sign boundary, every i2 value, the default arm, and upper
    // input bits discarded by the selector. Expected tags use APInt equality,
    // independently of the C case-label spelling and integer promotions.
    for (const llvm::APInt &Input :
         {llvm::APInt(128, 0), llvm::APInt(128, 1), llvm::APInt(128, 2),
          llvm::APInt(128, 3), HighBit.zextOrTrunc(128),
          (HighBit - 1).zextOrTrunc(128), (HighBit + 1).zextOrTrunc(128),
          Ones.zextOrTrunc(128), llvm::APInt::getAllOnes(128)}) {
      const auto Bits = Input.zextOrTrunc(Width);
      const unsigned Expected = Bits.isZero()     ? 11
                                : Bits == HighBit ? 23
                                : Bits == Ones    ? 37
                                                  : 49;
      Main += "if (" + Name + "(" + Literal(Input) +
              ") != " + std::to_string(Expected) + ") return 1;\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, EqualityPreservesNarrowBitsAcrossEveryComparisonSurface) {
  llvm::LLVMContext Context;
  llvm::Module Module("comparison-bit-patterns", Context);
  auto *I32 = llvm::Type::getInt32Ty(Context);
  auto *I128 = llvm::Type::getInt128Ty(Context);
  auto *Signature = llvm::FunctionType::get(
      I32, {I128, llvm::PointerType::getUnqual(Context)}, false);
  auto Literal = [](const llvm::APInt &Value) {
    const auto Wide = Value.zextOrTrunc(128);
    return "(((__uint128_t)" +
           std::to_string(Wide.extractBitsAsZExtValue(64, 64)) +
           "ULL << 64) | " +
           std::to_string(Wide.extractBitsAsZExtValue(64, 0)) + "ULL)";
  };
  std::string Main = "int main(void) { uint32_t observed;\n";
  unsigned Index = 0;
  for (unsigned Width : {1u, 2u, 3u, 8u, 16u, 31u, 33u, 65u, 127u}) {
    const auto High = llvm::APInt::getSignedMinValue(Width);
    for (const auto &Constant : {llvm::APInt(Width, 0), High})
      for (bool Equal : {false, true})
        for (bool Reversed : {false, true})
          for (unsigned Surface = 0; Surface != 3; ++Surface) {
            const std::string Name = "compare_bits" + std::to_string(Index++);
            auto *Function = llvm::Function::Create(
                Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
            llvm::IRBuilder<llvm::NoFolder> Builder(
                llvm::BasicBlock::Create(Context, "entry", Function));
            auto *Type = Builder.getIntNTy(Width);
            auto *Narrow = Builder.CreateTrunc(Function->getArg(0), Type);
            // Keep modular wrap visible to comparison spelling, including
            // the EQ/NE-zero condition shortcuts.
            auto *Wrapped = Builder.CreateAdd(
                Narrow, llvm::ConstantInt::get(Type, 1), "wrapped");
            llvm::Value *LHS = Wrapped;
            llvm::Value *RHS = llvm::ConstantInt::get(Context, Constant);
            if (Reversed)
              std::swap(LHS, RHS);
            auto *Compare = Equal ? Builder.CreateICmpEQ(LHS, RHS)
                                  : Builder.CreateICmpNE(LHS, RHS);
            if (Surface == 2) {
              // Only the false edge has an effect. The structured writer
              // renders an inverted condition before the shared return.
              auto *Done = llvm::BasicBlock::Create(Context, "done", Function);
              auto *Miss = llvm::BasicBlock::Create(Context, "miss", Function);
              Builder.CreateCondBr(Compare, Done, Miss);
              Builder.SetInsertPoint(Miss);
              Builder.CreateStore(Builder.getInt32(13), Function->getArg(1));
              Builder.CreateBr(Done);
              Builder.SetInsertPoint(Done);
              Builder.CreateRet(Builder.getInt32(41));
            } else {
              llvm::Value *Selected = Builder.CreateSelect(
                  Compare, Builder.getInt32(41), Builder.getInt32(13));
              if (Surface == 1)
                // Two uses force an assigned ICmp instead of inline text.
                Selected = Builder.CreateAdd(Selected,
                                             Builder.CreateZExt(Compare, I32));
              Builder.CreateRet(Selected);
            }
            for (const auto &Input :
                 {llvm::APInt(128, 0), llvm::APInt(128, 1), llvm::APInt(128, 2),
                  llvm::APInt(128, 3), llvm::APInt(128, 7), High.zext(128),
                  (High - 1).zext(128), (High + 1).zext(128),
                  llvm::APInt::getAllOnes(128)}) {
              const auto Bits = Input.trunc(Width) + 1;
              const bool Matches = (Bits == Constant) == Equal;
              const unsigned Returned = Surface == 2 ? 41
                                        : Matches    ? (Surface == 1 ? 42 : 41)
                                                     : 13;
              const unsigned Stored = Surface == 2 && !Matches ? 13 : 41;
              Main += "observed = 41; if (" + Name + "(" + Literal(Input) +
                      ", &observed) != " + std::to_string(Returned) +
                      " || observed != " + std::to_string(Stored) +
                      ") return 1;\n";
            }
          }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization.str());
    compileAndRun(Source + Main, Optimization);
  }
}

TEST(LLVMCValues, BooleanExtensionDoesNotPeelArithmeticNormalization) {
  llvm::LLVMContext Context;
  llvm::Module Module("boolean-arithmetic-view", Context);
  auto *I32 = llvm::Type::getInt32Ty(Context);
  auto *Signature = llvm::FunctionType::get(I32, {I32}, false);
  std::string Main = "int main(void) { for (uint32_t x = 0; x < 16; ++x) {\n";
  for (bool Equal : {false, true}) {
    const std::string Name = Equal ? "wrapped_eq" : "wrapped_ne";
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    llvm::IRBuilder<llvm::NoFolder> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Sum = Builder.CreateAdd(
        Builder.CreateTrunc(Function->getArg(0), Builder.getInt1Ty()),
        Builder.getInt1(true));
    auto *Extended = Builder.CreateZExt(Sum, Builder.getInt8Ty());
    auto *Compare = Equal ? Builder.CreateICmpEQ(Extended, Builder.getInt8(0))
                          : Builder.CreateICmpNE(Extended, Builder.getInt8(0));
    auto *True = llvm::BasicBlock::Create(Context, "true", Function);
    auto *False = llvm::BasicBlock::Create(Context, "false", Function);
    Builder.CreateCondBr(Compare, True, False);
    Builder.SetInsertPoint(True);
    Builder.CreateRet(Builder.getInt32(1));
    Builder.SetInsertPoint(False);
    Builder.CreateRet(Builder.getInt32(0));
    Main += "if (" + Name + "(x) != " + (Equal ? "(x & 1)" : "((x & 1) ^ 1)") +
            ") return 1;\n";
  }
  Main += "} return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, BooleanFlagViewsKeepOneObservableCall) {
  llvm::LLVMContext Context;
  llvm::Module Module("boolean-call-effects", Context);
  auto *I8 = llvm::Type::getInt8Ty(Context);
  auto *I32 = llvm::Type::getInt32Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Next = llvm::Function::Create(llvm::FunctionType::get(I64, {}, false),
                                      llvm::GlobalValue::ExternalLinkage,
                                      "next_value", Module);
  for (bool Invert : {false, true}) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(I32, {}, false),
        llvm::GlobalValue::ExternalLinkage,
        Invert ? "inverted_flags" : "direct_flags", Module);
    llvm::IRBuilder<llvm::NoFolder> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Home = Builder.CreateAlloca(I32);
    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateCall(Next), I32),
                        Home);
    auto *Word = Builder.CreateAnd(Builder.CreateLoad(I32, Home),
                                   Builder.CreateLoad(I32, Home));
    auto *Zero = Builder.CreateICmpEQ(Word, Builder.getInt32(0));
    auto *Sign = Builder.CreateICmpSLT(Word, Builder.getInt32(0));
    auto *Flags = Builder.CreateOr(Builder.CreateZExt(Zero, I8),
                                   Builder.CreateZExt(Sign, I8));
    auto *Test = Invert ? Builder.CreateICmpEQ(Flags, Builder.getInt8(0))
                        : Builder.CreateICmpNE(Flags, Builder.getInt8(0));
    auto *True = llvm::BasicBlock::Create(Context, "true", Function);
    auto *False = llvm::BasicBlock::Create(Context, "false", Function);
    Builder.CreateCondBr(Test, True, False);
    Builder.SetInsertPoint(True);
    Builder.CreateRet(Builder.getInt32(1));
    Builder.SetInsertPoint(False);
    Builder.CreateRet(Builder.getInt32(0));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  const std::string Main = R"(
static uint64_t supplied;
static unsigned calls;
uint64_t next_value(void) { ++calls; return supplied; }
int main(void) {
  const uint64_t values[] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff,
                            0x100000000ULL, 0x180000000ULL};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
    supplied = values[i];
    uint32_t bits = (uint32_t)supplied;
    unsigned nonpositive = bits == 0 || (bits & 0x80000000U) != 0;
    calls = 0;
    if (direct_flags() != nonpositive || calls != 1) return 1;
    calls = 0;
    if (inverted_flags() != !nonpositive || calls != 1) return 2;
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, OrderedComparisonsUseTheirLLVMWidthAndSignedness) {
  llvm::LLVMContext Context;
  llvm::Module Module("ordered-comparison-widths", Context);
  auto *I128 = llvm::Type::getInt128Ty(Context);
  auto *Signature =
      llvm::FunctionType::get(llvm::Type::getInt32Ty(Context), {I128}, false);
  auto Literal = [](const llvm::APInt &Value) {
    const auto Wide = Value.zextOrTrunc(128);
    return "(((__uint128_t)" +
           std::to_string(Wide.extractBitsAsZExtValue(64, 64)) +
           "ULL << 64) | " +
           std::to_string(Wide.extractBitsAsZExtValue(64, 0)) + "ULL)";
  };
  std::string Main = "int main(void) {\n";
  unsigned Index = 0;
  for (unsigned Width :
       {1u, 2u, 3u, 8u, 16u, 31u, 32u, 33u, 64u, 65u, 127u, 128u}) {
    const auto High = llvm::APInt::getSignedMinValue(Width);
    for (auto Predicate : {llvm::CmpInst::ICMP_ULT, llvm::CmpInst::ICMP_UGT,
                           llvm::CmpInst::ICMP_SLT, llvm::CmpInst::ICMP_SGT}) {
      const std::string Name = "ordered_bits" + std::to_string(Index++);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
      llvm::IRBuilder<llvm::NoFolder> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Value = Builder.CreateZExtOrTrunc(Function->getArg(0),
                                              Builder.getIntNTy(Width));
      Builder.CreateRet(Builder.CreateZExt(
          Builder.CreateICmp(Predicate, Value,
                             llvm::ConstantInt::get(Context, High)),
          Builder.getInt32Ty()));
      for (const auto &Input :
           {llvm::APInt(128, 0), llvm::APInt(128, 1), High.zextOrTrunc(128),
            (High - 1).zextOrTrunc(128), (High + 1).zextOrTrunc(128),
            llvm::APInt::getAllOnes(128)}) {
        const auto Bits = Input.zextOrTrunc(Width);
        const bool Expected =
            Predicate == llvm::CmpInst::ICMP_ULT   ? Bits.ult(High)
            : Predicate == llvm::CmpInst::ICMP_UGT ? Bits.ugt(High)
            : Predicate == llvm::CmpInst::ICMP_SLT ? Bits.slt(High)
                                                   : Bits.sgt(High);
        Main += "if (" + Name + "(" + Literal(Input) +
                ") != " + std::to_string(Expected) + ") return 1;\n";
      }
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization.str());
    compileAndRun(Source + Main, Optimization);
  }
}

TEST(LLVMCValues, TruncatedPredicatesTestOnlyTheirLowBits) {
  llvm::LLVMContext Context;
  llvm::Module Module("truncated-predicate", Context);
  auto *Signature =
      llvm::FunctionType::get(llvm::Type::getInt32Ty(Context),
                              {llvm::Type::getInt64Ty(Context)}, false);
  auto *Function = llvm::Function::Create(
      Signature, llvm::GlobalValue::ExternalLinkage, "low_bit", Module);
  llvm::IRBuilder<llvm::NoFolder> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Set = llvm::BasicBlock::Create(Context, "set", Function);
  auto *Clear = llvm::BasicBlock::Create(Context, "clear", Function);
  Builder.CreateCondBr(
      Builder.CreateTrunc(Function->getArg(0), Builder.getInt1Ty()), Set,
      Clear);
  Builder.SetInsertPoint(Set);
  Builder.CreateRet(Builder.getInt32(1));
  Builder.SetInsertPoint(Clear);
  Builder.CreateRet(Builder.getInt32(0));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(Source + "int main(void) { return low_bit(0) != 0 || "
                         "low_bit(1) != 1 || low_bit(2) != 0 || "
                         "low_bit(UINT64_MAX) != 1; }\n");
}

TEST(LLVMCValues, ForwardedBitwiseOperandsRetainComparisonGrouping) {
  llvm::LLVMContext Context;
  llvm::Module Module("forwarded-bitwise-comparisons", Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(I64, {I64, I64}, false);
  const llvm::Instruction::BinaryOps Operators[] = {
      llvm::Instruction::And, llvm::Instruction::Or, llvm::Instruction::Xor};
  unsigned Index = 0;
  for (auto Operator : Operators) {
    for (bool Equal : {false, true}) {
      for (bool Reversed : {false, true}) {
        auto *Function = llvm::Function::Create(
            Signature, llvm::GlobalValue::ExternalLinkage,
            "grouped" + std::to_string(Index++), Module);
        llvm::IRBuilder<llvm::NoFolder> Builder(
            llvm::BasicBlock::Create(Context, "entry", Function));
        auto *Home = Builder.CreateAlloca(I64);
        Builder.CreateStore(
            Builder.CreateBinOp(Operator, Function->getArg(0),
                                llvm::ConstantInt::get(I64, 0x24)),
            Home);
        llvm::Value *Left = Builder.CreateLoad(I64, Home);
        llvm::Value *Right = Function->getArg(1);
        if (Reversed)
          std::swap(Left, Right);
        auto *Compare = Equal ? Builder.CreateICmpEQ(Left, Right)
                              : Builder.CreateICmpNE(Left, Right);
        Builder.CreateRet(Builder.CreateZExt(Compare, I64));
      }
    }
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  std::string Main = R"(
int main(void) {
  const uint64_t inputs[] = {0, 1, 4, 0x20, 0x24, 0x25, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    uint64_t x = inputs[i];
    for (unsigned j = 0; j < sizeof(inputs) / sizeof(inputs[0]); ++j) {
      uint64_t y = inputs[j];
)";
  Index = 0;
  for (const char *Operator : {"&", "|", "^"})
    for (const char *Compare : {"!=", "=="})
      for (unsigned Reversed = 0; Reversed != 2; ++Reversed)
        Main += "if (grouped" + std::to_string(Index++) + "(x, y) != ((x " +
                Operator + " 0x24) " + Compare + " y)) return 1;\n";
  Main += "} } return 0; }\n";
  compileAndRun(Source + Main);
}

TEST(LLVMCValues, ForwardedHomesKeepNarrowSignAndWideShiftSemantics) {
  llvm::LLVMContext Context;
  llvm::Module Module("forwarded-home-widths", Context);
  auto *I32 = llvm::Type::getInt32Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Callee = llvm::Function::Create(
      llvm::FunctionType::get(I64, {I64}, false),
      llvm::GlobalValue::ExternalLinkage, "source_bits", Module);
  llvm::IRBuilder<llvm::NoFolder> CalleeBuilder(
      llvm::BasicBlock::Create(Context, "entry", Callee));
  CalleeBuilder.CreateRet(Callee->getArg(0));

  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                              {I64, I64, Pointer, Pointer, Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "home_widths", Module);
  llvm::IRBuilder<llvm::NoFolder> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *WideHome = Builder.CreateAlloca(I64, nullptr, "wide_home");
  auto *NarrowHome = Builder.CreateAlloca(I32, nullptr, "narrow_home");
  auto *ReloadHome = Builder.CreateAlloca(I64, nullptr, "reload_home");
  auto *Call = Builder.CreateCall(Callee, {Function->getArg(0)}, "call_bits");
  Builder.CreateStore(Call, WideHome);
  auto *Narrow = Builder.CreateTrunc(Builder.CreateLoad(I64, WideHome), I32);
  Builder.CreateStore(Narrow, NarrowHome);
  auto *Reloaded = Builder.CreateLoad(I32, NarrowHome);
  Builder.CreateStore(Builder.CreateSExt(Reloaded, I64), Function->getArg(2));
  Builder.CreateStore(Builder.CreateZExt(Reloaded, I64), ReloadHome);
  auto *High = Builder.CreateLShr(Builder.CreateLoad(I64, ReloadHome),
                                  llvm::ConstantInt::get(I64, 32));
  Builder.CreateStore(High, Function->getArg(3));
  auto *Other = Builder.CreateTrunc(Function->getArg(1), I32);
  Builder.CreateStore(Builder.CreateAdd(Reloaded, Other), Function->getArg(4));
  Builder.CreateRetVoid();
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));

  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(Source + R"(
int main(void) {
  const uint64_t inputs[] = {
      0, 0x7fffffffULL, 0x80000000ULL, 0xffffffffULL,
      0x1234567800000001ULL, 0x1234567880000001ULL, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    uint64_t sign = 0, high = 1;
    uint32_t sum = 0;
    const uint32_t low = (uint32_t)inputs[i];
    const uint64_t expected_sign =
        low & 0x80000000U ? (uint64_t)low | 0xffffffff00000000ULL : low;
    home_widths(inputs[i], 0xfedcba98ffffffffULL, &sign, &high, &sum);
    if (sign != expected_sign || high != 0 || sum != low - 1U)
      return 1;
  }
  return 0;
}
)");
}

TEST(LLVMCValues, WideIntegerPointerConstantKeepsItsPointerWidth) {
  llvm::LLVMContext Context;
  llvm::Module Module("wide-integer-pointer", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Signature = llvm::FunctionType::get(Pointer, false);
  auto *Function = llvm::Function::Create(
      Signature, llvm::GlobalValue::ExternalLinkage, "wide_pointer", Module);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  llvm::APInt Address(128, 1);
  Address = (Address << 96) | llvm::APInt(128, 0x1234);
  Builder.CreateRet(llvm::ConstantExpr::getIntToPtr(
      llvm::ConstantInt::get(Context, Address), Pointer));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(
      Source +
      "int main(void) { return (uintptr_t)wide_pointer() != 0x1234; }\n");
}

TEST(LLVMCValues, WideIntegerConstantsPreserveEveryWordAndStoreExtent) {
  for (unsigned Width :
       {160U, 256U, 288U, 512U, 1024U,
        unsigned(neverd::limits::kMaxCSourceIntegerBytes * 8)}) {
    SCOPED_TRACE(Width);
    llvm::LLVMContext Context;
    llvm::Module Module("wide-constant", Context);
    auto *Signature =
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                {llvm::PointerType::getUnqual(Context)}, false);
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, "wide_store", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    llvm::APInt Value(Width, 0);
    for (unsigned Bit : {0U, 65U, 130U, Width - 1})
      Value.setBit(Bit);
    auto *Store = Builder.CreateStore(llvm::ConstantInt::get(Context, Value),
                                      Function->getArg(0));
    Store->setAlignment(llvm::Align(1));
    Builder.CreateRetVoid();
    auto *CopySignature =
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                {llvm::PointerType::getUnqual(Context),
                                 llvm::PointerType::getUnqual(Context)},
                                false);
    auto *Copy = llvm::Function::Create(
        CopySignature, llvm::GlobalValue::ExternalLinkage, "wide_copy", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Copy));
    auto *Loaded =
        Builder.CreateLoad(Builder.getIntNTy(Width), Copy->getArg(0));
    Loaded->setAlignment(llvm::Align(1));
    Builder.CreateStore(Loaded, Copy->getArg(1))->setAlignment(llvm::Align(1));
    Builder.CreateRetVoid();
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
    std::string Driver = R"(
#include <string.h>
int main(void) {
  unsigned char storage[)" +
                         std::to_string(Width / 8 + 4) + R"(];
  unsigned char expected[sizeof(storage)];
  memset(storage, 0x59, sizeof(storage));
  memcpy(expected, storage, sizeof(storage));
)";
    Driver += "  memset(expected + 1, 0, " + std::to_string(Width / 8) + ");\n";
    for (unsigned Bit : {0U, 65U, 130U, Width - 1})
      Driver += "  expected[" + std::to_string(1 + Bit / 8) +
                "] |= " + std::to_string(1U << (Bit % 8)) + ";\n";
    Driver += "  wide_store(storage + 1);\n"
              "  if (memcmp(storage, expected, sizeof(storage))) return 1;\n"
              "  unsigned char copy[sizeof(storage)], "
              "expected_copy[sizeof(storage)];\n"
              "  memset(copy, 0xa5, sizeof(copy));\n"
              "  memcpy(expected_copy, copy, sizeof(copy));\n";
    Driver += "  memcpy(expected_copy + 3, expected + 1, " +
              std::to_string(Width / 8) +
              ");\n"
              "  wide_copy(storage + 1, copy + 3);\n"
              "  return memcmp(copy, expected_copy, sizeof(copy)) != 0;\n}\n";
    for (const char *Optimization : {"-O0", "-O2"})
      compileAndRun(Source + Driver, Optimization, {}, true);
  }
}

TEST(LLVMCValues, ConstantsBeyondTheSupportedCarrierAreRejected) {
  llvm::LLVMContext Context;
  llvm::Module Module("unsupported-constant", Context);
  auto *Signature =
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                              {llvm::PointerType::getUnqual(Context)}, false);
  auto *Function = llvm::Function::Create(
      Signature, llvm::GlobalValue::ExternalLinkage, "wide_store", Module);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  Builder.CreateStore(
      llvm::ConstantInt::get(
          Context,
          llvm::APInt(neverd::limits::kMaxCSourceIntegerBytes * 8 + 1, 17)),
      Function->getArg(0));
  Builder.CreateRetVoid();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
               std::invalid_argument);
}

TEST(LLVMCValues, WideConstantsPreserveEveryStoredByte) {
  constexpr unsigned MaxBits = neverd::limits::kMaxCSourceIntegerBytes * 8;
  for (bool LittleEndian : {true, false})
    for (unsigned Bits : {129u, 136u, 159u, 192u, 224u, 255u, 256u, 257u, 384u,
                          511u, 512u, 513u, MaxBits - 1, MaxBits}) {
      SCOPED_TRACE(Bits);
      SCOPED_TRACE(LittleEndian);
      llvm::LLVMContext Context;
      llvm::Module Module("wide-constant-bytes", Context);
      Module.setDataLayout(LittleEndian ? "e-p:64:64" : "E-p:64:64");
      auto *Signature = llvm::FunctionType::get(
          llvm::Type::getVoidTy(Context),
          {llvm::PointerType::getUnqual(Context)}, false);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, "wide_store", Module);
      llvm::IRBuilder<> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      llvm::APInt Value(Bits, 0);
      const unsigned Bytes = (Bits + 7) / 8;
      for (unsigned Byte = 0; Byte < Bytes; ++Byte)
        Value |= llvm::APInt(Bits, (Byte * 37 + 17) & 255) << (Byte * 8);
      auto *Store = Builder.CreateStore(llvm::ConstantInt::get(Context, Value),
                                        Function->getArg(0));
      Store->setAlignment(llvm::Align(1));
      Builder.CreateRetVoid();
      auto *CopySignature = llvm::FunctionType::get(
          Builder.getVoidTy(), {Builder.getPtrTy(), Builder.getPtrTy()}, false);
      auto *Copy = llvm::Function::Create(CopySignature,
                                          llvm::GlobalValue::ExternalLinkage,
                                          "wide_copy", Module);
      Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Copy));
      auto *Loaded = Builder.CreateLoad(llvm::IntegerType::get(Context, Bits),
                                        Copy->getArg(0));
      Loaded->setAlignment(llvm::Align(1));
      Builder.CreateStore(Loaded, Copy->getArg(1))
          ->setAlignment(llvm::Align(1));
      Builder.CreateRetVoid();
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
      const std::string Main =
          R"(
int main(void) {
  unsigned char bytes[)" +
          std::to_string(Bytes + 2) + R"(];
  for (unsigned i = 0; i < sizeof(bytes); ++i) bytes[i] = 0xA5;
  wide_store(bytes + 1);
  for (unsigned i = 0; i < sizeof(bytes); ++i) {
    unsigned byte_index = )" +
          std::to_string(LittleEndian) + R"( ? i - 1 : )" +
          std::to_string(Bytes) + R"( - i;
    unsigned char expected = i > 0 && i <= )" +
          std::to_string(Bytes) +
          R"( ? (byte_index * 37 + 17) & 255 : 0xA5;
    unsigned mask = i == )" +
          std::to_string(LittleEndian ? Bytes : 1) + R"( ? )" +
          std::to_string(Bits % 8 ? (1u << (Bits % 8)) - 1 : 255) + R"( : 255;
    if ((bytes[i] & mask) != (expected & mask)) return 1;
  }
  unsigned char copy[sizeof(bytes)];
  for (unsigned i = 0; i < sizeof(copy); ++i) copy[i] = 0xA5;
  bytes[1] ^= 0xFF;
  wide_copy(bytes + 1, copy + 1);
  for (unsigned i = 0; i < sizeof(bytes); ++i) {
    unsigned mask = i == )" +
          std::to_string(LittleEndian ? Bytes : 1) + R"( ? )" +
          std::to_string(Bits % 8 ? (1u << (Bits % 8)) - 1 : 255) + R"( : 255;
    if ((bytes[i] & mask) != (copy[i] & mask)) return 2;
  }
  return 0;
}
)";
      for (llvm::StringRef Optimization : {"-O0", "-O2"})
        compileAndRun(Source + Main, Optimization, {}, true);
    }
}

TEST(LLVMCValues, IntegerInitializersDoNotBorrowImageStringAddresses) {
  const char *IR = R"ir(
target datalayout = "e-p:64:64"
@scalar_bits = internal constant i64 8192
@narrow_bits = internal constant i32 8192
@word_bits = internal constant [2 x i64] [i64 8192, i64 8200]
@record_bits = internal constant {i64, i64} {i64 8192, i64 8200}
define i64 @observe_bits(i64 %index) {
  %scalar = load i64, ptr @scalar_bits
  %narrow = load i32, ptr @narrow_bits
  %wide = zext i32 %narrow to i64
  %slot = getelementptr [2 x i64], ptr @word_bits, i64 0, i64 %index
  %word = load i64, ptr %slot
  %field = getelementptr {i64, i64}, ptr @record_bits, i64 0, i32 1
  %record = load i64, ptr %field
  %a = add i64 %scalar, %wide
  %b = add i64 %a, %word
  %sum = add i64 %b, %record
  ret i64 %sum
}
)ir";
  for (auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(Arch));
    neverd::BinaryImage Image;
    Image.Arch = Arch;
    Image.Format = neverd::BinaryFormat::ELF;
    Image.Bits = neverd::Bitness::Bits64;
    neverd::Segment Data;
    Data.VA = 0x2000;
    Data.Size = Data.FileSz = 16;
    Data.Flags = neverd::SegmentFlags::Readable;
    Data.Data = {'l', 'i', 't', 'e', 'r', 'a', 'l', 0,
                 's', 'e', 'c', 'o', 'n', 'd', 0,   0};
    Image.Segments.push_back(std::move(Data));
    ASSERT_TRUE(neverd::imageStringLiteral(&Image, 8192));
    ASSERT_TRUE(neverd::imageStringLiteral(&Image, 8200));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    ASSERT_FALSE(llvm::verifyModule(*Module));
    neverd::CEmitterOptions Options;
    Options.TheArch = Arch;
    Options.Format = Image.Format;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(
        neverd::LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
    Source += R"c(
int main(void) {
  for (uint64_t i = 0; i < 2; ++i) {
    const uint64_t expected = 8192 + 8192 + (8192 + i * 8) + 8200;
    if (observe_bits(i) != expected) return 1;
  }
  return 0;
}
)c";
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source, Level);
  }
}

TEST(LLVMCValues, FoldedImageStringAddressesKeepIntegerCarriers) {
  // Constant folding can turn ptrtoint(inttoptr(VA)) into an integer that
  // the image renderer spells as a string. Its C pointer type must survive
  // folding so calls and returns convert to their declared integer carrier.
  const char *IR = R"ir(
target datalayout = "e-p:64:64"
declare i64 @string_length(i64)
declare i64 @string_pointer(ptr)
declare i64 @literal_bits(i64)
define i64 @image_string_sum() {
  %empty = call i64 @string_length(i64 ptrtoint (ptr inttoptr (i64 8192 to ptr) to i64))
  %text = call i64 @string_length(i64 ptrtoint (ptr inttoptr (i64 8200 to ptr) to i64))
  %pointer = call i64 @string_pointer(ptr inttoptr (i64 8200 to ptr))
  %bits = call i64 @literal_bits(i64 31)
  %a = add i64 %empty, %text
  %b = add i64 %pointer, %bits
  %sum = add i64 %a, %b
  ret i64 %sum
}
define i64 @image_string_address() {
  ret i64 ptrtoint (ptr inttoptr (i64 8200 to ptr) to i64)
}
)ir";
  for (auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64}) {
    for (bool PreserveTypes : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Arch));
      SCOPED_TRACE(PreserveTypes);
      neverd::BinaryImage Image;
      Image.Arch = Arch;
      Image.Format = neverd::BinaryFormat::ELF;
      Image.Bits = neverd::Bitness::Bits64;
      neverd::Segment Data;
      Data.VA = 0x2000;
      Data.Size = Data.FileSz = 16;
      Data.Flags = neverd::SegmentFlags::Readable;
      Data.Data = {0, 0, 0, 0, 0, 0, 0, 0, 'h', 'e', 'l', 'l', 'o', 0, 0, 0};
      Image.Segments.push_back(std::move(Data));
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Diagnostic;
      auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
      ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
      ASSERT_FALSE(llvm::verifyModule(*Module));
      neverd::CEmitterOptions Options;
      Options.TheArch = Arch;
      Options.Format = Image.Format;
      Options.PreserveLLVMFunctionTypes = PreserveTypes;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          neverd::LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
      Source += R"c(
static unsigned calls;
uint64_t string_length(uint64_t address) {
  ++calls;
  const char *text = (const char *)(uintptr_t)address;
  uint64_t length = 0;
  while (text[length]) ++length;
  return length;
}
uint64_t string_pointer(void *address) {
  return string_length((uintptr_t)address);
}
uint64_t literal_bits(uint64_t value) { return value == 31 ? 1 : 100; }
int main(void) {
  return image_string_sum() != 11 || calls != 3 ||
      string_length(image_string_address()) != 5;
}
)c";
      for (const char *Level : {"-O0", "-O2"})
        compileAndRun(Source, Level, {}, true);
    }
  }
}

TEST(LLVMCValues, OwnedImageMirrorsRetainBytesBeyondStringPrefixes) {
  // SIMD constant pools can start with an empty UTF-16 string (float 1.0),
  // ASCII, or UTF-16 text while the rest of the access is still binary data.
  const uint8_t Bytes[] = {
      0xde, 0xad, 0xbe, 0xef, 0x81, 0x82, 0x83, 0x84, 0x91, 0x92, 0x93,
      0x94, 0xa1, 0xa2, 0xa3, 0xa4, 0,    0,    0x80, 0x3f, 0,    0,
      0,    0x80, 0,    0,    0xc0, 0x7f, 0x45, 0x23, 0xa1, 0x7f, 'h',
      'i',  0,    0,    0xb1, 0xb2, 0xb3, 0xb4, 0xc1, 0xc2, 0xc3, 0xc4,
      0xd1, 0xd2, 0xd3, 0xd4, 'o',  0,    'k',  0,    0,    0,    0xe3,
      0xe4, 0xf1, 0xf2, 0xf3, 0xf4, 0x85, 0x86, 0x87, 0x88};
  for (auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64})
    for (const char *Name : {"__nd_codeptr_2000.bytes", "__nd_data_2000"})
      for (bool Volatile : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Arch));
        SCOPED_TRACE(Name);
        SCOPED_TRACE(Volatile);
        neverd::BinaryImage Image;
        Image.Arch = Arch;
        Image.Format = Arch == neverd::Arch::AArch64
                           ? neverd::BinaryFormat::COFF
                           : neverd::BinaryFormat::ELF;
        Image.Bits = neverd::Bitness::Bits64;
        neverd::Segment Data;
        Data.VA = 0x2000;
        Data.Size = Data.FileSz = sizeof(Bytes);
        Data.Flags = neverd::SegmentFlags::Readable;
        Data.Data.assign(std::begin(Bytes), std::end(Bytes));
        Image.Segments.push_back(std::move(Data));
        ASSERT_TRUE(neverd::imageStringLiteral(&Image, 0x2020));
        ASSERT_TRUE(neverd::imageStringLiteral(&Image, 0x2030));

        llvm::LLVMContext Context;
        llvm::Module Module("owned-image-mirror", Context);
        Module.setDataLayout("e-p:64:64-i64:64-i128:128");
        auto *Init = llvm::ConstantDataArray::get(Context, Bytes);
        auto *Global = new llvm::GlobalVariable(
            Module, Init->getType(), true, llvm::GlobalValue::InternalLinkage,
            Init, Name);
        Global->setAlignment(llvm::Align(16));
        llvm::IRBuilder<llvm::NoFolder> Builder(Context);
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Builder.getVoidTy(), {Builder.getPtrTy()},
                                    false),
            llvm::GlobalValue::ExternalLinkage, "copy_image_pool", Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        for (unsigned Offset = 0; Offset < sizeof(Bytes); Offset += 16) {
          auto *Input = Builder.CreateGEP(Builder.getInt8Ty(), Global,
                                          Builder.getInt64(Offset));
          auto *Value = Builder.CreateAlignedLoad(Builder.getInt128Ty(), Input,
                                                  llvm::Align(16), Volatile);
          auto *Output =
              Builder.CreateGEP(Builder.getInt8Ty(), Function->getArg(0),
                                Builder.getInt64(Offset));
          Builder.CreateAlignedStore(Value, Output, llvm::Align(16));
        }
        Builder.CreateRetVoid();
        for (unsigned Offset : {0, 16}) {
          auto *Address = llvm::Function::Create(
              llvm::FunctionType::get(Builder.getInt64Ty(), {}, false),
              llvm::GlobalValue::ExternalLinkage,
              "pool_address_" + std::to_string(Offset), Module);
          Builder.SetInsertPoint(
              llvm::BasicBlock::Create(Context, "entry", Address));
          auto *Pointer = Builder.CreateGEP(Builder.getInt8Ty(), Global,
                                            Builder.getInt64(Offset));
          Builder.CreateRet(
              Builder.CreatePtrToInt(Pointer, Builder.getInt64Ty()));
        }
        ASSERT_FALSE(llvm::verifyModule(Module));
        neverd::CEmitterOptions Options;
        Options.TheArch = Arch;
        Options.Format = Image.Format;
        Options.PreserveLLVMFunctionTypes = true;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(
            neverd::LLVMCEmitter().emit(Module, Out, Options, nullptr, &Image));
        Source += "\n#include <string.h>\nstatic const uint8_t expected[] = {";
        for (uint8_t Byte : Bytes)
          Source += std::to_string(Byte) + ",";
        Source += R"c(};
int main(void) {
  _Alignas(16) uint8_t output[96];
  memset(output, 0xa5, sizeof(output));
  copy_image_pool(output + 16);
  if (memcmp(output + 16, expected, sizeof(expected))) return 1;
  if (pool_address_16() - pool_address_0() != 16) return 3;
  for (unsigned i = 0; i < 16; ++i)
    if (output[i] != 0xa5 || output[80 + i] != 0xa5) return 2;
  return 0;
}
)c";
        for (const char *Optimization : {"-O0", "-O2"})
          compileAndRun(Source, Optimization, {},
                        /*CheckUndefinedBehavior=*/true);
      }
}

TEST(LLVMCValues, GlobalByteViewsUseObjectAddresses) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@global_bits = global i64 0
define i64 @global_roundtrip(i64 %value) {
entry:
  store i64 %value, ptr @global_bits
  store i16 43981, ptr @global_bits, align 1
  %after = load i64, ptr @global_bits
  ret i64 %after
}
define i16 @global_low() {
entry:
  %low = load i16, ptr @global_bits, align 1
  ret i16 %low
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  for (bool Unaligned : {false, true}) {
    SCOPED_TRACE(Unaligned);
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    Options.UseUnalignedPointers = Unaligned;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
    Source += R"(
#include <string.h>
int main(void) {
  const uint64_t inputs[] = {0, UINT64_MAX, UINT64_C(0x1122334455667788)};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    uint64_t expected = inputs[i];
    uint16_t low = 0xabcd;
    memcpy(&expected, &low, sizeof(low));
    if (global_roundtrip(inputs[i]) != expected || global_low() != low)
      return 1;
  }
  return 0;
}
)";
    for (const char *Optimization : {"-O0", "-O2"})
      compileAndRun(Source, Optimization, {}, true);
  }
}

TEST(LLVMCValues, AGlobalAnEarlierInitializerNamesIsDeclaredFirst) {
  // A whole module defines its globals in module order.  An image mirror
  // built while an earlier mirror's initializer resolved follows it, as a
  // MinGW .data pointer to the constructor list GNU ld keeps in .text.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@list_ref = internal global <{ i64, i64 }> <{ i64 ptrtoint (ptr getelementptr (i8, ptr @ctor_list, i64 8) to i64), i64 7 }>, align 16
@ctor_list = internal constant <{ i64, i64, i64 }> <{ i64 -1, i64 ptrtoint (ptr @answer to i64), i64 0 }>, align 16
define i64 @answer() {
entry:
  ret i64 42
}
define i64 @first_constructor() {
entry:
  %entry_address = load i64, ptr @list_ref
  %entry_slot = inttoptr i64 %entry_address to ptr
  %constructor = load ptr, ptr %entry_slot
  %result = call i64 %constructor()
  ret i64 %result
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  // Only the global named before its definition is declared.
  EXPECT_LT(Source.find(" ctor_list;"), Source.find(" list_ref ="));
  EXPECT_EQ(Source.find(" list_ref;"), std::string::npos);
  Source += R"(
int main(void) { return first_constructor() == 42 ? 0 : 1; }
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, ACallerWithUnwindInformationSeesItsCalleeDeclared) {
  // Every function an image describes for unwinding, as an ELF FDE or an x64
  // .pdata entry, carries its exception record, which marks it for
  // exception analysis.  Its body still prints as code that calls on.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define i64 @caller(i64 %value) !neverd.windows.eh !1 {
entry:
  %result = call i64 @callee(i64 %value)
  ret i64 %result
}
define i64 @callee(i64 %value) !neverd.windows.eh !1 {
entry:
  %result = add i64 %value, 1
  ret i64 %result
}
!0 = !{}
!1 = !{i32 11, !"complete", !"dwarf-fde", i8 0, i64 4096, i64 4100, i32 0, i32 0, i64 8192, i8 0, i8 0, i32 0, i16 0, i32 0, i32 0, !"none", !"", i64 0, i64 0, !"", !0, !0, !0, !0, !0, !0, !0, !0, !0, !0, i32 0, !0, i1 false, !0, !0}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  for (bool Preserve : {false, true}) {
    SCOPED_TRACE(Preserve);
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = Preserve;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
    const size_t Declaration = Source.find(" callee(uint64_t value);");
    ASSERT_NE(Declaration, std::string::npos) << Source;
    EXPECT_LT(Declaration, Source.find(" caller(uint64_t value) {")) << Source;
    Source += R"(
int main(void) { return caller(41) == 42 ? 0 : 1; }
)";
    compileAndRun(Source, "-O0");
  }
}

TEST(LLVMCValues, CLibraryObjectsTheImageCopiesAreTheHeaders) {
  // The image's copies of optarg and optind, which its copy relocations
  // give the program, are <unistd.h>'s, as HighC takes them: the unit
  // includes the header and declares neither beside it, and reads and
  // writes them through their addresses, as wide as the code does.  file's
  // unit included <getopt.h> alone, which declares them too, and declared
  // `extern uint64_t optarg;`, which C rejects beside `char *optarg`.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@__nd_data_6000 = external global i64
@__nd_data_6008 = external global i32
define i64 @arguments(i64 %next) {
entry:
  %text = load i64, ptr @__nd_data_6000, align 8
  %index = load i32, ptr @__nd_data_6008, align 4
  %wide = zext i32 %index to i64
  %sum = add i64 %text, %wide
  store i64 %next, ptr @__nd_data_6000, align 8
  ret i64 %sum
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::BinaryImage Img;
  Img.Arch = neverd::Arch::X64;
  Img.Bits = neverd::Bitness::Bits64;
  Img.Format = neverd::BinaryFormat::ELF;
  neverd::Segment Data;
  Data.Name = ".bss";
  Data.VA = 0x6000;
  Data.Size = 16;
  Data.Flags = neverd::SegmentFlags::Readable | neverd::SegmentFlags::Writable;
  Data.Data.assign(16, 0);
  Img.Segments.push_back(std::move(Data));
  for (const auto &[Name, Addr, Size] :
       {std::tuple{"optarg", 0x6000, 8}, {"optind", 0x6008, 4}}) {
    neverd::Symbol Object;
    Object.Name = Name;
    Object.Addr = Addr;
    Object.Size = Size;
    Img.Symbols.push_back(Object);
  }
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::ELF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Img));
  EXPECT_NE(Source.find("#include <unistd.h>"), std::string::npos) << Source;
  EXPECT_EQ(Source.find(" optarg;"), std::string::npos) << Source;
  EXPECT_EQ(Source.find(" optind;"), std::string::npos) << Source;
  Source += R"c(
int main(void) {
  optarg = 0;
  optind = 3;
  if (arguments(7) != 3)
    return 1;
  return optarg == (char *)7 ? 0 : 2;
}
)c";
#ifdef _WIN32
  GTEST_SKIP() << "POSIX optarg/optind execution requires unistd.h; source "
                  "declarations were checked above";
#else
  compileAndRun(Source, "-O0");
#endif
}

TEST(LLVMCValues, ALibraryRoutineCalledThroughItsImportTakesItsDeclaration) {
  // A whole module calls routines through their import table, whose mirror
  // folds each slot's load to the import's symbol.  A routine a header
  // declares takes its arguments and returns its result as that declaration
  // types them, as a direct call to it does; one only the Windows runtime's
  // tables type is declared from them.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@fputc = external global i8, !neverd.data-symbol !0
@getenv = external global i8, !neverd.data-symbol !0
@free = external global i8, !neverd.data-symbol !0
@EnterCriticalSection = external global i8, !neverd.data-symbol !0
define i64 @use(i64 %stream, i64 %lock, i64 %name) {
entry:
  %put = call i64 @fputc(i64 120, i64 %stream)
  %entered = call i64 @EnterCriticalSection(i64 %lock)
  %value = call i64 @getenv(i64 %name)
  %freed = call i64 @free(i64 %value)
  %sum = add i64 %put, %value
  ret i64 %sum
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::COFF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("#include <stdio.h>"), std::string::npos) << Source;
  EXPECT_NE(Source.find("#include <stdlib.h>"), std::string::npos) << Source;
  EXPECT_NE(Source.find("extern void EnterCriticalSection(void *);"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("fputc("), std::string::npos) << Source;
  EXPECT_NE(Source.find("    EnterCriticalSection((void *)(uintptr_t)("),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("((uint64_t)(uintptr_t)getenv("), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("    free((void *)(uintptr_t)("), std::string::npos)
      << Source;
  Source += R"c(
static int entered;
void EnterCriticalSection(void *lock) { entered = lock != 0; }
int main(void) {
  int lock = 0;
  if (use((uint64_t)(uintptr_t)stderr, (uint64_t)(uintptr_t)&lock,
          (uint64_t)(uintptr_t)"NEVERD_UNSET_VARIABLE") != 'x')
    return 1;
  return entered ? 0 : 2;
}
)c";
  compileAndRun(withRuntimeMocks(Source), "-O0");
}

TEST(LLVMCValues, WindowsCRTEnumsAndCallbacksAgreeWithHeaderDeclarations) {
  for (const auto Arch : {neverd::Arch::X86, neverd::Arch::X64,
                          neverd::Arch::ARM, neverd::Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Arch));
    for (bool Indirect : {false, true}) {
      SCOPED_TRACE(Indirect);
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Error;
      const std::string Imports = Indirect ? R"ir(
@_set_app_type = external global i8, !neverd.data-symbol !0
@_configure_narrow_argv = external global i8, !neverd.data-symbol !0
@_configure_wide_argv = external global i8, !neverd.data-symbol !0
@__setusermatherr = external global i8, !neverd.data-symbol !0
@_initialize_onexit_table = external global i8, !neverd.data-symbol !0
@_register_onexit_function = external global i8, !neverd.data-symbol !0
@_execute_onexit_table = external global i8, !neverd.data-symbol !0
@_register_thread_local_exe_atexit_callback = external global i8, !neverd.data-symbol !0
)ir"
                                           : R"ir(
declare void @_set_app_type(i32)
declare i32 @_configure_narrow_argv(i32)
declare i32 @_configure_wide_argv(i32)
declare void @__setusermatherr(ptr)
declare i32 @_initialize_onexit_table(ptr)
declare i32 @_register_onexit_function(ptr, ptr)
declare i32 @_execute_onexit_table(ptr)
declare void @_register_thread_local_exe_atexit_callback(ptr)
)ir";
      auto Module = llvm::parseAssemblyString(Imports + R"ir(
define i32 @configure_crt(i32 %mode, ptr %callback, ptr %table,
                          ptr %onexit, ptr %tls) {
  call void @_set_app_type(i32 %mode)
  %narrow = call i32 @_configure_narrow_argv(i32 %mode)
  %wide = call i32 @_configure_wide_argv(i32 %mode)
  call void @__setusermatherr(ptr %callback)
  %init = call i32 @_initialize_onexit_table(ptr %table)
  %reg = call i32 @_register_onexit_function(ptr %table, ptr %onexit)
  %exec = call i32 @_execute_onexit_table(ptr %table)
  call void @_register_thread_local_exe_atexit_callback(ptr %tls)
  %argv = add i32 %narrow, %wide
  %registered = add i32 %init, %reg
  %executed = add i32 %registered, %exec
  %result = add i32 %argv, %executed
  ret i32 %result
}
!0 = !{}
)ir",
                                              Error, Context);
      ASSERT_TRUE(Module) << Error.getMessage().str();
      for (auto &Function : *Module)
        Function.setName(neverd::symbolOfCName(
            Function.getName(), neverd::BinaryFormat::COFF, Arch));
      for (auto &Global : Module->globals())
        Global.setName(neverd::symbolOfCName(Global.getName(),
                                             neverd::BinaryFormat::COFF, Arch));
      Module->setDataLayout(Arch == neverd::Arch::X86 ||
                                    Arch == neverd::Arch::ARM
                                ? "e-p:32:32-i64:64-n8:16:32"
                                : "e-p:64:64-i64:64-n8:16:32:64");
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      neverd::CEmitterOptions Options;
      Options.TheArch = Arch;
      Options.Format = neverd::BinaryFormat::COFF;
      Options.EmitIncludes = false;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
      // Independent source declarations model corecrt_startup.h, process.h
      // and math.h. Native stubs observe enum values, table writes and calls.
      const std::string Prelude = R"c(
#include <stdint.h>
enum _crt_app_type { _crt_unknown_app, _crt_console_app, _crt_gui_app };
enum _crt_argv_mode { argv_none, argv_plain, argv_expanded };
struct _exception { int type; };
typedef void (*_PVFV)(void);
typedef int (*_onexit_t)(void);
typedef struct _onexit_table_t {
  _PVFV *_first, *_last, *_end;
} _onexit_table_t;
typedef void (__attribute__((stdcall)) *_tls_callback_type)(
    void *, unsigned long, void *);
void _set_app_type(enum _crt_app_type);
int _configure_narrow_argv(enum _crt_argv_mode);
int _configure_wide_argv(enum _crt_argv_mode);
void __setusermatherr(int (*)(struct _exception *));
int _initialize_onexit_table(_onexit_table_t *);
int _register_onexit_function(_onexit_table_t *, _onexit_t);
int _execute_onexit_table(_onexit_table_t *);
void _register_thread_local_exe_atexit_callback(_tls_callback_type);
)c";
      const std::string Harness = R"c(
static int app, narrow, wide, observed, exit_observed, tls_observed;
static _onexit_table_t *initialized;
static _PVFV exit_slot;
static _onexit_t exit_callback;
void _set_app_type(enum _crt_app_type value) { app = value; }
int _configure_narrow_argv(enum _crt_argv_mode value) {
  narrow = value;
  return value + 1;
}
int _configure_wide_argv(enum _crt_argv_mode value) {
  wide = value;
  return value + 2;
}
void __setusermatherr(int (*callback)(struct _exception *)) {
  struct _exception error = {41};
  observed = callback(&error);
}
static int handle_math_error(struct _exception *error) {
  return error->type + 1;
}
int _initialize_onexit_table(_onexit_table_t *table) {
  initialized = table;
  table->_first = &exit_slot;
  table->_last = table->_first;
  table->_end = table->_first + 1;
  return 3;
}
int _register_onexit_function(_onexit_table_t *table, _onexit_t callback) {
  if (table != initialized || table->_first != &exit_slot ||
      table->_last != table->_first || table->_end != table->_first + 1)
    __builtin_trap();
  exit_callback = callback;
  return 5;
}
int _execute_onexit_table(_onexit_table_t *table) {
  if (table != initialized) __builtin_trap();
  return exit_callback();
}
static int handle_exit(void) {
  ++exit_observed;
  return 11;
}
void _register_thread_local_exe_atexit_callback(_tls_callback_type callback) {
  callback(initialized, 0x12345678UL, &exit_slot);
}
static void __attribute__((stdcall)) handle_tls(
    void *module, unsigned long reason, void *reserved) {
  tls_observed = module == initialized && reason == 0x12345678UL &&
                 reserved == &exit_slot;
}
int main(void) {
  _onexit_table_t table;
  return configure_crt(2, (void *)handle_math_error, &table,
                       (void *)handle_exit, (void *)handle_tls) != 26 ||
         app != 2 || narrow != 2 || wide != 2 || observed != 42 ||
         exit_observed != 1 || tls_observed != 1;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"}) {
        compileAndRun(withRuntimeMocks(Prelude + Source + Harness), Level, {},
                      true);
#if defined(__linux__) && defined(__x86_64__)
        // Exercise stdcall's actual stack cleanup, not only its spelling in
        // a 64-bit host projection where the compiler ignores the attribute.
        if (Arch == neverd::Arch::X86)
          compileAndRun(withRuntimeMocks(Prelude + Source + Harness), Level, {},
                        true, true);
#endif
      }

      // With headers enabled, a PDB may offer the same named definitions.
      // Asking for them would duplicate both the tags and their enumerators.
      Options.EmitIncludes = true;
      bool AskedForTypes = false;
      Options.RecordDefinitions =
          [&](const std::vector<neverd::TypeRef> &Types) {
            AskedForTypes = true;
            for (const auto &Type : Types)
              for (const char *Name : {"_crt_app_type", "_crt_argv_mode",
                                       "_exception", "_crt_console_app",
                                       "_onexit_table_t", "_tls_callback_type"})
                EXPECT_NE(Type->SourceName, Name);
            return neverd::CRecordDefinitions{};
          };
      std::string WithHeaders;
      llvm::raw_string_ostream HeaderOS(WithHeaders);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, HeaderOS, Options));
      EXPECT_TRUE(AskedForTypes);
      EXPECT_NE(WithHeaders.find("#include <corecrt_startup.h>"),
                std::string::npos);
      EXPECT_NE(WithHeaders.find("#include <math.h>"), std::string::npos);
      EXPECT_NE(WithHeaders.find("#include <process.h>"), std::string::npos);
    }
  }
}

TEST(LLVMCValues, WindowsCRTLocaleAndHandlerKeepTheirHeaderTypes) {
  for (const auto Arch : {neverd::Arch::X86, neverd::Arch::X64,
                          neverd::Arch::ARM, neverd::Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Arch));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
declare ptr @_set_invalid_parameter_handler(ptr)
declare i32 @__stdio_common_vfprintf(i64, ptr, ptr, ptr, ptr)
define ptr @exchange_handler(ptr %handler) {
  %previous = call ptr @_set_invalid_parameter_handler(ptr %handler)
  ret ptr %previous
}
define i32 @print_with_locale(ptr %stream, ptr %format, ptr %locale, ptr %args) {
  %result = call i32 @__stdio_common_vfprintf(i64 33, ptr %stream,
                                             ptr %format, ptr %locale, ptr %args)
  ret i32 %result
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    for (auto &Function : *Module)
      Function.setName(neverd::symbolOfCName(Function.getName(),
                                             neverd::BinaryFormat::COFF, Arch));
    Module->setDataLayout(Arch == neverd::Arch::X86 || Arch == neverd::Arch::ARM
                              ? "e-p:32:32-i64:64-n8:16:32"
                              : "e-p:64:64-i64:64-n8:16:32:64");
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = Arch;
    Options.Format = neverd::BinaryFormat::COFF;
    Options.EmitIncludes = false;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
    // Independent CRT declarations: void* is not a compatible locale
    // parameter type, and exchanging a handler returns a callable pointer.
    // Alias the fixture after including the host headers so it cannot
    // redeclare the Windows SDK types or override its runtime functions.
    const std::string Prelude = R"c(
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#define _locale_t fixture_locale_t
#define _invalid_parameter_handler fixture_invalid_handler
#define _set_invalid_parameter_handler fixture_set_handler
#define __stdio_common_vfprintf fixture_vfprintf
typedef struct fixture_locale { int value; } *_locale_t;
typedef void (*_invalid_parameter_handler)(const wchar_t *, const wchar_t *,
                                         const wchar_t *, unsigned int,
                                         uintptr_t);
_invalid_parameter_handler _set_invalid_parameter_handler(
    _invalid_parameter_handler);
int __stdio_common_vfprintf(uint64_t, FILE *, const char *, _locale_t, char *);
)c";
    const std::string Harness = R"c(
static _invalid_parameter_handler current_handler;
static unsigned handler_calls;
static FILE *expected_stream;
static const char *expected_format;
static char *expected_args;
_invalid_parameter_handler _set_invalid_parameter_handler(
    _invalid_parameter_handler value) {
  _invalid_parameter_handler previous = current_handler;
  current_handler = value;
  return previous;
}
static void previous_handler(const wchar_t *a, const wchar_t *b,
                             const wchar_t *c, unsigned int line,
                             uintptr_t reserved) {
  handler_calls += line == 17 && reserved == 29;
}
static void next_handler(const wchar_t *a, const wchar_t *b,
                         const wchar_t *c, unsigned int line,
                         uintptr_t reserved) {
  handler_calls += 2 * (line == 31 && reserved == 43);
}
int __stdio_common_vfprintf(uint64_t options, FILE *stream, const char *format,
                           _locale_t locale, char *args) {
  if (options != 33 || stream != expected_stream || format != expected_format ||
      args != expected_args || locale->value != 71)
    __builtin_trap();
  return locale->value + 1;
}
int main(void) {
  struct fixture_locale locale = {71};
  int stream_token;
  char args[] = "args";
  expected_stream = (FILE *)&stream_token;
  expected_format = "%d";
  expected_args = args;
  current_handler = previous_handler;
  void *previous = exchange_handler((void *)next_handler);
  if (previous != (void *)previous_handler || current_handler != next_handler)
    return 1;
  ((_invalid_parameter_handler)previous)(0, 0, 0, 17, 29);
  current_handler(0, 0, 0, 31, 43);
  return handler_calls != 3 ||
         print_with_locale(expected_stream, expected_format, &locale, args) != 72;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      // Execute the actual emitted C. Its scalar widths fit the host even
      // when the general wide-integer fixture's 129-bit probe does not.
      source_call_execution_test::compileAndRun(Prelude + Source + Harness,
                                                {Level, "-fsanitize=undefined",
                                                 "-fsanitize-trap=all",
                                                 "-Werror=uninitialized"});
  }
}

TEST(LLVMCValues, LocalRegisterImportPrototypesAgreeWithCalls) {
  for (const auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64})
    for (const auto Format :
         {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF,
          neverd::BinaryFormat::MachO})
      for (const bool Indirect : {false, true})
        for (const bool VoidResult : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Arch));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Indirect);
          SCOPED_TRACE(VoidResult);
          neverd::windows_qualified_test::Header Debug;
          Debug.Local = true;
          Debug.Nested = true;
          Debug.VoidResult = VoidResult;
          llvm::LLVMContext Context;
          llvm::SMDiagnostic Diagnostic;
          const std::string IR =
              std::string(Indirect
                              ? "@fixture_qualified = external global i8, "
                                "!neverd.data-symbol !0\n"
                              : "declare i64 @fixture_qualified(i64, i64)\n") +
              "define i64 @use_local(i64 %input, i64 %output) {\n"
              "  %result = call i64 @fixture_qualified(i64 %input, i64 "
              "%output)\n"
              "  ret i64 " +
              (VoidResult ? "0" : "%result") + "\n}\n!0 = !{}\n";
          auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
          ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
          Module->setDataLayout("e-p:64:64-i64:64-i128:128");
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          neverd::CEmitterOptions Options;
          Options.TheArch = Arch;
          Options.Format = Format;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(
              neverd::LLVMCEmitter().emit(*Module, Out, Options, &Debug));
          EXPECT_NE(Source.find(Debug.declaration()), std::string::npos)
              << Source;
          const std::string Definition =
              std::string("\n") + (VoidResult ? "void" : "const uint16_t *") +
              R"c( fixture_qualified(const uint16_t *const *input,
                                    volatile uint32_t *output) {
  if (**input != 0x1234 || *output != 41) __builtin_trap();
  *output = 42;
)c" + (VoidResult ? "" : "  return *input;\n") +
              R"c(}
int main(void) {
  const uint16_t value = 0x1234;
  const uint16_t *input = &value;
  uint32_t output = 41;
  uint64_t result = use_local((uint64_t)(uintptr_t)&input,
                              (uint64_t)(uintptr_t)&output);
  return output != 42 || result != )c" +
              (VoidResult ? "0" : "(uint64_t)(uintptr_t)&value") + ";\n}\n";
          for (const auto Optimization : {"-O0", "-O2"}) {
            compileAndRun(Source + Definition, Optimization, {}, true);
            if (::testing::Test::HasFailure())
              return;
          }
        }
}

class LocalScalarPrototype : public neverd::NullDebugContext {
public:
  neverd::FunctionSym Function;
  std::optional<neverd::FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    return Name == Function.Name ? std::optional(Function) : std::nullopt;
  }
};

TEST(LLVMCValues, LocalRegisterIntegerAndEmptyPrototypesExecute) {
  for (const auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64})
    for (const auto Format :
         {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF,
          neverd::BinaryFormat::MachO})
      for (const bool Indirect : {false, true})
        for (const bool Empty : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Arch));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Indirect);
          SCOPED_TRACE(Empty);
          LocalScalarPrototype Debug;
          auto &Function = Debug.Function;
          Function.Name = "fixture_scalar";
          Function.PrototypeLibrary = neverd::UserPrototypeLibrary.str();
          Function.ReturnType = Empty ? neverd::NdType::makeVoid()
                                      : neverd::NdType::makeInt(4, true);
          if (!Empty)
            Function.Params = {{"a", neverd::NdType::makeInt(1, true)},
                               {"b", neverd::NdType::makeInt(2, false)},
                               {"c", neverd::NdType::makeInt(4, false)}};
          Function.PortablePrototypeDeclaration =
              Empty
                  ? "void fixture_scalar(void)"
                  : "int32_t fixture_scalar(int8_t a, uint16_t b, uint32_t c)";
          const std::string Result = Empty ? "i64" : "i32";
          const std::string Parameters = Empty ? "" : "i64, i64, i64";
          const std::string IR =
              (Indirect ? "@fixture_scalar = external global i8, "
                          "!neverd.data-symbol !0\n"
                        : "declare " + Result + " @fixture_scalar(" +
                              Parameters + ")\n") +
              "define i64 @use_local() {\n  %result = call " + Result +
              " @fixture_scalar(" +
              (Empty ? "" : "i64 511, i64 114415, i64 6604705263") + ")\n" +
              (Empty ? "  ret i64 0\n"
                     : "  %wide = zext i32 %result to i64\n  ret i64 %wide\n") +
              "}\n!0 = !{}\n";
          llvm::LLVMContext Context;
          llvm::SMDiagnostic Diagnostic;
          auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
          ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
          Module->setDataLayout("e-p:64:64-i64:64-i128:128");
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          neverd::CEmitterOptions Options;
          Options.TheArch = Arch;
          Options.Format = Format;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(
              neverd::LLVMCEmitter().emit(*Module, Out, Options, &Debug));
          EXPECT_NE(Source.find(Function.PortablePrototypeDeclaration),
                    std::string::npos)
              << Source;
          Source += "\nstatic unsigned observed;\n";
          Source +=
              Empty
                  ? "void fixture_scalar(void) { ++observed; }\n"
                  : R"c(int32_t fixture_scalar(int8_t a, uint16_t b, uint32_t c) {
  if (a != -1 || b != 0xbeef || c != 0x89abcdefU) __builtin_trap();
  ++observed;
  return -7;
}
)c";
          Source += "int main(void) { uint64_t result = use_local(); "
                    "return observed != 1 || result != " +
                    std::string(Empty ? "0" : "(uint32_t)-7") + "; }\n";
          for (const auto Optimization : {"-O0", "-O2"}) {
            compileAndRun(Source, Optimization, {}, true);
            if (::testing::Test::HasFailure())
              return;
          }
        }
}

TEST(LLVMCValues, LocalRegisterPrototypesRejectIncompatibleCarriers) {
  enum class Mutation {
    MissingArgument,
    ExtraArgument,
    NarrowArgument,
    FloatingArgument,
    FloatingResult,
    NarrowSourceResult,
    LiveVoidResult,
    ExplicitEntry,
    NonPlatform,
    Fastcall,
    Thiscall,
    Variadic,
    PreserveLLVM
  };
  for (const auto Arch : {neverd::Arch::X64, neverd::Arch::AArch64})
    for (const auto Format :
         {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF,
          neverd::BinaryFormat::MachO})
      for (const bool Indirect : {false, true})
        for (const auto Change :
             {Mutation::MissingArgument, Mutation::ExtraArgument,
              Mutation::NarrowArgument, Mutation::FloatingArgument,
              Mutation::FloatingResult, Mutation::LiveVoidResult,
              Mutation::NarrowSourceResult, Mutation::ExplicitEntry,
              Mutation::NonPlatform, Mutation::Fastcall, Mutation::Thiscall,
              Mutation::Variadic, Mutation::PreserveLLVM}) {
          SCOPED_TRACE(static_cast<unsigned>(Arch));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Indirect);
          SCOPED_TRACE(static_cast<unsigned>(Change));
          neverd::windows_qualified_test::Header Header;
          Header.Local = true;
          Header.VoidResult = Change == Mutation::LiveVoidResult;
          LocalScalarPrototype Debug;
          Debug.Function = *Header.resolvePrototype("fixture_qualified");
          auto &Function = Debug.Function;
          if (Change == Mutation::NarrowSourceResult) {
            Function.ReturnType = neverd::NdType::makeInt(4, true);
            Function.PortablePrototypeDeclaration =
                "int32_t fixture_qualified(const uint16_t *input, "
                "volatile uint32_t *output)";
          }
          if (Change == Mutation::ExplicitEntry)
            Function.ParamEntryLocations.resize(Function.Params.size());
          Function.PlatformConvention = Change != Mutation::NonPlatform;
          Function.IsVariadic = Change == Mutation::Variadic;
          if (Change == Mutation::Fastcall)
            Function.CallConv = neverd::DebugCallConv::Fastcall;
          if (Change == Mutation::Thiscall)
            Function.CallConv = neverd::DebugCallConv::Thiscall;
          llvm::LLVMContext Context;
          llvm::Module Module("local-register-refusal", Context);
          Module.setDataLayout("e-p:64:64-i64:64-i128:128");
          llvm::IRBuilder<> Builder(Context);
          auto *ResultType = Change == Mutation::FloatingResult
                                 ? Builder.getDoubleTy()
                                 : Builder.getInt64Ty();
          llvm::Type *FirstType = Builder.getInt64Ty();
          if (Change == Mutation::NarrowArgument)
            FirstType = Builder.getInt32Ty();
          if (Change == Mutation::FloatingArgument)
            FirstType = Builder.getDoubleTy();
          auto *Type =
              Change == Mutation::NarrowSourceResult
                  ? llvm::FunctionType::get(
                        ResultType, {FirstType, Builder.getInt64Ty()}, false)
                  : llvm::FunctionType::get(ResultType, {FirstType}, true);
          llvm::Value *Callee;
          if (Indirect) {
            auto *Symbol =
                new llvm::GlobalVariable(Module, Builder.getInt8Ty(), false,
                                         llvm::GlobalValue::ExternalLinkage,
                                         nullptr, "fixture_qualified");
            Symbol->setMetadata("neverd.data-symbol",
                                llvm::MDNode::get(Context, {}));
            Callee = Symbol;
          } else {
            Callee =
                llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                       "fixture_qualified", Module);
          }
          auto *Caller = llvm::Function::Create(
              llvm::FunctionType::get(Builder.getInt64Ty(), {}, false),
              llvm::GlobalValue::ExternalLinkage, "use_local", Module);
          Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "", Caller));
          llvm::SmallVector<llvm::Value *, 3> Arguments{Builder.getInt64(7),
                                                        Builder.getInt64(9)};
          if (Change == Mutation::MissingArgument)
            Arguments.pop_back();
          if (Change == Mutation::ExtraArgument)
            Arguments.push_back(Builder.getInt64(11));
          if (Change == Mutation::NarrowArgument)
            Arguments[0] = Builder.getInt32(7);
          if (Change == Mutation::FloatingArgument)
            Arguments[0] = llvm::ConstantFP::get(Builder.getDoubleTy(), 7.0);
          auto *Call = Builder.CreateCall(Type, Callee, Arguments);
          Builder.CreateRet(Builder.CreateBitCast(Call, Builder.getInt64Ty()));
          ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
          neverd::CEmitterOptions Options;
          Options.TheArch = Arch;
          Options.Format = Format;
          Options.PreserveLLVMFunctionTypes = Change == Mutation::PreserveLLVM;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(
              neverd::LLVMCEmitter().emit(Module, Out, Options, &Debug));
          EXPECT_EQ(Source.find(Function.PortablePrototypeDeclaration),
                    std::string::npos)
              << Source;
          EXPECT_NE(Source.find("fixture_qualified("), std::string::npos)
              << Source;
          EXPECT_EQ(Source.find("return 0;"), std::string::npos) << Source;
          if (Change == Mutation::NarrowSourceResult) {
            // A supplied narrow source result cannot discard the upper
            // machine bits the caller still observes.
            Source += R"c(
uint64_t fixture_qualified(uint64_t input, uint64_t output) {
  if (input != 7 || output != 9) __builtin_trap();
  return UINT64_C(0x1234567800000007);
}
int main(void) { return use_local() != UINT64_C(0x1234567800000007); }
)c";
            for (const auto Optimization : {"-O0", "-O2"}) {
              compileAndRun(Source, Optimization, {}, true);
              if (::testing::Test::HasFailure())
                return;
            }
          }
        }
}

TEST(LLVMCValues, LocalRegisterPrototypeAgreementDoesNotDependOnCallOrder) {
  for (const bool BadFirst : {false, true}) {
    SCOPED_TRACE(BadFirst);
    llvm::LLVMContext Context;
    llvm::Module Module("local-register-call-order", Context);
    Module.setDataLayout("e-p:64:64-i64:64-i128:128");
    llvm::IRBuilder<> Builder(Context);
    auto *Type = llvm::FunctionType::get(Builder.getInt64Ty(), {}, true);
    auto *Callee = llvm::Function::Create(
        Type, llvm::GlobalValue::ExternalLinkage, "fixture_qualified", Module);
    auto *Caller = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt64Ty(), {}, false),
        llvm::GlobalValue::ExternalLinkage, "use_local", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "", Caller));
    llvm::Value *Result = nullptr;
    for (const bool Bad : {BadFirst, !BadFirst}) {
      llvm::SmallVector<llvm::Value *, 2> Arguments{Builder.getInt64(7)};
      if (!Bad)
        Arguments.push_back(Builder.getInt64(9));
      Result = Builder.CreateCall(Type, Callee, Arguments);
    }
    Builder.CreateRet(Result);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    neverd::windows_qualified_test::Header Debug;
    Debug.Local = true;
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.Format = neverd::BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options, &Debug));
    EXPECT_EQ(Source.find(Debug.declaration()), std::string::npos) << Source;
  }
}

TEST(LLVMCValues, ARuntimeRoutineReturningAFunctionPointerIsDeclared) {
  // msvcrt's _onexit takes and returns an _onexit_t, a function pointer,
  // which its declaration spells inside the function's declarator.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@_onexit = external global i8, !neverd.data-symbol !0
define i64 @register_handler(i64 %function) {
entry:
  %registered = call i64 @_onexit(i64 %function)
  ret i64 %registered
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::COFF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("extern int32_t (*_onexit(int32_t (*)(void)))(void);"),
            std::string::npos)
      << Source;
  EXPECT_NE(
      Source.find(
          "((uint64_t)(uintptr_t)_onexit((int32_t (*)(void))(uintptr_t)("),
      std::string::npos)
      << Source;
  Source += R"c(
int (*_onexit(int (*function)(void)))(void) { return function; }
static int seven(void) { return 7; }
int main(void) {
  return register_handler((uint64_t)(uintptr_t)seven) ==
                 (uint64_t)(uintptr_t)seven
             ? 0
             : 1;
}
)c";
  compileAndRun(withRuntimeMocks(Source), "-O0");
}

TEST(LLVMCValues, N32ImportNameRequiresTheCapturedWordToReachTheCall) {
  using namespace neverd;
  for (bool Little : {false, true})
    for (bool Volatile : {false, true})
      for (bool Replace : {false, true}) {
        SCOPED_TRACE(testing::Message() << Little << Volatile << Replace);
        llvm::LLVMContext Context;
        llvm::Module Module("captured_word", Context);
        Module.setDataLayout(Little ? "e-p:32:32" : "E-p:32:32");
        llvm::IRBuilder<> B(Context);
        auto *Storage = new llvm::GlobalVariable(
            Module, B.getInt8Ty(), false, llvm::GlobalValue::ExternalLinkage,
            nullptr, "__nd_data_0");
        auto *Signature = llvm::FunctionType::get(B.getInt64Ty(), {}, false);
        auto *Fn = llvm::Function::Create(Signature,
                                          llvm::GlobalValue::ExternalLinkage,
                                          "observe_slot", Module);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
        auto *Slot =
            B.CreateGEP(B.getInt8Ty(), Storage, B.getInt32(0x81002000));
        auto *Word = B.CreateLoad(B.getInt32Ty(), Slot);
        Word->setVolatile(Volatile);
        auto *Target =
            B.CreateIntToPtr(B.CreateSExt(Word, B.getInt64Ty()), B.getPtrTy());
        if (Replace)
          B.CreateStore(B.getInt32(0), Slot);
        B.CreateRet(B.CreateCall(Signature, Target));
        BinaryImage Image;
        Image.Arch = Little ? Arch::MIPS64N32EL : Arch::MIPS64N32;
        Image.Bits = Bitness::Bits32;
        Image.Format = BinaryFormat::ELF;
        Import Entry;
        Entry.Name = "dispatch";
        Entry.IATAddr = 0x81002000;
        Image.Imports.push_back(Entry);
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Image.Format;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, Options, nullptr, &Image));
        const bool Named =
            Source.find("return dispatch(") != std::string::npos ||
            Source.find("= dispatch(") != std::string::npos;
        EXPECT_EQ(Named, !Replace) << Source;
      }
}

TEST(LLVMCValues, RuntimeVariadicFramePointersTakeTheirDeclaredPointee) {
  using namespace neverd;
  for (unsigned Offset : {0u, 4u}) {
    SCOPED_TRACE(Offset);
    llvm::LLVMContext Context;
    llvm::Module Module("runtime_frame_pointer", Context);
    Module.setDataLayout("e-p:32:32");
    llvm::IRBuilder<> B(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), false),
        llvm::GlobalValue::ExternalLinkage, "observe_jump_buffer", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 96),
                                 nullptr, "frame");
    auto *End = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt32(80), "frame_end");
    auto *Member = B.CreateGEP(B.getInt8Ty(), End, B.getInt32(-72));
    B.CreateStore(B.getInt64(0), Member);
    auto *Buffer = B.CreateGEP(B.getInt8Ty(), Member, B.getInt32(Offset));
    auto *Last = B.CreateGEP(B.getInt8Ty(), Buffer, B.getInt32(60));
    B.CreateStore(B.getInt32(0), Last);
    auto Runtime = Module.getOrInsertFunction(
        "_setjmp3", llvm::FunctionType::get(
                        B.getInt32Ty(), {B.getPtrTy(), B.getInt32Ty()}, true));
    auto *Result = B.CreateCall(Runtime, {Buffer, B.getInt32(0)});
    auto *FirstValue = Offset
                           ? B.CreateLoad(B.getInt32Ty(), Buffer)
                           : B.CreateTrunc(B.CreateLoad(B.getInt64Ty(), Buffer),
                                           B.getInt32Ty());
    auto *LastValue = B.CreateLoad(B.getInt32Ty(), Last);
    B.CreateRet(B.CreateAdd(Result, B.CreateAdd(FirstValue, LastValue)));
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::COFF;
    Import Entry;
    Entry.Name = "_setjmp3";
    Image.Imports.push_back(Entry);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.EmitIncludes = false;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Output, Options, nullptr, &Image));
    const std::string Standalone =
        "#include <stdint.h>\ntypedef int jmp_buf[16];\n"
        "int _setjmp3(jmp_buf, int, ...);\n" +
        Source;
    source_call_execution_test::checkSyntax(
        Standalone,
        {"--target=i686-pc-windows-msvc", "-ffreestanding", "-Werror"});
#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
    const std::string Oracle = R"(
int _setjmp3(int *env, int count, ...) {
  if (count != 0) __builtin_trap();
  env[0] = 23;
  env[15] = 31;
  return -19;
}
int main(void) { return observe_jump_buffer() != 35; }
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Standalone + Oracle,
          {"-m32", Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
#else
    RecordProperty("native_i386_execution", "requires Linux x86");
#endif
  }
}

TEST(LLVMCValues, ARuntimeRoutineCalledDirectlyTakesItsPrototype) {
  // A routine the module declares and calls directly takes the runtime
  // tables' prototype, as one called through its import does, and the
  // arguments it declares: a register the code set for nothing is not one.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i64 @_onexit(i64, i64)
define i64 @register_handler(i64 %function) {
entry:
  %registered = call i64 @_onexit(i64 %function, i64 7)
  ret i64 %registered
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::COFF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("extern int32_t (*_onexit(int32_t (*)(void)))(void);"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("_onexit((int32_t (*)(void))(uintptr_t)(function)))"),
            std::string::npos)
      << Source;
  Source += R"c(
int (*_onexit(int (*function)(void)))(void) { return function; }
static int seven(void) { return 7; }
int main(void) {
  return register_handler((uint64_t)(uintptr_t)seven) ==
                 (uint64_t)(uintptr_t)seven
             ? 0
             : 1;
}
)c";
  compileAndRun(withRuntimeMocks(Source), "-O0");
}

TEST(LLVMCValues, COFFGuardDispatchTailRequiresTheSameSlotAndLoad) {
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64-i64:64-n8:16:32:64-S128"
@__nd_data_2000 = external global i64
@__nd_data_2008 = external global i64
declare void @effect()
define i64 @dispatch_word() !neverd.rewrite.source-identity !0 {
  %v = load i64, ptr @__nd_data_2000, align 8
  %p = inttoptr i64 %v to ptr
  %r = call i64 %p()
  ret i64 %r
}
!0 = !{i32 1, i64 12288}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Size = Data.FileSz = 16;
  Data.Data.resize(Data.Size);
  Image.Segments.push_back(Data);
  Segment Code;
  Code.VA = 0x3000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {0xff, 0x25, 0xfa, 0xef, 0xff, 0xff};
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(Code);
  ASSERT_TRUE(Image.recordRuntimeCallablePointerSlot(
      Data.VA, RuntimeCallablePointerSlotKind::GuardCFDispatch));
  auto &Frame = Image.ExceptionMetadata.Functions.emplace_back();
  Frame.CodeRange = {0x3000, 0x3006};
  Frame.Encoding = ExceptionEncoding::X64UnwindV1;
  Image.ExceptionMetadata.rebuildIndex();
  CEmitterOptions Options;
  Options.Format = Image.Format;
  Options.TheArch = Image.Arch;
  auto Check = [&](bool Expected) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Image));
    EXPECT_EQ(llvm::StringRef(Source).contains("jmpq *%c0(%%rip)"), Expected)
        << Source;
    if (Expected) {
      EXPECT_NE(Source.find("extern uint64_t off_2000;"), std::string::npos)
          << Source;
      EXPECT_NE(Source.find("uint64_t dispatch_word(void);"), std::string::npos)
          << Source;
      EXPECT_NE(Source.find("\"i\"(&off_2000)"), std::string::npos) << Source;
    }
  };
  Check(true);
  auto &Block = Module->getFunction("dispatch_word")->front();
  auto &Load = llvm::cast<llvm::LoadInst>(Block.front());
  Load.setOperand(0, Module->getGlobalVariable("__nd_data_2008"));
  Check(false);
  Load.setOperand(0, Module->getGlobalVariable("__nd_data_2000"));
  Load.setAtomic(llvm::AtomicOrdering::Acquire);
  Check(false);
  Load.setAtomic(llvm::AtomicOrdering::NotAtomic);
  Frame.PrologueSize = 1;
  Check(false);
  Frame.PrologueSize = 0;
  llvm::IRBuilder<> B(Block.getTerminator());
  B.CreateCall(Module->getFunction("effect"));
  Check(false);
}

TEST(LLVMCValues, COFFRegisterThunkRequiresEntrySeedAndNoOtherEffects) {
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i64 @seed() memory(none) "neverd.source.unknown-value"
declare i64 @second() "neverd.source.unknown-value"
declare void @effect()
define i64 @forward_word() !neverd.rewrite.source-identity !0 {
  %v = call i64 @seed()
  %p = inttoptr i64 %v to ptr
  %r = call i64 %p()
  %unused = call i64 @second()
  ret i64 %r
}
!0 = !{i32 1, i64 4096}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Segment Code;
  Code.VA = 0x1000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {0x20, 0x01, 0x1f, 0xd6};
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(Code);
  auto &Frame = Image.ExceptionMetadata.Functions.emplace_back();
  Frame.CodeRange = {0x1000, 0x1004};
  Frame.Encoding = ExceptionEncoding::ARM64Unpacked;
  Frame.UnwindOperations.emplace_back().Kind = UnwindOperationKind::End;
  Image.ExceptionMetadata.rebuildIndex();
  CEmitterOptions Options;
  Options.Format = Image.Format;
  Options.TheArch = Image.Arch;
  auto Check = [&](bool Expected) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Image));
    EXPECT_EQ(llvm::StringRef(Source).contains("__attribute__((naked))"),
              Expected)
        << Source;
    EXPECT_EQ(llvm::StringRef(Source).contains("__asm__(\"br x9\")"), Expected)
        << Source;
    if (Expected)
      EXPECT_NE(Source.find("uint64_t forward_word(void);"), std::string::npos)
          << Source;
  };
  Check(true);
  auto &Text = Image.Segments.front();
  Text.Data[0] = 0x40;
  Check(false);
  Text.Data[0] = 0x20;
  Text.Flags = SegmentFlags::Readable;
  Check(false);
  Text.Flags = Code.Flags;
  Frame.UnwindOperations.front().Kind = UnwindOperationKind::AllocateStack;
  Check(false);
  Frame.UnwindOperations.front().Kind = UnwindOperationKind::End;
  auto &Block = Module->getFunction("forward_word")->front();
  auto &Seed = llvm::cast<llvm::CallInst>(Block.front());
  Seed.setCalledFunction(Module->getFunction("second"));
  Check(false);
  Seed.setCalledFunction(Module->getFunction("seed"));
  llvm::IRBuilder<> B(Block.getTerminator());
  B.CreateCall(Module->getFunction("effect"));
  Check(false);
}

TEST(LLVMCValues, Win32PreciseMathRequiresOneFloatingRegisterAndAnExactImport) {
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare !neverd.rewrite.source-identity !0 i64 @_libm_sse2_exp_precise(i128)
define i64 @apply_exp(i128 %x) {
  %r = call i64 @_libm_sse2_exp_precise(i128 %x), !neverd.argument-banks !1
  ret i64 %r
}
!0 = !{i32 1, i64 20480}
!1 = !{i32 0, i32 1}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Imports.push_back(
      {"api-ms-win-crt-math-l1-1-0.dll", "_libm_sse2_exp_precise", 0, 0x5000});
  CEmitterOptions Options;
  Options.Format = Image.Format;
  Options.TheArch = Image.Arch;
  auto Check = [&](bool Expected) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Image));
    EXPECT_EQ(llvm::StringRef(Source).contains(
                  "__asm__(\"__libm_sse2_exp_precise\")"),
              Expected)
        << Source;
    EXPECT_EQ(llvm::StringRef(Source).contains("__attribute__((vectorcall))"),
              Expected);
    if (!Expected)
      return;
    source_call_execution_test::checkSyntax(
        Source, {"--target=i686-pc-windows-msvc", "-ffreestanding"});
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__)) &&        \
    defined(__SSE2__)
    // Clang decorates a 16-byte vectorcall argument with @@16 on ELF.
    // Swap XMM0's two halves and complement them. Neither stack words
    // nor an integer result buffer can satisfy the register contract.
    Source += R"(
__asm__(".pushsection .text\n"
        "\"__libm_sse2_exp_precise@@16\":\n"
        "pshufd $0x4e, %xmm0, %xmm0\n"
        "pcmpeqd %xmm1, %xmm1\n"
        "pxor %xmm1, %xmm0\n"
        "ret\n"
        ".popsection\n");
int main(void) {
  const uint64_t high = 0x1020304050607080ULL;
  unsigned _BitInt(128) bits = (unsigned _BitInt(128))high << 64;
  return apply_exp(bits | 0x1122334455667788ULL) != ~high;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, false, /*NativeI386=*/true, {}, {},
                    {"-mno-sse"});
#endif
  };
  Check(true);
  Image.Imports.front().IsDelayImport = true;
  Check(false);
  Image.Imports.front().IsDelayImport = false;
  Image.Imports.push_back({"other.dll", "_libm_sse2_exp_precise", 0, 0x6000});
  Check(false);
  Image.Imports.pop_back();
  Image.Imports.front().IATAddr = 0x6000;
  Check(false);
  Image.Imports.front().IATAddr = 0x5000;
  auto &Call = Module->getFunction("apply_exp")->getEntryBlock().front();
  Call.setMetadata("neverd.argument-banks", nullptr);
  Check(false);
}

TEST(LLVMCValues, AWeakImportIsDeclaredWeak) {
  // An ELF _init calls __gmon_start__ only where profiling linked it: the
  // weak reference's address is null otherwise, and the program links.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@__gmon_start__ = extern_weak global [0 x i8], !neverd.data-symbol !0
define i64 @init_profiling() {
entry:
  %absent = icmp eq i64 ptrtoint (ptr @__gmon_start__ to i64), 0
  br i1 %absent, label %done, label %start
start:
  %started = call i64 @__gmon_start__()
  br label %done
done:
  %result = phi i64 [ 0, %entry ], [ 1, %start ]
  ret i64 %result
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("extern __attribute__((weak)) void "
                        "__gmon_start__(void);"),
            std::string::npos)
      << Source;
#if !defined(__ELF__)
  // This fixture emits ELF's undefined-weak contract. Mach-O requires a
  // weak_import declaration, so its native linker cannot execute this oracle.
  GTEST_SKIP() << "requires native ELF undefined-weak linkage";
#endif
  Source += R"c(
int main(void) {
  init_profiling();
  return 0;
}
)c";
  compileAndRun(Source, "-O0");
}

TEST(LLVMCValues, ADefinitionOfALibraryRoutinesNameTakesItsAddress) {
  // The image's own copy of a C library routine, as MinGW's atexit, is not
  // the routine its header declares.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define i32 @atexit(i64 %function) !neverd.rewrite.source-identity !0 {
entry:
  %low = trunc i64 %function to i32
  ret i32 %low
}
define i32 @register_exit(i64 %function) {
entry:
  %result = call i32 @atexit(i64 %function)
  ret i32 %result
}
!0 = !{i32 1, i64 4198400}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("/* atexit */\n"), std::string::npos) << Source;
  EXPECT_NE(Source.find(" atexit_401000(uint64_t function) {"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("atexit_401000(function)"), std::string::npos)
      << Source;
  Source += R"(
#include <stdlib.h>
int main(void) { return register_exit(7) == 7 ? 0 : 1; }
)";
  compileAndRun(Source, "-O0");
}

TEST(LLVMCValues, SelectedIntegerLiteralsKeepTheirWidthBeforeIntToPtr) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64-i64:64-n8:16:32:64-S128"
define ptr @selected_address(i32 %which) {
entry:
  %one = icmp eq i32 %which, 1
  %two = icmp eq i32 %which, 2
  %other = select i1 %one, i64 124, i64 88
  %size = select i1 %two, i64 104, i64 %other
  %address = inttoptr i64 %size to ptr
  ret ptr %address
}
define i64 @selected_word(i32 %which) {
entry:
  %set = icmp ne i32 %which, 0
  %value = select i1 %set, i64 -1, i64 2147483648
  ret i64 %value
}
define ptr @selected_folded(i32 %which) {
entry:
  %set = icmp ne i32 %which, 0
  %wide = zext i32 532480 to i64
  %next = add i64 %wide, 4096
  %value = select i1 %set, i64 %next, i64 %wide
  %address = inttoptr i64 %value to ptr
  ret ptr %address
}
define i8 @selected_slot(i32 %which) {
entry:
  %frame = alloca [32 x i8], align 16
  %slot = getelementptr i8, ptr %frame, i64 16
  store i8 72, ptr %frame
  store i8 31, ptr %slot
  %set = icmp ne i32 %which, 0
  %address = select i1 %set, ptr %slot, ptr %frame
  %value = load i8, ptr %address
  ret i8 %value
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source = R"(
#if defined(__clang__)
#pragma clang diagnostic error "-Wint-to-void-pointer-cast"
#pragma clang diagnostic error "-Wpointer-type-mismatch"
#elif defined(__GNUC__)
#pragma GCC diagnostic error "-Wint-to-pointer-cast"
#endif
)";
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Stream, Options)) << Source;
  Source += R"(
int main(void) {
  return (uintptr_t)selected_address(0) != 88 ||
         (uintptr_t)selected_address(1) != 124 ||
         (uintptr_t)selected_address(2) != 104 ||
         selected_word(0) != UINT64_C(2147483648) ||
         selected_word(1) != UINT64_MAX ||
         (uintptr_t)selected_folded(0) != 532480 ||
         (uintptr_t)selected_folded(1) != 536576 ||
         selected_slot(0) != 72 || selected_slot(1) != 31;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

TEST(LLVMCValues, ACastBetweenAnIntegerAndAPointerConverts) {
  // A volatile read keeps its own name, which a cast of the value reads
  // through; a cast between an integer and a pointer still converts it.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define i64 @first_byte(ptr %bytes) {
entry:
  %byte = load i8, ptr %bytes
  %wide = zext i8 %byte to i64
  ret i64 %wide
}
define i64 @read_through(ptr %slot) {
entry:
  %address = load volatile i64, ptr %slot
  %bytes = inttoptr i64 %address to ptr
  %value = call i64 @first_byte(ptr %bytes)
  ret i64 %value
}
define i64 @eight_past(ptr %slot) {
entry:
  %loaded = load volatile ptr, ptr %slot
  %integer = ptrtoint ptr %loaded to i64
  %sum = add i64 %integer, 8
  ret i64 %sum
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("first_byte((void*)("), std::string::npos) << Source;
  Source += R"(
int main(void) {
  static unsigned char bytes[16] = {42};
  uint64_t word = (uint64_t)(uintptr_t)bytes;
  void *pointer = bytes;
  return read_through(&word) == 42 &&
                 eight_past(&pointer) == (uint64_t)(uintptr_t)bytes + 8
             ? 0
             : 1;
}
)";
  compileAndRun(Source, "-O0");
}

TEST(LLVMCValues, AMinGWRoutineTheProgramLinksTakesItsAddress) {
  // A Windows program links its own copies of mingw-w64 routines its
  // headers declare, as __mingw_printf; another format's headers do not.
  const char *IR = R"(
define i32 @__mingw_printf(i64 %format) !neverd.rewrite.source-identity !0 {
entry:
  %low = trunc i64 %format to i32
  ret i32 %low
}
define i32 @say(i64 %text) {
entry:
  %count = call i32 @__mingw_printf(i64 %text)
  ret i32 %count
}
!0 = !{i32 1, i64 5368713216}
)";
  for (const neverd::BinaryFormat Format :
       {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    neverd::CEmitterOptions Options;
    Options.Format = Format;
    Options.TheArch = neverd::Arch::X64;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
    const bool Windows = Format == neverd::BinaryFormat::COFF;
    EXPECT_EQ(Source.find("__mingw_printf_140001000(") != std::string::npos,
              Windows)
        << Source;
    EXPECT_EQ(Source.find(" __mingw_printf(") != std::string::npos, !Windows)
        << Source;
  }
}

TEST(LLVMCValues, AWholeModulesMainTakesItsAddress) {
  // C holds a function named main to the parameters and result it gives
  // main, where a program's main has those its code has.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define i64 @main(i32 %count, ptr %vector) !neverd.rewrite.source-identity !0 {
entry:
  %wide = zext i32 %count to i64
  ret i64 %wide
}
define i64 @start_program() {
entry:
  %status = call i64 @main(i32 7, ptr null)
  ret i64 %status
}
!0 = !{i32 1, i64 4198400}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find(" main_401000(uint32_t count, "), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find(" main("), std::string::npos) << Source;
  Source += R"(
int main(void) { return start_program() == 7 ? 0 : 1; }
)";
  compileAndRun(Source, "-O0");
}

TEST(LLVMCValues, ACalleeThatReturnsNothingLeavesItsResultUndefined) {
  // A definition whose result is settled as none prints as returning void:
  // a call nothing reads is a statement, and a read of what it left is
  // zero, as an undefined value's is.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@total = global i64 0
define i64 @add_to_total(i64 %amount) !neverd.function.returns-no-value !0 {
entry:
  %old = load i64, ptr @total
  %new = add i64 %old, %amount
  store i64 %new, ptr @total
  ret i64 %new
}
define i64 @add_twice() {
entry:
  %unread = call i64 @add_to_total(i64 2)
  %read = call i64 @add_to_total(i64 3)
  %plus = add i64 %read, 1
  ret i64 %plus
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("void add_to_total("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("= add_to_total("), std::string::npos) << Source;
  EXPECT_NE(Source.find(", (uint64_t)0)"), std::string::npos) << Source;
  Source += R"(
int main(void) { return add_twice() == 1 ? 0 : 1; }
)";
  compileAndRun(Source, "-O0");
}

// The loop carries the result of a void call solely to a void return.
// Drop the unused copies, not the call or the live induction variable.
TEST(LLVMCValues, AReturnOnlyJoinOfAVoidCallNeedsNoCopy) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@count = global i64 0
declare i64 @missing() "neverd.source.unknown-value"
define i64 @bump(i64 %x) !neverd.function.returns-no-value !0 {
entry:
  %old = load i64, ptr @count
  %new = add i64 %old, %x
  store i64 %new, ptr @count
  ret i64 %new
}
define i64 @walk(i64 %n) !neverd.function.returns-no-value !0 {
entry:
  %absent = call i64 @missing()
  br label %head
head:
  %carry = phi i64 [ %absent, %entry ], [ %back, %latch ]
  %i = phi i64 [ 0, %entry ], [ %next, %latch ]
  %skip = icmp ult i64 %i, 3
  br i1 %skip, label %latch.skip, label %work
work:
  %r = call i64 @bump(i64 %i)
  br label %latch
latch.skip:
  br label %latch
latch:
  %back = phi i64 [ %carry, %latch.skip ], [ %r, %work ]
  %next = add i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %head
exit:
  ret i64 %back
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("    bump(i"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("carry"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("back"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  Source += R"(
int main(void) {
  walk(6);
  return count == 3 + 4 + 5 ? 0 : 1;
}
)";
  compileAndRun(Source, "-O0");
}

// A conditional prints the blocks it alone enters inside its braces, in
// function order. A block outside them that follows one of those blocks in
// the function does not follow it in C: here the test of the count goes on
// at `bb_15` when the count is one, laid out right after it but outside the
// braces. Before, the test fell into the next block inside them, `bb_21`.
TEST(LLVMCValues, ABracedBlockJumpsToABlockOutsideItsBraces) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i32 @__neverd_source_unknown_i32() "neverd.source.unknown-value"
define i64 @settle(i64 %count, ptr %out, i1 %bad0, i1 %direct, i1 %bad2, i1 %skip, i1 %later, i1 %unnamed, i1 %quiet, i1 %short) {
entry:
  br i1 %bad0, label %bad, label %bb_1
bb_1:
  br i1 %direct, label %bb_3, label %bb_2
bb_2:
  br i1 %bad2, label %bad, label %bb_3
bb_3:
  br i1 %skip, label %bb_23, label %bb_4
bb_4:
  br i1 %later, label %bb_12, label %bb_5
bb_5:
  br i1 %unnamed, label %bb_25, label %bb_5.to.bb_6
bb_5.to.bb_6:
  br label %bb_6
bb_12.to.bb_6:
  br label %bb_6
bb_6:
  br i1 %quiet, label %bb_22, label %bb_7
bb_7:
  br i1 %short, label %bb_20, label %bb_8
bb_8:
  br label %bb_9
bb_22.to.bb_9:
  br label %bb_9
bb_9:
  br i1 %quiet, label %bb_11, label %bb_10
bb_10:
  br label %bb_11
bb_11:
  ret i64 1
bb_12:
  br i1 %unnamed, label %bb_12.to.bb_6, label %bb_13
bb_13:
  br i1 %quiet, label %bb_13.to.bb_16, label %bb_14
bb_14:
  %notone = icmp ne i64 %count, 1
  br i1 %notone, label %bb_14.to.bb_24, label %bb_14.to.bb_15
bb_14.to.bb_15:
  %unknown = call i32 @__neverd_source_unknown_i32()
  br label %bb_15
bb_25.to.bb_15:
  br label %bb_15
bb_15:
  br label %bb_16
bb_13.to.bb_16:
  br label %bb_16
bad.to.bb_16:
  br label %bb_16
bb_23.to.bb_16:
  br label %bb_16
bb_16:
  br label %bb_17
bb_17:
  ret i64 0
bad:
  br i1 %quiet, label %bad.to.bb_16, label %bb_19
bb_19:
  br label %bb_17
bb_20:
  br label %bb_21
bb_22.to.bb_21:
  br label %bb_21
bb_21:
  store i64 7, ptr %out, align 8
  br label %bb_9
bb_22:
  br i1 %short, label %bb_22.to.bb_21, label %bb_22.to.bb_9
bb_23:
  br i1 %quiet, label %bb_23.to.bb_16, label %bb_23.to.bb_24
bb_14.to.bb_24:
  br label %bb_24
bb_23.to.bb_24:
  br label %bb_24
bb_24:
  br label %bb_17
bb_25:
  br i1 %short, label %bb_25.to.bb_15, label %bb_26
bb_26:
  br label %bb_17
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source += R"(
int main(void) {
  uint64_t out = 0;
  if (settle(1, &out, 0, 1, 0, 0, 1, 0, 0, 0) != 0 || out != 0)
    return 1;
  if (settle(2, &out, 0, 1, 0, 0, 1, 0, 0, 0) != 0 || out != 0)
    return 2;
  return settle(1, &out, 0, 1, 0, 0, 0, 0, 0, 1) == 1 && out == 7 ? 0 : 3;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

// An edge that skips the entire region also owns a copy of the shared
// call. Copies printed inside the braces cannot execute on that edge.
TEST(LLVMCValues, OuterSkipStillReachesADuplicatedCallTail) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i32 @step(i32)
declare void @finish()
declare i32 @unlock()
define i32 @route(i32 %n) {
entry:
  %active = icmp sge i32 %n, 0
  br i1 %active, label %guard, label %out
out:
  %r = call i32 @unlock()
  ret i32 %r
guard:
  %empty = icmp eq i32 %n, 0
  br i1 %empty, label %first, label %body
body:
  %v = call i32 @step(i32 0)
  %again = icmp eq i32 %v, 0
  br i1 %again, label %work, label %next
test:
  %w = call i32 @step(i32 1)
  %stop = icmp eq i32 %w, 0
  br i1 %stop, label %second, label %next
next:
  %x = call i32 @step(i32 2)
  %done = icmp eq i32 %x, 0
  br i1 %done, label %third, label %work
work:
  %y = call i32 @step(i32 3)
  %check = icmp eq i32 %y, 0
  br i1 %check, label %next, label %test
first:
  br label %tail
second:
  br label %tail
third:
  br label %tail
tail:
  call void @finish()
  br label %out
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"(
static unsigned path, calls;
uint32_t step(uint32_t site) {
    calls = calls * 10 + site + 1;
    return site == 3 ? path & 2 : site == 0 ? path & 1 : 0;
}
void finish(void) { calls = calls * 10 + 5; }
uint32_t unlock(void) { return calls = calls * 10 + 6; }
int main(void) {
    if (route(-1) != 6) return 1;
    calls = 0;
    if (route(0) != 56) return 2;
    for (path = 0; path < 4; ++path) {
        calls = 0;
        unsigned expected = path & 1 ? 1356 : path & 2 ? 14256 : 14356;
        if (route(1) != expected || calls != expected) return 3;
    }
    return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

// The last conditional in a braced arm can fall through to a shared
// destination. Closing the braces must not send it to the other arm.
TEST(LLVMCValues, ConditionalExitKeepsItsSharedFallthrough) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define i32 @measure(i32 %n) {
  ret i32 %n
}
define i32 @classify(i32 %n) {
entry:
  %later = icmp ugt i32 %n, 41
  br i1 %later, label %special, label %pair
pair:
  %hit = icmp ugt i32 %n, 39
  br i1 %hit, label %accept, label %small
small:
  %value = call i32 @measure(i32 %n)
  %miss = icmp ugt i32 %value, 1
  br i1 %miss, label %reject, label %accept
accept:
  ret i32 1
reject:
  ret i32 0
special:
  %extra = icmp eq i32 %n, 50
  br i1 %extra, label %accept, label %reject
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"(
int main(void) {
  for (unsigned n = 0; n < 64; ++n)
    if (classify(n) != (n <= 1 || n == 40 || n == 41 || n == 50))
      return 1;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

// Store forwarding proves that each frame read below reads one stored value
// and drops the frame's stores. A read the writer also names as a frame slot
// printed that slot, which no statement assigned since its store was
// dropped; every forwarded read now prints the value it forwards.
TEST(LLVMCValues, AForwardedFrameReadPrintsTheStoredValue) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@constants = global [32 x i8] zeroinitializer
declare i64 @allocate(i64, i64)
define void @copy_constants() {
frame_setup:
  %frame = alloca [128 x i8], align 16
  %frame_end = getelementptr inbounds i8, ptr %frame, i64 64
  %entry_sp = ptrtoint ptr %frame_end to i64
  br label %body
body:
  %sp = sub i64 %entry_sp, 64
  %first = load volatile i128, ptr @constants, align 1
  %second = load volatile i128, ptr getelementptr inbounds ([32 x i8], ptr @constants, i64 0, i64 16), align 1
  %high = add i64 %sp, 48
  %high_slot = inttoptr i64 %high to ptr
  store i128 %first, ptr %high_slot, align 1
  %low = add i64 %sp, 32
  %low_slot = inttoptr i64 %low to ptr
  store i128 %second, ptr %low_slot, align 1
  %memory = call i64 @allocate(i64 32, i64 8)
  %none = icmp eq i64 %memory, 0
  br i1 %none, label %done, label %copy
copy:
  %low_again = add i64 %sp, 32
  %low_read = inttoptr i64 %low_again to ptr
  %second_again = load i128, ptr %low_read, align 1
  %high_again = add i64 %low_again, 16
  %high_read = inttoptr i64 %high_again to ptr
  %first_again = load i128, ptr %high_read, align 1
  %to_first = inttoptr i64 %memory to ptr
  store i128 %first_again, ptr %to_first, align 1
  %second_address = add i64 %memory, 16
  %to_second = inttoptr i64 %second_address to ptr
  store i128 %second_again, ptr %to_second, align 1
  br label %done
done:
  ret void
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_EQ(Source.find("var_m"), std::string::npos) << Source;
  Source += R"(
static unsigned char copied[32];
uint64_t allocate(uint64_t size, uint64_t alignment) {
  (void)size;
  (void)alignment;
  return (uint64_t)(uintptr_t)copied;
}
int main(void) {
  for (int i = 0; i < 32; ++i)
    constants[i] = (uint8_t)(i + 1);
  copy_constants();
  for (int i = 0; i < 32; ++i)
    if (copied[i] != (unsigned char)(i + 1))
      return 1;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

// A function that returns nothing spills its argument's integer to the
// frame and passes the reloaded copy on, which store forwarding prints as
// that integer. The integer otherwise reaches only the dropped spill and the
// return the function does not make, so the void-return chain dropped it as
// well: the call passed a variable nothing assigned. The forwarded read's
// users now count as the integer's.
TEST(LLVMCValues, AValueAForwardedReadPrintsStaysAssigned) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i64 @inner(ptr)
define i64 @drop(ptr "neverd.source.pointer_parameter"="[[\22ptr\22,8,false,\22\22],[\22void\22,0,false,\22\22]]" %arg0) !neverd.function.returns-no-value !0 {
frame_setup:
  %frame = alloca [112 x i8], align 16
  %frame_end = getelementptr inbounds i8, ptr %frame, i64 32
  %entry_sp = ptrtoint ptr %frame_end to i64
  br label %body
body:
  %object = ptrtoint ptr %arg0 to i64
  %sp = sub i64 %entry_sp, 32
  %slot = add i64 %sp, 8
  %slot_ptr = inttoptr i64 %slot to ptr
  store i64 %object, ptr %slot_ptr, align 1
  %tag = load i64, ptr %arg0, align 1
  %err = icmp ne i64 %tag, 0
  br i1 %err, label %release, label %done
done:
  %x0 = phi i64 [ %call, %release ], [ %object, %body ]
  ret i64 %x0
release:
  %slot_again = add i64 %sp, 8
  %slot_read = inttoptr i64 %slot_again to ptr
  %spilled = load i64, ptr %slot_read, align 1
  %box = inttoptr i64 %spilled to ptr
  %call = call i64 @inner(ptr %box)
  br label %done
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source += R"(
static void *seen;
uint64_t inner(void *box) {
  seen = box;
  return 0;
}
int main(void) {
  uint64_t object[2] = {1, 0};
  drop(object);
  if (seen != (void *)object)
    return 1;
  seen = 0;
  object[0] = 0;
  drop(object);
  return seen == 0 ? 0 : 2;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

TEST(LLVMCValues, ReloadedFieldGuardSurvivesAnInterveningCall) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i32 @IsKind(ptr)
define i32 @reload_guard(i64 %self) {
entry:
  %home = alloca i64
  %first = alloca i64
  %second = alloca i64
  store i64 %self, ptr %home
  %addr1 = add i64 %self, 8
  %ptr1 = inttoptr i64 %addr1 to ptr
  %value1 = load i64, ptr %ptr1
  store i64 %value1, ptr %first
  %snapshot1 = load i64, ptr %first
  %zero1 = icmp eq i64 %snapshot1, 0
  br i1 %zero1, label %done, label %check
check:
  %old = load i64, ptr %first
  %oldptr = inttoptr i64 %old to ptr
  %kind = call i32 @IsKind(ptr %oldptr)
  %is_kind = icmp ne i32 %kind, 0
  br i1 %is_kind, label %retest, label %done
retest:
  %base = load i64, ptr %home
  %addr2 = add i64 %base, 8
  %ptr2 = inttoptr i64 %addr2 to ptr
  %value2 = load i64, ptr %ptr2
  store i64 %value2, ptr %second
  %snapshot2 = load i64, ptr %second
  %zero2 = icmp eq i64 %snapshot2, 0
  br i1 %zero2, label %done, label %again
again:
  %new = load i64, ptr %second
  %newptr = inttoptr i64 %new to ptr
  %kind2 = call i32 @IsKind(ptr %newptr)
  ret i32 %kind2
done:
  ret i32 0
}
define i32 @reload_guard_call_before_test(i64 %self) {
entry:
  %address = add i64 %self, 8
  %pointer = inttoptr i64 %address to ptr
  %first = load i64, ptr %pointer
  %oldptr = inttoptr i64 %first to ptr
  call i32 @IsKind(ptr %oldptr)
  %nonzero = icmp ne i64 %first, 0
  br i1 %nonzero, label %retest, label %done
retest:
  %second = load i64, ptr %pointer
  %nonzero2 = icmp ne i64 %second, 0
  br i1 %nonzero2, label %again, label %done
again:
  %newptr = inttoptr i64 %second to ptr
  %kind = call i32 @IsKind(ptr %newptr)
  ret i32 %kind
done:
  ret i32 0
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source += R"(
static uint64_t object[2];
static unsigned calls;
uint32_t IsKind(void *p) {
  ++calls;
  object[1] = 0;
  return p != 0 ? 1 : 17;
}
int main(void) {
  object[1] = 0;
  if (reload_guard((uintptr_t)object) || calls) return 1;
  object[1] = (uintptr_t)object;
  if (reload_guard((uintptr_t)object) || calls != 1) return 2;
  object[1] = (uintptr_t)object;
  calls = 0;
  if (reload_guard_call_before_test((uintptr_t)object) || calls != 1) return 3;
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, SpecializedCallTailUsesTheIncomingObjectOnEachEdge) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare void @work_a()
declare void @work_b()
declare void @destroy_one(ptr)
declare void @release_name()
define void @cleanup_tail(i1 %flag) {
entry:
  %slot = alloca ptr
  %object_a = alloca i64
  %object_b = alloca i64
  store i64 11, ptr %object_a
  store i64 22, ptr %object_b
  br i1 %flag, label %arm_a, label %arm_b
arm_a:
  call void @work_a()
  store ptr %object_a, ptr %slot
  br label %tail
arm_b:
  call void @work_b()
  store ptr %object_b, ptr %slot
  br label %tail
tail:
  %selected = load ptr, ptr %slot
  call void @destroy_one(ptr %selected)
  br label %epi
epi:
  call void @release_name()
  ret void
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, {}));
  Source += R"(
#include <string.h>
static unsigned events;
static uint64_t selected;
void work_a(void) { events = events * 10 + 1; }
void work_b(void) { events = events * 10 + 2; }
void destroy_one(void *p) {
  memcpy(&selected, p, sizeof(selected));
  events = events * 10 + 3;
}
void release_name(void) { events = events * 10 + 4; }
int main(void) {
  cleanup_tail(0);
  if (events != 234 || selected != 22) return 1;
  events = 0;
  cleanup_tail(1);
  if (events != 134 || selected != 11) return 2;
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, ConstantHomesStayInitializedAcrossRepeatedDiamonds) {
  llvm::LLVMContext Context;
  llvm::Module Module("constant-home-diamonds", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "constant_diamonds", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
  llvm::Value *Home = B.CreateAlloca(Word);
  B.CreateStore(B.getInt64(7), Home);
  for (unsigned I = 0; I < 20; ++I) {
    auto *Next = B.CreateAlloca(Word);
    auto *Left = llvm::BasicBlock::Create(Context, "left", Function);
    auto *Join = llvm::BasicBlock::Create(Context, "join", Function);
    auto *Right = llvm::BasicBlock::Create(Context, "right", Function);
    B.CreateCondBr(B.CreateICmpNE(Function->getArg(0), B.getInt64(0)), Left,
                   Right);
    for (auto *Arm : {Left, Right}) {
      B.SetInsertPoint(Arm);
      B.CreateStore(B.CreateLoad(Word, Home), Next);
      B.CreateBr(Join);
    }
    B.SetInsertPoint(Join);
    Home = Next;
  }
  B.CreateRet(B.CreateLoad(Word, Home));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, {}));
  Source += "\nint main(void) { return constant_diamonds(0) != 7 || "
            "constant_diamonds(1) != 7; }\n";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, LargeMutableFieldHomesKeepEveryObservedAssignment) {
  llvm::LLVMContext Context;
  llvm::Module Module("bounded-field-defaults", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  const unsigned Large =
      2 * neverd::limits::backend::kLLVMCFieldDefaultShapeWork;
  for (unsigned Rounds : {3u, Large}) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(
            Word, {llvm::PointerType::getUnqual(Context), Word}, false),
        llvm::GlobalValue::ExternalLinkage,
        Rounds == Large ? "large_field_defaults" : "small_field_defaults",
        Module);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Home = B.CreateAlloca(Word);
    auto *Sum = B.CreateAlloca(Word);
    llvm::SmallVector<llvm::AllocaInst *, 8> Unread;
    for (unsigned I = 0; I < 8; ++I)
      Unread.push_back(B.CreateAlloca(Word));
    B.CreateStore(B.getInt64(0), Sum);
    for (unsigned I = 0; I < Rounds; ++I) {
      auto *Field = llvm::BasicBlock::Create(Context, "field", Function);
      auto *Join = llvm::BasicBlock::Create(Context, "join", Function);
      auto *Default = llvm::BasicBlock::Create(Context, "default", Function);
      auto *Bit = B.CreateAnd(B.CreateLShr(Function->getArg(1), I % 64), 1);
      B.CreateCondBr(B.CreateICmpNE(Bit, B.getInt64(0)), Field, Default);
      B.SetInsertPoint(Field);
      auto *Address = B.CreateGEP(Word, Function->getArg(0), B.getInt64(1));
      B.CreateStore(B.CreateLoad(Word, Address), Home);
      B.CreateBr(Join);
      B.SetInsertPoint(Default);
      B.CreateStore(B.getInt64(7), Home);
      B.CreateBr(Join);
      B.SetInsertPoint(Join);
      for (auto *Slot : Unread)
        B.CreateStore(B.getInt64(I + 1), Slot);
      B.CreateStore(
          B.CreateAdd(B.CreateLoad(Word, Sum), B.CreateLoad(Word, Home)), Sum);
    }
    B.CreateRet(B.CreateLoad(Word, Sum));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
  Source += "\n#define LARGE_ROUNDS " + std::to_string(Large) + R"(
int main(void) {
  const uint64_t patterns[]={0,1,2,UINT64_MAX,UINT64_C(0x12870fed5432abcd)};
  const uint64_t values[]={0,9,UINT64_MAX,UINT64_C(0xfedcba9876543210)};
  for(unsigned p=0;p<sizeof(patterns)/sizeof(*patterns);++p)
    for(unsigned v=0;v<sizeof(values)/sizeof(*values);++v) {
      uint64_t record[]={19,values[v],23}, small=0, large=0;
      for(unsigned i=0;i<LARGE_ROUNDS;++i) {
        uint64_t term=((patterns[p]>>(i%64))&1)?record[1]:7;
        large+=term; if(i<3) small+=term;
      }
      if(small_field_defaults(record,patterns[p])!=small) return 1;
      if(large_field_defaults(record,patterns[p])!=large) return 2;
      if(record[0]!=19 || record[1]!=values[v] || record[2]!=23) return 3;
    }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, LargeMutableHomesKeepSnapshotsAcrossAliasedWrites) {
  llvm::LLVMContext Context;
  llvm::Module Module("bounded-storage-uses", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  const unsigned Large = 2 * neverd::limits::backend::kLLVMCStorageUseQueryWork;
  for (unsigned Rounds : {3u, Large}) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Pointer, Pointer, Word}, false),
        llvm::GlobalValue::ExternalLinkage,
        Rounds == Large ? "large_home_snapshot" : "small_home_snapshot",
        Module);
    llvm::IRBuilder<llvm::NoFolder> B(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Home = B.CreateAlloca(Word);
    auto *Sum = B.CreateAlloca(Word);
    B.CreateStore(B.CreateLoad(Word, Function->getArg(0)), Home);
    B.CreateStore(B.getInt64(0), Sum);
    for (unsigned I = 0; I < Rounds; ++I) {
      auto *Before = B.CreateLoad(Word, Home);
      if (I == Rounds / 2)
        B.CreateStore(Function->getArg(2), Function->getArg(1));
      B.CreateStore(B.CreateAdd(Before, B.getInt64(1)), Home);
      B.CreateStore(B.CreateAdd(B.CreateLoad(Word, Sum), Before), Sum);
    }
    B.CreateRet(B.CreateXor(B.CreateLoad(Word, Sum), B.CreateLoad(Word, Home)));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
  Source += "\n#define LARGE_ROUNDS " + std::to_string(Large) + R"(
static uint64_t expected_snapshot(uint64_t value, unsigned rounds) {
  uint64_t sum=0;
  for(unsigned i=0;i<rounds;++i) sum+=value++;
  return sum^value;
}
int main(void) {
  const uint64_t values[]={0,9,UINT64_MAX,UINT64_C(0xfedcba9876543210)};
  for(unsigned v=0;v<sizeof(values)/sizeof(*values);++v)
    for(unsigned alias=0;alias<2;++alias) {
      uint64_t replacement=values[v]^UINT64_C(0x123456789abcdef0);
      uint64_t source=values[v], other=23;
      if(small_home_snapshot(&source,alias?&source:&other,replacement)!=
         expected_snapshot(values[v],3)) return 1;
      if(source!=(alias?replacement:values[v]) ||
         other!=(alias?23:replacement)) return 2;
      source=values[v]; other=23;
      if(large_home_snapshot(&source,alias?&source:&other,replacement)!=
         expected_snapshot(values[v],LARGE_ROUNDS)) return 3;
      if(source!=(alias?replacement:values[v]) ||
         other!=(alias?23:replacement)) return 4;
    }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, LargeConditionFeedGraphsKeepBothControlOutcomes) {
  llvm::LLVMContext Context;
  llvm::Module Module("bounded-branch-feeds", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  const unsigned Large =
      neverd::limits::backend::kLLVMCBranchFeedQueryWork / 2 + 8;
  for (unsigned Rounds : {3u, Large}) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word, Word}, false),
        llvm::GlobalValue::ExternalLinkage,
        Rounds == Large ? "large_condition_feed" : "small_condition_feed",
        Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Chain = llvm::BasicBlock::Create(Context, "chain", Function);
    auto *Taken = llvm::BasicBlock::Create(Context, "taken", Function);
    auto *Other = llvm::BasicBlock::Create(Context, "other", Function);
    llvm::IRBuilder<llvm::NoFolder> B(Entry);
    B.CreateCondBr(B.CreateICmpNE(Function->getArg(1), B.getInt64(0)), Taken,
                   Chain);
    B.SetInsertPoint(Chain);
    llvm::Value *Value = Function->getArg(0);
    for (unsigned I = 0; I < Rounds; ++I)
      Value = B.CreateXor(B.CreateAdd(Value, B.getInt64(I + 1)),
                          B.getInt64((I % 17) + 19));
    B.CreateCondBr(B.CreateICmpULT(Value, B.getInt64(UINT64_C(1) << 63)), Taken,
                   Other);
    B.SetInsertPoint(Taken);
    B.CreateRet(B.getInt64(17));
    B.SetInsertPoint(Other);
    B.CreateRet(B.getInt64(29));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
  Source += "\n#define LARGE_ROUNDS " + std::to_string(Large) + R"(
static uint64_t expected_condition(uint64_t value, unsigned rounds) {
  for(unsigned i=0;i<rounds;++i) value=(value+i+1)^((i%17)+19);
  return value<(UINT64_C(1)<<63)?17:29;
}
int main(void) {
  const uint64_t values[]={0,UINT64_MAX,UINT64_C(0x7ffffffffffff000),
                           UINT64_C(0x8000000000001000)};
  for(unsigned v=0;v<sizeof(values)/sizeof(*values);++v)
    for(unsigned force=0;force<2;++force) {
      if(small_condition_feed(values[v],force)!=
         (force?17:expected_condition(values[v],3))) return 1;
      if(large_condition_feed(values[v],force)!=
         (force?17:expected_condition(values[v],LARGE_ROUNDS))) return 2;
    }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, FrameFreeCarrierGraphsKeepEveryExternalMemoryUpdate) {
  llvm::LLVMContext Context;
  llvm::Module Module("frame-free-carriers", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(
          Word, {llvm::PointerType::getUnqual(Context), Word}, false),
      llvm::GlobalValue::ExternalLinkage, "carrier_updates", Module);
  llvm::IRBuilder<llvm::NoFolder> B(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Home = B.CreateAlloca(Word);
  B.CreateStore(B.CreatePtrToInt(Function->getArg(0), Word), Home);
  constexpr unsigned Rounds = 256;
  for (unsigned I = 0; I < Rounds; ++I) {
    auto *Address = B.CreateIntToPtr(B.CreateLoad(Word, Home), B.getPtrTy());
    auto *Before = B.CreateLoad(Word, Address);
    auto *Next = B.CreateXor(B.CreateAdd(Before, B.getInt64(I + 1)),
                             Function->getArg(1));
    B.CreateStore(Next, Address);
    B.CreateStore(B.CreateAdd(B.CreateLoad(Word, Home), B.getInt64(0)), Home);
  }
  B.CreateRet(B.CreateLoad(Word, Function->getArg(0)));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
  Source += "\n#define CARRIER_ROUNDS " + std::to_string(Rounds) + R"(
int main(void) {
  const uint64_t values[]={0,9,UINT64_MAX,UINT64_C(0xfedcba9876543210)};
  const uint64_t masks[]={0,1,UINT64_MAX,UINT64_C(0x8000000000000000)};
  for(unsigned v=0;v<sizeof(values)/sizeof(*values);++v)
    for(unsigned m=0;m<sizeof(masks)/sizeof(*masks);++m) {
      uint64_t words[]={19,values[v],23}, expected=values[v];
      for(unsigned i=0;i<CARRIER_ROUNDS;++i) expected=(expected+i+1)^masks[m];
      if(carrier_updates(words+1,masks[m])!=expected) return 1;
      if(words[0]!=19 || words[1]!=expected || words[2]!=23) return 2;
    }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, LateNoReturnArmDoesNotConsumeTheSkippedReturn) {
  // The no-return block is laid out last but is printed inside the
  // guard. Its sibling owns a return distinct from the shared exit.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare void @llvm.trap()
    define void @guard_failure() noreturn {
      call void @llvm.trap()
      unreachable
    }
    define i32 @guard_work(i32 %val) {
      ret i32 %val
    }
    define i32 @guard_value(i1 %skip, i1 %bad, i1 %first, i1 %second) {
    entry:
      br i1 %skip, label %early, label %check
    check:
      br i1 %bad, label %failure, label %pick
    pick:
      %a = call i32 @guard_work(i32 41)
      br i1 %first, label %other, label %choose
    choose:
      %b = call i32 @guard_work(i32 %a)
      br i1 %second, label %other, label %done
    done:
      %value = phi i32 [ %b, %choose ], [ 59, %other ]
      %value2 = call i32 @guard_work(i32 %value)
      ret i32 %value2
    early:
      ret i32 0
    other:
      br label %done
    failure:
      call void @guard_failure() noreturn
      unreachable
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Output, Options));
  ASSERT_NE(Source.find("return 0;"), std::string::npos) << Source;
  ASSERT_NE(Source.find("    guard_failure();"), std::string::npos) << Source;
  Source += R"(
int main(void) {
  for (unsigned x = 0; x < 2; ++x)
    for (unsigned y = 0; y < 2; ++y) {
      if (guard_value(1, 1, x, y) != 0) return 1;
      if (guard_value(0, 0, x, y) != (x || y ? 59 : 41)) return 2;
    }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, ReorderedConditionalBlocksRetainEveryExit) {
  for (bool SharedReturn : {false, true})
    for (bool ReverseArms : {false, true})
      for (bool EarlyDispatch : {false, true})
        for (bool PreserveTypes : {false, true}) {
          SCOPED_TRACE(SharedReturn);
          SCOPED_TRACE(ReverseArms);
          SCOPED_TRACE(EarlyDispatch);
          SCOPED_TRACE(PreserveTypes);
          std::string IR = R"(
            target datalayout = "e-p:64:64"
            define i64 @guarded_read(i1 %skip, i1 %read, ptr %out) {
            entry:
              br label %guard
            dispatch:
              br i1 %read, label %loaded, label %stored
            guard:
              br i1 %skip, label %done, label %dispatch
            stored:
              store i64 41, ptr %out
              STORE_EXIT
            loaded:
              %value = load i64, ptr %out
              ret i64 %value
            done:
              ret i64 23
            }
          )";
          IR.replace(IR.find("STORE_EXIT"),
                     llvm::StringRef("STORE_EXIT").size(),
                     SharedReturn ? "br label %loaded" : "ret i64 17");
          llvm::LLVMContext Context;
          llvm::SMDiagnostic Diagnostic;
          auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
          ASSERT_TRUE(Module);
          auto *Function = Module->getFunction("guarded_read");
          llvm::BasicBlock *Dispatch = nullptr;
          llvm::BasicBlock *Guard = nullptr;
          for (auto &Block : *Function) {
            if (Block.getName() == "dispatch")
              Dispatch = &Block;
            if (Block.getName() == "guard")
              Guard = &Block;
          }
          ASSERT_TRUE(Dispatch && Guard);
          if (!EarlyDispatch)
            Dispatch->moveAfter(Guard);
          if (ReverseArms)
            llvm::cast<llvm::CondBrInst>(Dispatch->getTerminator())
                ->swapSuccessors();
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          neverd::CEmitterOptions Options;
          Options.PreserveLLVMFunctionTypes = PreserveTypes;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Output, Options));
          Source += "\n#define SHARED_RETURN " + std::to_string(SharedReturn) +
                    "\n#define REVERSE_ARMS " + std::to_string(ReverseArms) +
                    R"(
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_MAX, UINT64_C(0xfedcba9876543210)};
  for (unsigned skip = 0; skip != 2; ++skip)
    for (unsigned read = 0; read != 2; ++read)
      for (unsigned i = 0; i != sizeof(values) / sizeof(*values); ++i) {
        uint64_t words[] = {19, values[i], 29};
        int loads = REVERSE_ARMS ? !read : read;
        uint64_t expected = skip ? 23 : loads ? values[i] : SHARED_RETURN ? 41 : 17;
        if (guarded_read(skip, read, words + 1) != expected) return 1;
        if (words[1] != (skip || loads ? values[i] : 41)) return 2;
        if (words[0] != 19 || words[2] != 29) return 3;
      }
  if (guarded_read(1, 0, 0) != 23 || guarded_read(1, 1, 0) != 23) return 4;
  return 0;
}
)";
          for (const char *Level : {"-O0", "-O2"})
            compileAndRun(Source, Level, {}, true);
        }
}

TEST(LLVMCValues, CursorLoopsKeepHeaderEffectsAndEntryLabels) {
  for (bool HeaderEffects : {false, true})
    for (bool ReloadCurrent : {false, true})
      for (bool ReorderBlocks : {false, true})
        for (bool PreserveTypes : {false, true}) {
          SCOPED_TRACE(HeaderEffects);
          SCOPED_TRACE(ReloadCurrent);
          SCOPED_TRACE(ReorderBlocks);
          SCOPED_TRACE(PreserveTypes);
          std::string IR = R"(
          target datalayout = "e-p:64:64"
          declare void @record_cursor(i64)
          define i64 @cursor_loop(i64 %limit, i1 %run, ptr %out, ptr %seen) {
          entry:
            %cursor = alloca i64
            store i64 0, ptr %cursor
            br i1 %run, label %header, label %early
          header:
            %current = load i64, ptr %cursor
            HEADER_EFFECTS
            %more = icmp ult i64 %current, %limit
            br i1 %more, label %body, label %exit
          body:
            store i64 %current, ptr %out
            br label %latch
          latch:
            %next = add i64 %current, 1
            store i64 %next, ptr %cursor
            br label %header
          exit:
            ret i64 %current
          early:
            ret i64 19
          }
        )";
          IR.replace(IR.find("HEADER_EFFECTS"),
                     llvm::StringRef("HEADER_EFFECTS").size(),
                     HeaderEffects ? "call void @record_cursor(i64 %current)\n"
                                     "store i64 %current, ptr %seen"
                                   : "");
          if (ReloadCurrent) {
            auto Replace = [&](llvm::StringRef Before, llvm::StringRef After) {
              auto At = IR.find(Before.str());
              ASSERT_NE(At, std::string::npos);
              IR.replace(At, Before.size(), After.str());
            };
            Replace("store i64 %current, ptr %out",
                    "%body_current = load i64, ptr %cursor\n"
                    "store i64 %body_current, ptr %out");
            Replace("%next = add i64 %current, 1",
                    "%latch_current = load i64, ptr %cursor\n"
                    "%next = add i64 %latch_current, 1");
            Replace("ret i64 %current",
                    "%exit_current = load i64, ptr %cursor\n"
                    "ret i64 %exit_current");
          }
          llvm::LLVMContext Context;
          llvm::SMDiagnostic Diagnostic;
          auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
          ASSERT_TRUE(Module);
          auto *Function = Module->getFunction("cursor_loop");
          if (ReorderBlocks) {
            Function->back().moveAfter(&Function->getEntryBlock());
            for (auto &Block : *Function)
              if (Block.getName() == "exit") {
                Block.moveAfter(&Function->getEntryBlock());
                break;
              }
          }
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          neverd::CEmitterOptions Options;
          Options.PreserveLLVMFunctionTypes = PreserveTypes;
          std::string Source;
          llvm::raw_string_ostream Output(Source);
          ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Output, Options));
          Source +=
              "\n#define HEADER_EFFECTS " + std::to_string(HeaderEffects) + R"(
static uint64_t visits, trace;
void record_cursor(uint64_t value) {
  ++visits;
  trace = trace * UINT64_C(31) + value;
}
int main(void) {
  for (uint64_t limit = 0; limit < 8; ++limit)
    for (unsigned run = 0; run != 2; ++run) {
      uint64_t out = 71, seen = 73, expected_trace = 0;
      visits = trace = 0;
      uint64_t result = cursor_loop(limit, run, &out, &seen);
      if (result != (run ? limit : 19)) return 1;
      if (out != (run && limit ? limit - 1 : 71)) return 2;
      if (seen != (HEADER_EFFECTS && run ? limit : 73)) return 3;
      if (visits != (HEADER_EFFECTS && run ? limit + 1 : 0)) return 4;
      if (HEADER_EFFECTS && run)
        for (uint64_t i = 0; i <= limit; ++i)
          expected_trace = expected_trace * UINT64_C(31) + i;
      if (trace != expected_trace) return 5;
    }
  return 0;
}
)";
          for (const char *Level : {"-O0", "-O2"})
            compileAndRun(Source, Level, {}, true);
        }
}

TEST(LLVMCValues, LargeLoopProjectionPreservesAliasedObservations) {
  llvm::LLVMContext Context;
  llvm::Module Module("loop-projection", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(
          B.getInt64Ty(), {B.getPtrTy(), B.getPtrTy(), B.getInt64Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "projected_loop", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
  constexpr unsigned Steps = 96;
  llvm::SmallVector<llvm::BasicBlock *> Headers, Odd, Even;
  for (unsigned I = 0; I < Steps; ++I) {
    Headers.push_back(llvm::BasicBlock::Create(Context, "header", Function));
    Odd.push_back(llvm::BasicBlock::Create(Context, "odd", Function));
    Even.push_back(llvm::BasicBlock::Create(Context, "even", Function));
  }
  auto *Latch = llvm::BasicBlock::Create(Context, "latch", Function);
  auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
  B.SetInsertPoint(Entry);
  auto *Home = B.CreateAlloca(B.getInt64Ty());
  auto *Pass = B.CreateAlloca(B.getInt64Ty());
  B.CreateStore(Function->getArg(2), Home);
  B.CreateStore(B.getInt64(0), Pass);
  B.CreateBr(Headers.front());
  for (unsigned I = 0; I < Steps; ++I) {
    auto *Next = I + 1 == Steps ? Latch : Headers[I + 1];
    B.SetInsertPoint(Headers[I]);
    auto *Before = B.CreateLoad(B.getInt64Ty(), Function->getArg(0));
    auto *Value = B.CreateLoad(B.getInt64Ty(), Home);
    B.CreateStore(B.CreateXor(Before, Value), Function->getArg(1));
    B.CreateCondBr(
        B.CreateICmpNE(B.CreateAnd(Value, B.getInt64(1)), B.getInt64(0)),
        Odd[I], Even[I]);
    B.SetInsertPoint(Odd[I]);
    B.CreateStore(B.CreateAdd(Value, B.getInt64(I + 1)), Home);
    B.CreateStore(B.CreateAdd(Before, B.getInt64(I + 3)), Function->getArg(0));
    B.CreateBr(Next);
    B.SetInsertPoint(Even[I]);
    B.CreateStore(B.CreateXor(Value, B.getInt64(I + 7)), Home);
    B.CreateStore(B.CreateXor(Before, B.getInt64(I + 5)), Function->getArg(0));
    B.CreateBr(Next);
  }
  B.SetInsertPoint(Latch);
  auto *Count = B.CreateAdd(B.CreateLoad(B.getInt64Ty(), Pass), B.getInt64(1));
  B.CreateStore(Count, Pass);
  B.CreateCondBr(B.CreateICmpULT(Count, B.getInt64(2)), Headers.front(), Exit);
  B.SetInsertPoint(Exit);
  B.CreateRet(B.CreateLoad(B.getInt64Ty(), Home));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Output(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Output, Options));
  Source += "\n#define PROJECTION_STEPS " + std::to_string(Steps) + R"(
static uint64_t reference_loop(uint64_t *p, uint64_t *q, uint64_t value) {
  for(unsigned pass=0;pass<2;++pass)
    for(unsigned i=0;i<PROJECTION_STEPS;++i) {
      uint64_t before=*p;
      *q=before^value;
      if(value&1) { value+=i+1; *p=before+i+3; }
      else { value^=i+7; *p=before^(i+5); }
    }
  return value;
}
int main(void) {
  const uint64_t seeds[]={0,1,UINT64_MAX,UINT64_C(0x8000000000000000)};
  for(unsigned s=0;s<sizeof(seeds)/sizeof(*seeds);++s)
    for(unsigned alias=0;alias<2;++alias) {
      uint64_t actual[]={seeds[s]^23,19}, expected[]={actual[0],actual[1]};
      if(projected_loop(actual,actual+(alias?0:1),seeds[s])!=
         reference_loop(expected,expected+(alias?0:1),seeds[s])) return 1;
      if(actual[0]!=expected[0] || actual[1]!=expected[1]) return 2;
    }
  return 0;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, PreservedIndirectCallsKeepSignatureAndABI) {
  for (auto Convention : {llvm::CallingConv::C, llvm::CallingConv::Win64,
                          llvm::CallingConv::X86_64_SysV}) {
    SCOPED_TRACE(Convention);
    llvm::LLVMContext C;
    llvm::Module M("indirect-call-abi", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *Type =
        llvm::FunctionType::get(B.getInt64Ty(),
                                {B.getInt8Ty(), B.getInt32Ty(), B.getInt64Ty(),
                                 B.getInt64Ty(), B.getInt64Ty()},
                                false);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, "call_pointer", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    auto *Call =
        B.CreateCall(Type, Fn->getArg(0),
                     {B.getInt8(0xf1), B.getInt32(0x87654321),
                      B.getInt64(UINT64_C(0x8000000000000017)), B.getInt64(29),
                      B.getInt64(UINT64_C(0xfedcba9876543210))});
    Call->setCallingConv(Convention);
    B.CreateRet(Call);
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    const char *Attribute = Convention == llvm::CallingConv::Win64
                                ? "__attribute__((ms_abi)) "
                            : Convention == llvm::CallingConv::X86_64_SysV
                                ? "__attribute__((sysv_abi)) "
                                : "";
    if (*Attribute) {
      // Win64's portable spelling is a macro on the pointer declarator;
      // the independent callee below still uses the compiler's attribute.
      const char *Spelling = Convention == llvm::CallingConv::Win64
                                 ? "__neverd_ms_abi *"
                                 : Attribute;
      EXPECT_NE(Text.find(Spelling), std::string::npos) << Text;
    }
    // An independently written callee makes wrong widths, register assignment,
    // stack arguments and repeated calls observable. The fifth Win64 argument
    // is passed on the stack, while SysV passes it in a register.
    const std::string Program = Text + "\nstatic unsigned calls;\nuint64_t " +
                                Attribute +
                                R"(target(uint8_t a, uint32_t b, uint64_t c,
                              uint64_t d, uint64_t e) {
  ++calls;
  if (a != 0xf1 || b != UINT32_C(0x87654321) ||
      c != UINT64_C(0x8000000000000017) || d != 29 ||
      e != UINT64_C(0xfedcba9876543210)) return 0;
  return UINT64_C(0xdeadbeef80000001);
}
int main(void) {
  return call_pointer((void *)target) != UINT64_C(0xdeadbeef80000001) ||
         calls != 1;
}
)";
    if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() ==
        llvm::Triple::x86_64)
      for (const char *Level : {"-O0", "-O2"})
        compileAndRun(Program, Level);
  }
}

TEST(LLVMCValues, IndirectCallsReadEachPointerAtItsOriginalLoad) {
  llvm::LLVMContext C;
  llvm::SMDiagnostic Diag;
  auto M = llvm::parseAssemblyString(R"(
define i64 @saved_table(ptr %object, i64 %replacement, i64 %x) {
  %base = load i64, ptr %object
  store i64 %replacement, ptr %object
  %address = add i64 %base, 8
  %slot = inttoptr i64 %address to ptr
  %target = load i64, ptr %slot
  %callee = inttoptr i64 %target to ptr
  %result = call i64 %callee(i64 %x)
  ret i64 %result
}
define i64 @saved_method(ptr %object, i64 %replacement, i64 %x) {
  %base = load i64, ptr %object
  %address = add i64 %base, 8
  %slot = inttoptr i64 %address to ptr
  %target = load i64, ptr %slot
  store i64 %replacement, ptr %slot
  %callee = inttoptr i64 %target to ptr
  %result = call i64 %callee(i64 %x)
  ret i64 %result
}
)",
                                     Diag, C);
  ASSERT_TRUE(M);
  M->setDataLayout("e-p:64:64");
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*M, OS, {}));
  Source += R"(
static uint64_t first(uint64_t x) { return x+7; }
static uint64_t second(uint64_t x) { return x+9; }
int main(void) {
  uint64_t a[2] = {0,(uintptr_t)first}, b[2] = {0,(uintptr_t)second};
  uint64_t obj = (uintptr_t)a;
  if (saved_table(&obj,(uintptr_t)b,1)!=8 || obj!=(uintptr_t)b) return 1;
  if (saved_method(&obj,(uintptr_t)first,1)!=10 || b[1]!=(uintptr_t)first) return 2;
  return 0;
}
)";
  for (auto Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, PreservedIndirectChainsKeepLoadsStoresAndCapturedTargets) {
  llvm::LLVMContext C;
  llvm::SMDiagnostic Diag;
  auto M = llvm::parseAssemblyString(R"(
declare void @replace_target(ptr)
define i64 @captured(ptr %holder, ptr %snapshot, i64 %x) {
  %base = load i64, ptr %holder, align 1
  %address = add i64 %base, 24
  %slot = inttoptr i64 %address to ptr
  %target = load i64, ptr %slot, align 1
  store i64 %target, ptr %snapshot, align 1
  call void @replace_target(ptr %slot)
  %nonnull = icmp ne i64 %target, 0
  br i1 %nonnull, label %invoke, label %empty
invoke:
  %callee = inttoptr i64 %target to ptr
  %result = call i64 %callee(i64 %x)
  ret i64 %result
empty:
  ret i64 0
}
)",
                                     Diag, C);
  ASSERT_TRUE(M);
  M->setDataLayout("e-p:64:64");
  auto Print = [&] {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    M->print(OS, nullptr);
    return Text;
  };
  auto Before = Print();
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  Options.UseUnalignedPointers = true;
  Options.ScalarPointers =
      neverd::CEmitterOptions::ScalarPointerSpelling::AliasTypes;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*M, OS, Options));
  EXPECT_EQ(Print(), Before);
  M->getFunction("captured")->setName("reference");
  auto Reference = Print();
  Source += R"(
#include <string.h>
extern uint64_t reference(void *,void *,uint64_t);
static unsigned mode,calls;
static uint64_t trace;
static uint64_t first(uint64_t x) { ++calls;trace=x*131;return x^0xa987654321ULL; }
static uint64_t second(uint64_t x) { ++calls;trace=x*37;return x+0x192837465ULL; }
void replace_target(void *p) {
 uint64_t target=mode ? 0 : (uintptr_t)second;
 memcpy(p,&target,8);
}
int main(void) {
 for(unsigned k=0;k<1024;k++) {
  unsigned char object[48],saved[48],holder[16],a[16],b[16];
  memset(object,0x63,sizeof(object));memset(holder,0x19,sizeof(holder));
  memset(a,0x57,sizeof(a));memcpy(b,a,sizeof(a));
  unsigned off=k&7;mode=(k/8)&1;
  uint64_t base=(uintptr_t)(object+off);
  uint64_t target=k%3==0 ? 0 : k%3==1 ? (uintptr_t)first : (uintptr_t)second;
  memcpy(holder+off,&base,8);memcpy(object+off+24,&target,8);
  uint64_t x=UINT64_C(0xfedcba9876543210)*k;
  calls=0;trace=0;uint64_t ra=reference(holder+off,a+off,x),ta=trace;unsigned ca=calls;
  memcpy(saved,object,sizeof(object));memcpy(object+off+24,&target,8);
  calls=0;trace=0;uint64_t rb=captured(holder+off,b+off,x);
  if(ra!=rb || ta!=trace || ca!=calls || memcmp(a,b,sizeof(a)) || memcmp(object,saved,sizeof(object))) return 1;
  uint64_t snapshot;memcpy(&snapshot,b+off,8);if(snapshot!=target) return 2;
 }
 return 0;
}
)";
  for (auto Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, Reference, true);
}

TEST(LLVMCValues, PreservedIndirectVoidCallHasExplicitEmptyPrototype) {
  llvm::LLVMContext C;
  llvm::Module M("indirect-void-call", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "call_void_pointer", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  B.CreateCall(llvm::FunctionType::get(B.getVoidTy(), false), Fn->getArg(0));
  B.CreateRetVoid();
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
  EXPECT_NE(Text.find("(*)(void)"), std::string::npos) << Text;
  const auto Program = Text + R"(
static unsigned calls;
void target(void) { ++calls; }
int main(void) { call_void_pointer((void *)target); return calls != 1; }
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Program, Level);
}

TEST(LLVMCValues, PreservedIndirectCallRejectsUnknownConvention) {
  llvm::LLVMContext C;
  llvm::Module M("indirect-unsupported-abi", C);
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "call_unknown_abi", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Call = B.CreateCall(llvm::FunctionType::get(B.getInt64Ty(), false),
                            Fn->getArg(0));
  Call->setCallingConv(llvm::CallingConv::Fast);
  B.CreateRet(Call);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  EXPECT_THROW(neverd::LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
}

TEST(LLVMCValues, PreservedIndirectCallsKeepNarrowReturns) {
  for (unsigned Bits : {8u, 16u, 32u}) {
    SCOPED_TRACE(Bits);
    llvm::LLVMContext C;
    llvm::Module M("indirect-narrow-return", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy(), B.getInt64Ty()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "call_narrow", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    auto *Call = B.CreateCall(
        llvm::FunctionType::get(B.getIntNTy(Bits), {B.getInt64Ty()}, false),
        Fn->getArg(0), {Fn->getArg(1)});
    B.CreateRet(B.CreateZExt(Call, B.getInt64Ty()));
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    const auto Program = Text + "\nuint" + std::to_string(Bits) +
                         "_t target(uint64_t x) { return (uint" +
                         std::to_string(Bits) +
                         "_t)(x ^ UINT64_C(0x87654321fedcba98)); }\n" + R"(
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_MAX, UINT64_C(1) << 63};
  for (unsigned i = 0; i < 4; ++i)
    if (call_narrow((void *)target, values[i]) != (uint64_t)target(values[i]))
      return 1;
  return 0;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Program, Level);
  }
}

TEST(LLVMCValues, BoundedLibraryVarargsKeepTheirDeclaredCarrierTypes) {
  for (unsigned Case = 0; Case != 4; ++Case) {
    const bool Unsigned = Case & 1;
    const bool Pointer = Case & 2;
    SCOPED_TRACE(Case);
    llvm::LLVMContext Context;
    llvm::Module Module("bounded-library-varargs", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    const std::string Name = Unsigned ? "prctl" : "syscall";
    auto *Fixed = Unsigned ? Builder.getInt32Ty() : Builder.getInt64Ty();
    auto *Imported = llvm::Function::Create(
        llvm::FunctionType::get(Fixed, {Fixed}, true),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    auto *Caller = llvm::Function::Create(
        llvm::FunctionType::get(
            Builder.getInt64Ty(),
            {Pointer ? static_cast<llvm::Type *>(Builder.getPtrTy())
                     : Builder.getInt64Ty()},
            false),
        llvm::GlobalValue::ExternalLinkage, "bounded_call", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
    auto *Call = Builder.CreateCall(
        Imported,
        {llvm::ConstantInt::get(Fixed, 1), Builder.getInt64(11),
         Builder.getInt64(UINT64_MAX),
         Builder.getInt64(UINT64_C(0x8000000000000002)), Caller->getArg(0)});
    Builder.CreateRet(Unsigned ? Builder.CreateZExt(Call, Builder.getInt64Ty())
                               : Call);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::AArch64;
    Options.Format = neverd::BinaryFormat::ELF;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    const auto Definition = Source.rfind("uint64_t bounded_call(");
    ASSERT_NE(Definition, std::string::npos) << Source;
    // Compile the unmodified caller with an independent typed provider.
    // The macro checks the actual C expression types before any conversion;
    // successful execution alone may hide a wrong va_arg carrier on a host.
    const std::string Type = Unsigned ? "uint64_t" : "int64_t";
    const std::string Program =
        "#include <stdint.h>\n#include <stdarg.h>\ntypedef " + Type +
        " word;\nstatic " + (Unsigned ? "int32_t" : "int64_t") + " observed(" +
        (Unsigned ? "int32_t" : "int64_t") + R"( number, ...) {
  va_list ap;
  va_start(ap, number);
  uint64_t a = (uint64_t)va_arg(ap, word);
  uint64_t b = (uint64_t)va_arg(ap, word);
  uint64_t c = (uint64_t)va_arg(ap, word);
  uint64_t d = (uint64_t)va_arg(ap, word);
  va_end(ap);
  return number == 1 && a == 11 && b == UINT64_MAX &&
      c == UINT64_C(0x8000000000000002) && d == UINT64_C(0xfedcba9876543210)
      ? 17 : 0;
}
#define EXACT(x) ((void)sizeof(char[_Generic((x), word: 1, default: -1)]), (x))
)" + "#define " +
        Name + "(n,a,b,c,d) observed(n,EXACT(a),EXACT(b),EXACT(c),EXACT(d))\n" +
        Source.substr(Definition) + "\nint main(void) { return bounded_call(" +
        (Pointer ? "(void *)(uintptr_t)" : "") +
        "UINT64_C(0xfedcba9876543210)) "
        "!= 17; }\n";
    for (const char *Optimization : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program, {Optimization, "-fsanitize=undefined",
                    "-fno-sanitize-recover=undefined"});
  }
}

TEST(LLVMCValues, PointerForwardingCarriersDoNotRetypeScalarVarargs) {
  for (const auto Architecture :
       {neverd::Arch::MIPS32, neverd::Arch::MIPS32EL, neverd::Arch::MIPS64,
        neverd::Arch::MIPS64EL}) {
    const bool Wide = neverd::isMIPS64(Architecture);
    for (const bool Pointer : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Pointer);
      llvm::LLVMContext Context;
      llvm::Module Module("polymorphic-library-varargs", Context);
      Module.setDataLayout(
          std::string(neverd::archLittleEndian(Architecture) ? "e" : "E") +
          (Wide ? "-p:64:64" : "-p:32:32"));
      llvm::IRBuilder<> Builder(Context);
      auto *Word = Builder.getIntNTy(Wide ? 64 : 32);
      auto *Type =
          Pointer ? static_cast<llvm::Type *>(Builder.getPtrTy()) : Word;
      auto *Caller = llvm::Function::Create(
          llvm::FunctionType::get(Builder.getInt32Ty(), {Type}, false),
          llvm::GlobalValue::ExternalLinkage, "forward_tail", Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Caller));
      llvm::Value *Result = Builder.getInt32(0);
      for (const char *Name : {"fcntl", "ioctl"}) {
        auto *Imported = llvm::Function::Create(
            llvm::FunctionType::get(
                Builder.getInt32Ty(),
                {Builder.getInt32Ty(), Builder.getInt32Ty()}, true),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Result = Builder.CreateAdd(
            Result, Builder.CreateCall(Imported, {Builder.getInt32(1),
                                                  Builder.getInt32(4),
                                                  Caller->getArg(0)}));
        if (!Pointer)
          Result = Builder.CreateAdd(
              Result, Builder.CreateCall(
                          Imported, {Builder.getInt32(1), Builder.getInt32(4),
                                     llvm::ConstantInt::get(Word, 11)}));
      }
      Builder.CreateRet(Result);
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      neverd::CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = neverd::BinaryFormat::ELF;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
      const auto Definition = Source.rfind("uint32_t forward_tail(");
      ASSERT_NE(Definition, std::string::npos) << Source;
      const auto End = Source.find("\n}\n", Definition);
      ASSERT_NE(End, std::string::npos) << Source;
      // Execute the unchanged function on the host, outside the target's
      // surrounding MIPS attribute pragmas.
      // The generic forwarding slot is not a proof that fcntl/ioctl consume a
      // pointer. Check the expression type as well as independently reading
      // va_arg; equal-sized integer/pointer arguments can otherwise hide it.
      const std::string TypeName = Pointer ? "void *"
                                   : Wide  ? "uint64_t"
                                           : "uint32_t";
      const std::string Value =
          Wide ? "UINT64_C(0xfedcba9876543210)" : "UINT32_C(0xfedcba98)";
      const std::string Program =
          "#include <stdint.h>\n#include <stdarg.h>\ntypedef " + TypeName +
          R"( tail_type;
static int object;
static int observed(int fd, int command, ...) {
  va_list ap;
  va_start(ap, command);
  tail_type value = va_arg(ap, tail_type);
  va_end(ap);
  return fd == 1 && command == 4 && )" +
          (Pointer ? "value == &object"
                   : "(value == " + Value + " || value == 11)") +
          R"(;
}
#define EXACT(x) ((void)sizeof(char[_Generic((x), tail_type: 1, default: -1)]), (x))
#define fcntl(fd,cmd,x) observed(fd,cmd,EXACT(x))
#define ioctl(fd,cmd,x) observed(fd,cmd,EXACT(x))
)" + Source.substr(Definition, End + 3 - Definition) +
          "\nint main(void) { return forward_tail(" +
          (Pointer ? "&object" : Value) + ") != " + (Pointer ? "2" : "4") +
          "; }\n";
      for (const char *Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Program, {Optimization, "-fsanitize=undefined",
                      "-fno-sanitize-recover=undefined"});
    }
  }
}

TEST(LLVMCValues, VariadicIntegerLiteralsKeepTheirOperandWidth) {
  llvm::LLVMContext C;
  llvm::Module M("variadic-literals", C);
  llvm::IRBuilder<> B(C);
  auto *Ty = llvm::FunctionType::get(B.getInt32Ty(), {B.getInt32Ty()}, true);
  auto Target = M.getOrInsertFunction("read_words", Ty);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "pass_words", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  llvm::Value *Args[] = {B.getInt32(4), B.getInt64(-129), B.getInt64(0),
                         B.getInt64(17), B.getInt32(5)};
  auto *Direct = B.CreateCall(Target, Args);
  auto *Indirect = B.CreateCall(Ty, Fn->getArg(0), Args);
  B.CreateRet(B.CreateAdd(Direct, Indirect));
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  for (auto Arch : {neverd::Arch::X86, neverd::Arch::X64}) {
    M.setDataLayout(Arch == neverd::Arch::X86 ? "e-p:32:32" : "e-p:64:64");
    neverd::CEmitterOptions Options;
    Options.TheArch = Arch;
    Options.Format = neverd::BinaryFormat::ELF;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    // A register ABI can hide an int passed where va_arg reads a full word.
    const llvm::StringRef Tail =
        "(4, (uint64_t)(-129), (uint64_t)(0), (uint64_t)(0x11), 5)";
    EXPECT_EQ(llvm::StringRef(Text).count(Tail), 2u) << Text;
    const auto Program = "#include <stdarg.h>\n" + Text + R"(
uint32_t read_words(uint32_t n, ...) {
  va_list args;
  va_start(args, n);
  uint64_t a = va_arg(args, uint64_t);
  uint64_t b = va_arg(args, uint64_t);
  uint64_t c = va_arg(args, uint64_t);
  int d = va_arg(args, int);
  va_end(args);
  return n == 4 && a == (uint64_t)-129 && b == 0 && c == 17 && d == 5;
}
int main(void) { return pass_words((void *)read_words) != 2; }
)";
    for (const char *Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Program, {Level});
  }
}

TEST(LLVMCValues, PreservedIndirectVariadicCallKeepsFixedPrototype) {
  llvm::LLVMContext C;
  llvm::Module M("indirect-variadic-call", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(),
                              {B.getPtrTy(), B.getInt64Ty(), B.getInt64Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "call_variadic", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Call = B.CreateCall(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt32Ty()}, true),
      Fn->getArg(0), {B.getInt32(2), Fn->getArg(1), Fn->getArg(2)});
  B.CreateRet(Call);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
  EXPECT_NE(Text.find("uint32_t, ..."), std::string::npos) << Text;
  const auto Program = "#include <stdarg.h>\n" + Text + R"(
static unsigned calls;
uint64_t target(uint32_t n, ...) {
  ++calls;
  va_list args;
  va_start(args, n);
  uint64_t first = va_arg(args, uint64_t);
  uint64_t second = va_arg(args, uint64_t);
  va_end(args);
  return n == 2 ? first ^ second : 0;
}
int main(void) {
  return call_variadic((void *)target, UINT64_C(0xfedcba9876543210),
                       UINT64_C(0x80000000abcdef71)) !=
      (UINT64_C(0xfedcba9876543210) ^ UINT64_C(0x80000000abcdef71)) || calls != 1;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Program, Level);
}

TEST(LLVMCValues, PreservedIndirectVariadicCallNeedsFixedParameter) {
  llvm::LLVMContext C;
  llvm::Module M("indirect-variadic-without-fixed-parameter", C);
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "call_no_fixed_parameter", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  B.CreateRet(B.CreateCall(llvm::FunctionType::get(B.getInt64Ty(), {}, true),
                           Fn->getArg(0)));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  EXPECT_THROW(neverd::LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
}

} // namespace

// A linker that maps read-only data with the code (the single R+X segment of
// an Android image) leaves its strings data: the section, not the segment,
// decides, and without section headers the segment still does.
TEST(LLVMCValues, ImageStringsInACodeSegmentFollowTheirSection) {
  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::X64;
  Image.Bits = neverd::Bitness::Bits64;
  neverd::Segment Segment;
  Segment.VA = 0x1000;
  Segment.Size = Segment.FileSz = 64;
  Segment.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Segment.Data.resize(64);
  for (unsigned I = 0; I < 5; ++I) {
    Segment.Data[8 + I] = "hello"[I];
    Segment.Data[40 + I] = "hello"[I];
  }
  Image.Segments.push_back(std::move(Segment));
  EXPECT_FALSE(neverd::imageStringLiteral(&Image, 0x1028));

  neverd::Section Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 32;
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  neverd::Section Rodata;
  Rodata.Name = ".rodata";
  Rodata.VA = 0x1020;
  Rodata.Size = 32;
  Rodata.Flags = neverd::SegmentFlags::Readable;
  Image.Sections = {Text, Rodata};
  EXPECT_EQ(neverd::imageStringLiteral(&Image, 0x1028),
            std::optional<std::string>("\"hello\""));
  EXPECT_FALSE(neverd::imageStringLiteral(&Image, 0x1008));
}

TEST(LLVMCValues, KernelLevelIsLiteralOnlyInAnImmutableKernelImage) {
  using namespace neverd;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data = {1, '6', 0, 1, '9', 0};
  Data.Size = Data.FileSz = Data.Data.size();
  Image.Segments.push_back(std::move(Data));
  EXPECT_FALSE(imageStringLiteral(&Image, 0x2000));
  Image.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
  EXPECT_EQ(imageStringLiteral(&Image, 0x2000),
            std::optional<std::string>("\"\\0016\""));
  EXPECT_FALSE(imageStringLiteral(&Image, 0x2003));
  Image.CodePtrRelocSlots = {0x2002};
  EXPECT_FALSE(imageStringLiteral(&Image, 0x2000));
}

TEST(LLVMCValues, KernelTableMergesKeepNestedI386InputsAndLiftedAddressWidth) {
  using namespace neverd;
  constexpr auto IR = R"ir(
@__nd_data_2000 = external global [64 x i8], !neverd.source.image-storage !0
!0 = !{}
define void @dispatch(i1 %first, i1 %skip, ptr %slot) {
entry:
  br i1 %skip, label %call, label %select
select:
  %inner = select i1 %first, i32 8208, i32 8224
  br label %call
call:
  %table = phi i32 [ 8240, %entry ], [ %inner, %select ]
  store i32 %table, ptr %slot
  %wide = zext i32 %table to i64
  %address = inttoptr i64 %wide to ptr
  %bits = load i32, ptr %address
  %target = inttoptr i32 %bits to ptr
  call void %target()
  ret void
}
)ir";
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits32;
  Image.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.resize(64);
  Data.Size = Data.FileSz = Data.Data.size();
  Image.Segments.push_back(std::move(Data));
  Image.addSymbol("left", 8208, 16, false).Origin = NameOrigin::Stated;
  Image.addSymbol("right", 8224, 16, false).Origin = NameOrigin::Stated;
  Image.addSymbol("other", 8240, 16, false).Origin = NameOrigin::Stated;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto M = llvm::parseAssemblyString(IR, Diagnostic, Context);
  ASSERT_TRUE(M) << Diagnostic.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*M));
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*M, Out, Options, nullptr, &Image));
  for (const auto *Offset : {"unk_2000 + 16", "unk_2000 + 32", "unk_2000 + 48"})
    EXPECT_NE(Source.find(Offset), std::string::npos) << Source;
}

TEST(LLVMCValues, KernelTableMergeInstallsTheSameAddressItDispatchesThrough) {
  using namespace neverd;
  constexpr auto IR = R"ir(
@__nd_data_2000 = external global [64 x i8], !neverd.source.image-storage !0
!0 = !{}
define void @dispatch(i1 %flag, ptr %slot) {
entry:
  br i1 %flag, label %left, label %right
left:
  br label %join
right:
  br label %join
join:
  %table = phi i64 [ 8208, %left ], [ 8224, %right ]
  store i64 %table, ptr %slot
  %address = inttoptr i64 %table to ptr
  %bits = load i64, ptr %address
  %callback = inttoptr i64 %bits to ptr
  call void %callback()
  ret void
}
define i64 @numeric(i1 %flag, ptr %slot) {
  %number = select i1 %flag, i64 8208, i64 8224
  store i64 %number, ptr %slot
  ret i64 %number
}
)ir";
  for (bool Stated : {false, true}) {
    SCOPED_TRACE(Stated);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Image.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
    Segment Data;
    Data.VA = 0x2000;
    Data.Flags = SegmentFlags::Readable;
    Data.Data.resize(64);
    Data.Size = Data.FileSz = Data.Data.size();
    Image.Segments.push_back(std::move(Data));
    Image.addSymbol("left_table", 8208, 16, false).Origin =
        Stated ? NameOrigin::Stated : NameOrigin::Analysis;
    Image.addSymbol("right_table", 8224, 16, false).Origin = NameOrigin::Stated;
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto M = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(M) << Diagnostic.getMessage().str();
    ASSERT_FALSE(llvm::verifyModule(*M));
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*M, Out, Options, nullptr, &Image));
    EXPECT_EQ(Source.find("unk_2000 + 16") != std::string::npos, Stated)
        << Source;
    EXPECT_NE(Source.find("unk_2000 + 32"), std::string::npos) << Source;
    EXPECT_NE(Source.find("0x2010"), std::string::npos) << Source;
    EXPECT_NE(Source.find("0x2020"), std::string::npos) << Source;
  }
}

TEST(LLVMCValues, I386LoggerStringChecksTheWholePushPrefix) {
  using namespace neverd;
  enum Case {
    Match,
    VoidCarrier,
    WrongPush,
    FrameRead,
    PointerFormat,
    AlsoNumeric
  };
  for (auto K :
       {Match, VoidCarrier, WrongPush, FrameRead, PointerFormat, AlsoNumeric}) {
    SCOPED_TRACE(K);
    std::string IR = R"ir(
target datalayout = "e-p:32:32"
@__nd_data_2000 = external global [32 x i8], !neverd.source.image-storage !0
!0 = !{}
declare i32 @_printk(ptr, ...)
declare void @escape(ptr)
define i32 @show(i1 %first, i1 %second, i32 %arg, i32 %path) {
frame_setup:
  %frame = alloca [64 x i8], align 16
  call void @escape(ptr %frame)
  %inner = select i1 %first, i32 8208, i32 %path
  br i1 %second, label %join, label %skip
skip:
  br label %join
join:
  %word = phi i32 [ %inner, %frame_setup ], [ 8216, %skip ]
  %slot2 = getelementptr i8, ptr %frame, i32 16
  store i32 %word, ptr %slot2
  %field = add i32 %arg, 8
  %wide = zext i32 %field to i64
  %addr = inttoptr i64 %wide to ptr
  %value = load i32, ptr %addr
  %slot1 = getelementptr i8, ptr %frame, i32 12
  store i32 %value, ptr %slot1
  %slot0 = getelementptr i8, ptr %frame, i32 8
  store i32 ptrtoint (ptr @__nd_data_2000 to i32), ptr %slot0
  %level = inttoptr i32 %value to ptr
  %text = inttoptr i32 %word to ptr
  %r = call i32 (ptr, ...) @_printk(ptr @__nd_data_2000, ptr %level, ptr %text)
  ret i32 %r
}
)ir";
    if (K == WrongPush)
      IR.replace(IR.find("%value, ptr %slot1"), 6, "%path");
    if (K == FrameRead)
      IR.replace(IR.find("ptr %addr"), 9, "ptr %slot2");
    if (K == VoidCarrier)
      IR.insert(IR.find(") {") + 1, " !neverd.function.returns-no-value !0");
    if (K == VoidCarrier || K == AlsoNumeric)
      IR.replace(IR.find("ret i32 %r"), 10, "ret i32 %word");
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits32;
    Segment Data;
    Data.VA = 0x2000;
    Data.Flags = SegmentFlags::Readable;
    Data.Data.resize(32);
    std::copy_n(K == PointerFormat ? "%s %p" : "%s %s", 6, Data.Data.begin());
    std::copy_n("inner", 6, Data.Data.begin() + 16);
    std::copy_n("outer", 6, Data.Data.begin() + 24);
    Data.Size = Data.FileSz = Data.Data.size();
    Image.Segments.push_back(std::move(Data));
    auto Sites = std::make_shared<X86LinuxPatchSites>();
    Sites->Loggers.try_emplace(0x1000, X86LinuxPatchSites::Logger{1, true});
    Image.X86LinuxSites = std::move(Sites);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto M = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(M) << Diagnostic.getMessage().str();
    ASSERT_FALSE(llvm::verifyModule(*M));
    rewrite_source::setOriginalVA(*M->getFunction("_printk"), 0x1000);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*M, Out, Options, nullptr, &Image));
    for (const auto *Literal : {"\"inner\"", "\"outer\""})
      EXPECT_EQ(Source.find(Literal) != std::string::npos,
                K == Match || K == VoidCarrier)
          << Literal << Source;
  }
}

TEST(LLVMCValues, KernelStringArgumentsRequireAnExclusiveStringConsumer) {
  using namespace neverd;
  constexpr auto IR = R"ir(
declare i32 @_printk(ptr, ...)
declare i64 @acpi_evaluate_integer(i64, i64, i64, i64)
declare void @efi_call_virt_check_flags(i64, i64)
define void @check_flags() {
  call void @efi_call_virt_check_flags(i64 8214, i64 8219)
  ret void
}
define i64 @path(i64 %handle, i64 %out) {
  %value = call i64 @acpi_evaluate_integer(i64 %handle, i64 8201, i64 0, i64 %out)
  ret i64 %value
}
define i32 @pick(i1 %test) {
  %bits = select i1 %test, i64 8206, i64 8210
  %s = inttoptr i64 %bits to ptr
  %r = call i32 (ptr, ...) @_printk(ptr inttoptr (i64 8192 to ptr), ptr %s)
  ret i32 %r
}
define i64 @also_return_bits(i1 %test, i64 %other) {
  %bits = select i1 %test, i64 8214, i64 %other
  %s = inttoptr i64 %bits to ptr
  %r = call i32 (ptr, ...) @_printk(ptr inttoptr (i64 8192 to ptr), ptr %s)
  ret i64 %bits
}
define i32 @show(ptr %address, i1 %test) {
entry:
  br i1 %test, label %path, label %fallback
path:
  %v = load i64, ptr %address
  br label %join
fallback:
  br label %join
join:
  %merged = phi i64 [ %v, %path ], [ 8195, %fallback ]
  %s = inttoptr i64 %merged to ptr
  %r = call i32 (ptr, ...) @_printk(ptr inttoptr (i64 8192 to ptr), ptr %s)
  ret i32 %r
}
)ir";
  for (char Conversion : {'s', 'p'}) {
    SCOPED_TRACE(Conversion);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Segment Data;
    Data.VA = 0x2000;
    Data.Flags = SegmentFlags::Readable;
    Data.Data = {'%', uint8_t(Conversion),
                 0,   '<',
                 'n', '/',
                 'a', '>',
                 0,   '_',
                 'D', 'C',
                 'K', 0,
                 'o', 'n',
                 'e', 0,
                 't', 'w',
                 'o', 0,
                 'b', 'i',
                 't', 's',
                 0,   's',
                 'e', 't',
                 '_', 't',
                 'i', 'm',
                 'e', 0};
    Data.Size = Data.FileSz = Data.Data.size();
    Segment Code;
    Code.VA = 0x1000;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data = {0xc3, 0xc3, 0xc3};
    Code.Size = Code.FileSz = Code.Data.size();
    Image.Segments.push_back(std::move(Code));
    Image.Segments.push_back(std::move(Data));
    Image.addSymbol("acpi_evaluate_integer", 0x1001, 1, true).Origin =
        Conversion == 's' ? NameOrigin::Stated : NameOrigin::Analysis;
    Image.addSymbol("efi_call_virt_check_flags", 0x1002, 1, true).Origin =
        Conversion == 's' ? NameOrigin::Stated : NameOrigin::Analysis;
    auto Sites = std::make_shared<X86LinuxPatchSites>();
    Sites->Loggers.try_emplace(0x1000, X86LinuxPatchSites::Logger{1, true});
    Image.X86LinuxSites = std::move(Sites);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto M = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(M) << Diagnostic.getMessage().str();
    rewrite_source::setOriginalVA(*M->getFunction("_printk"), 0x1000);
    rewrite_source::setOriginalVA(*M->getFunction("acpi_evaluate_integer"),
                                  0x1001);
    rewrite_source::setOriginalVA(*M->getFunction("efi_call_virt_check_flags"),
                                  0x1002);
    ASSERT_FALSE(llvm::verifyModule(*M));
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*M, Out, Options, nullptr, &Image));
    EXPECT_EQ(Source.find("\"<n/a>\"") != std::string::npos, Conversion == 's')
        << Source;
    for (const auto *Text : {"\"one\"", "\"two\"", "\"_DCK\"", "\"set_time\""})
      EXPECT_EQ(Source.find(Text) != std::string::npos, Conversion == 's')
          << Text << Source;
    EXPECT_EQ(Source.find("\"bits\""), std::string::npos) << Source;
  }
}

TEST(LLVMCValues, ImageUTF16StringsKeepTheirCodeUnits) {
  // UTF-16 text is a wide literal only where wchar_t is 16 bits wide
  // (Windows); elsewhere a wide literal would be UTF-32, so the text is a
  // UTF-16 literal, whose code units are the image's bytes.
  const struct {
    neverd::BinaryFormat Format;
    const char *Literal;
  } Cases[] = {{neverd::BinaryFormat::COFF, "L\"hi, CIL\""},
               {neverd::BinaryFormat::ELF, "u\"hi, CIL\""},
               {neverd::BinaryFormat::MachO, "u\"hi, CIL\""},
               {neverd::BinaryFormat::Unknown, "u\"hi, CIL\""}};
  const char Text[] = "hi, CIL";
  for (const auto &Case : Cases) {
    SCOPED_TRACE(Case.Literal);
    neverd::BinaryImage Image;
    Image.Arch = neverd::Arch::AArch64;
    Image.Bits = neverd::Bitness::Bits64;
    Image.Format = Case.Format;
    neverd::Segment Segment;
    Segment.VA = 0x1000;
    Segment.Size = Segment.FileSz = 32;
    Segment.Flags = neverd::SegmentFlags::Readable;
    Segment.Data.resize(32);
    for (unsigned I = 0; I + 1 < sizeof(Text); ++I)
      Segment.Data[2 * I] = static_cast<uint8_t>(Text[I]);
    Image.Segments.push_back(std::move(Segment));
    const auto Literal = neverd::imageStringLiteral(&Image, 0x1000);
    ASSERT_EQ(Literal, std::optional<std::string>(Case.Literal));
    if (Case.Format == neverd::BinaryFormat::COFF)
      continue;
    // The literal's bytes are the image's, as the program read them.
    compileAndRun(
        "#include <string.h>\n"
        "int main(void) {\n"
        "  static const unsigned char image[] = {'h', 0, 'i', 0, ',', "
        "0, ' ', 0, 'C', 0, 'I', 0, 'L', 0, 0, 0};\n"
        "  return sizeof(" +
            *Literal + ") != sizeof(image) || memcmp(" + *Literal +
            ", image, sizeof(image)) != 0;\n"
            "}\n",
        "-O0");
  }
}

TEST(LLVMCValues, ImageStringsRejectOverlappingRelocationStorage) {
  for (bool Wide : {false, true}) {
    neverd::BinaryImage Image;
    Image.Arch = neverd::Arch::X64;
    Image.Bits = neverd::Bitness::Bits64;
    neverd::Segment Segment;
    Segment.VA = 0x1000;
    Segment.Size = Segment.FileSz = 64;
    Segment.Flags = neverd::SegmentFlags::Readable;
    Segment.Data.resize(64);
    constexpr neverd::va_t Address = 0x1010;
    const unsigned Stride = Wide ? 2 : 1;
    for (unsigned I = 0; I < 5; ++I)
      Segment.Data[16 + I * Stride] = "hello"[I];
    Image.Segments.push_back(std::move(Segment));
    // An image of no stated format spells UTF-16 as such (u"").
    const std::optional<std::string> Expected =
        Wide ? "u\"hello\"" : "\"hello\"";
    ASSERT_EQ(neverd::imageStringLiteral(&Image, Address), Expected);

    // A fixup can overlap the first byte from the preceding pointer slot,
    // start inside the text, or alter its terminator. A following slot does
    // not invalidate the complete preceding string.
    for (neverd::va_t Slot :
         {Address - 7, Address, Address + 2, Address + 5 * Stride}) {
      Image.CodePtrRelocSlots = {Slot};
      EXPECT_FALSE(neverd::imageStringLiteral(&Image, Address));
    }
    Image.CodePtrRelocSlots = {Address + 6 * Stride};
    EXPECT_EQ(neverd::imageStringLiteral(&Image, Address), Expected);
    Image.CodePtrRelocSlots.clear();
    neverd::BaseRelocation Fixup;
    Fixup.Address = Address + 1;
    Image.BaseRelocations.push_back(Fixup);
    EXPECT_FALSE(neverd::imageStringLiteral(&Image, Address));
  }
}

TEST(LLVMCValues, GenericFrameBuiltinsDoNotRequireForeignISAHeaders) {
  for (auto Arch : {neverd::Arch::AArch64, neverd::Arch::X64}) {
    llvm::LLVMContext Context;
    llvm::Module Module("generic-frame-builtins", Context);
    auto *Pointer = llvm::PointerType::getUnqual(Context);
    for (auto ID :
         {llvm::Intrinsic::returnaddress, llvm::Intrinsic::frameaddress}) {
      const char *Name =
          ID == llvm::Intrinsic::returnaddress ? "return_ptr" : "frame_ptr";
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(Pointer, {}, false),
          llvm::GlobalValue::ExternalLinkage, Name, Module);
      llvm::IRBuilder<> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Intrinsic =
          llvm::Intrinsic::getOrInsertDeclaration(&Module, ID, {Pointer});
      Builder.CreateRet(Builder.CreateCall(Intrinsic, {Builder.getInt32(0)}));
    }
    neverd::CEmitterOptions Options;
    Options.TheArch = Arch;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    EXPECT_EQ(Source.find("arm_acle.h"), std::string::npos);
    EXPECT_EQ(Source.find("immintrin.h"), std::string::npos);
    for (const char *Optimization : {"-O0", "-O2"})
      compileAndRun(Source + "\nint main(void) { return !return_ptr() || "
                             "!frame_ptr(); }\n",
                    Optimization);
  }
}

TEST(LLVMCValues, DeadAddressComputationsKeepEffectsAndTheOriginalIR) {
  llvm::LLVMContext Context;
  llvm::Module Module("dead-source-addresses", Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Table = new llvm::GlobalVariable(
      Module, llvm::ArrayType::get(I64, 4), true,
      llvm::GlobalValue::ExternalLinkage, nullptr, "__nd_codeptr_1000");
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(I64, {Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "read_effects", Module);
  auto *Observe = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(Context), {Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "record_event", Module);
  llvm::IRBuilder<llvm::NoFolder> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  Builder.CreateAdd(Builder.CreatePtrToInt(Table, I64), Builder.getInt64(8));
  auto *Volatile = Builder.CreateLoad(I64, Function->getArg(0));
  Volatile->setVolatile(true);
  auto *Atomic = Builder.CreateLoad(I64, Function->getArg(0));
  Atomic->setAtomic(llvm::AtomicOrdering::SequentiallyConsistent);
  Atomic->setAlignment(llvm::Align(8));
  Builder.CreateCall(Observe, {Function->getArg(0)});
  Builder.CreateRet(Builder.getInt64(17));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Before;
  llvm::raw_string_ostream BeforeOut(Before);
  Module.print(BeforeOut, nullptr);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  EXPECT_EQ(Source.find("codeptr_1000"), std::string::npos);
  EXPECT_NE(Source.find("volatile"), std::string::npos);
  EXPECT_NE(Source.find("__atomic_load"), std::string::npos);
  std::string After;
  llvm::raw_string_ostream AfterOut(After);
  Module.print(AfterOut, nullptr);
  EXPECT_EQ(Before, After);
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + R"(
static unsigned events;
void record_event(void *pointer) { ++events; *(uint64_t *)pointer += 1; }
int main(void) {
  uint64_t value = 71;
  return read_effects(&value) != 17 || events != 1 || value != 72;
}
)",
                  Optimization);
}

TEST(LLVMCValues, RemaindersWithInlineOperandsPublishTheirResult) {
  llvm::LLVMContext Context;
  llvm::Module Module("remainder-inline-operands", Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  std::string Main = "int main(void) { uint64_t first, second;\n";
  for (bool Signed : {false, true}) {
    const std::string Name = Signed ? "signed_rem" : "unsigned_rem";
    auto *Signature = llvm::FunctionType::get(llvm::Type::getVoidTy(Context),
                                              {llvm::Type::getInt64Ty(Context),
                                               llvm::Type::getInt64Ty(Context),
                                               Pointer, Pointer},
                                              false);
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, Name, Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Divisor = Builder.CreateOr(Function->getArg(1), Builder.getInt64(1));
    auto *Remainder = Signed ? Builder.CreateSRem(Function->getArg(0), Divisor)
                             : Builder.CreateURem(Function->getArg(0), Divisor);
    Builder.CreateStore(Remainder, Function->getArg(2));
    Builder.CreateStore(Builder.CreateAdd(Remainder, Builder.getInt64(17)),
                        Function->getArg(3));
    Builder.CreateRetVoid();
    for (int64_t Input : {int64_t(0), int64_t(71), int64_t(-71)}) {
      const uint64_t Expected =
          Signed ? uint64_t(Input % 9) : uint64_t(Input) % 9;
      Main += Name + "(" + std::to_string(uint64_t(Input)) +
              "ULL, 8, &first, &second);\n";
      Main += "if (first != " + std::to_string(Expected) +
              "ULL || second != " + std::to_string(Expected + 17) +
              "ULL) return 1;\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, AComparedSignedRemainderStaysSigned) {
  llvm::LLVMContext Context;
  llvm::Module Module("compared_remainder", Context);
  auto *Word = llvm::Type::getInt32Ty(Context);
  std::string Main = "int main(void) {\n";
  const std::pair<std::string, llvm::CmpInst::Predicate> Comparisons[] = {
      {"is_three", llvm::CmpInst::ICMP_EQ},
      {"is_not_three", llvm::CmpInst::ICMP_NE},
      {"below_three", llvm::CmpInst::ICMP_ULT}};
  for (const auto &[Name, Predicate] : Comparisons) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word}, false),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Remainder =
        Builder.CreateSRem(Function->getArg(0), Builder.getInt32(5));
    Builder.CreateRet(Builder.CreateZExt(
        Builder.CreateICmp(Predicate, Remainder, Builder.getInt32(3)), Word));
    // The cast that makes the comparison unsigned must not reach into the
    // remainder: -3 leaves -3, and 4294967293 leaves 3.
    for (int32_t Input : {-71, -13, -3, -1, 0, 3, 8, 71}) {
      const bool Holds = llvm::ICmpInst::compare(
          llvm::APInt(32, static_cast<uint32_t>(Input % 5)), llvm::APInt(32, 3),
          Predicate);
      Main += "  if (" + Name + "(" +
              std::to_string(static_cast<uint32_t>(Input)) +
              "U) != " + (Holds ? "1" : "0") + ") return 1;\n";
    }
  }
  Main += "  return 0;\n}\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, LongExpressionBoundariesSurviveReorderedBlocks) {
  for (bool Reverse : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("expression_boundaries", Context);
    auto *Word = llvm::Type::getInt64Ty(Context);
    auto *Signature = llvm::FunctionType::get(Word, {Word, Word}, false);
    auto *Function = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, "chain", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Middle = llvm::BasicBlock::Create(Context, "middle", Function);
    auto *Tail = llvm::BasicBlock::Create(Context, "tail", Function);
    llvm::IRBuilder<llvm::NoFolder> B(Entry);
    B.CreateBr(Middle);
    B.SetInsertPoint(Middle);
    llvm::Value *Value = Function->getArg(0);
    for (unsigned I = 0; I != 512; ++I) {
      if (I == 256) {
        B.CreateBr(Tail);
        B.SetInsertPoint(Tail);
      }
      Value = B.CreateAdd(
          B.CreateXor(B.CreateMul(Value, B.getInt64(33)), Function->getArg(1)),
          B.getInt64(I));
    }
    B.CreateRet(Value);
    if (Reverse)
      Tail->moveAfter(Entry);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
    ASSERT_LT(Source.size(), 200000u);
    const char *Main = R"(
int main(void) {
  for (uint64_t n = 0; n != 24; ++n) {
    uint64_t k = n * UINT64_C(0x9e3779b97f4a7c15), expected = n;
    for (uint64_t i = 0; i != 512; ++i)
      expected = ((expected * 33) ^ k) + i;
    if (chain(n, k) != expected) return 1;
  }
  return 0;
}
)";
    for (const char *Optimization : {"-O0", "-O2"})
      compileAndRun(Source + Main, Optimization);
  }
}

TEST(LLVMCValues, RelocatableConstantAddressArithmeticUsesTheObjectAddress) {
  llvm::LLVMContext Context;
  llvm::Module Module("relocatable_address_arithmetic", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Data =
      llvm::ConstantDataArray::getString(Context, "0123456789abcdef", false);
  auto *Global = new llvm::GlobalVariable(Module, Data->getType(), true,
                                          llvm::GlobalValue::ExternalLinkage,
                                          Data, "address_bytes");
  auto *Element = llvm::ConstantExpr::getGetElementPtr(
      Data->getType(), Global, llvm::ConstantInt::get(Word, 1));
  auto *Base = llvm::ConstantExpr::getPtrToInt(Element, Word);
  auto *Address =
      llvm::ConstantExpr::getAdd(Base, llvm::ConstantInt::getSigned(Word, -8));
  auto *Function = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "address_arithmetic", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
  B.CreateRet(Address);
  auto *Direct = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                        llvm::GlobalValue::ExternalLinkage,
                                        "direct_object_address", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Direct));
  B.CreateRet(llvm::ConstantExpr::getPtrToInt(Global, Word));
  auto *Subtract = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "subtract_object_address", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Subtract));
  B.CreateRet(llvm::ConstantExpr::getSub(B.getInt64(37), Base));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  const char *Main = R"(
int main(void) {
  uintptr_t expected = (uintptr_t)((const unsigned char *)&address_bytes + 8);
  if (direct_object_address() != (uintptr_t)&address_bytes) return 2;
  if (subtract_object_address() != UINT64_C(37) - (expected + 8)) return 3;
  if (address_arithmetic() != expected) return 1;
  return *(const unsigned char *)(uintptr_t)address_arithmetic() != '8';
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization, {}, true);
}

TEST(LLVMCValues, UnsupportedConstantExpressionCannotBecomeZero) {
  llvm::LLVMContext Context;
  llvm::Module Module("constant_expression", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Byte = llvm::Type::getInt8Ty(Context);
  auto *Global = new llvm::GlobalVariable(
      Module, Byte, false, llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantInt::get(Byte, 0), "cell");
  auto *Function = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "address_bits", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
  B.CreateRet(llvm::ConstantExpr::getXor(
      llvm::ConstantExpr::getPtrToInt(Global, Word), B.getInt64(17)));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  // XOR now has a source spelling. Its operand must be the relocated
  // object's address, rather than a guessed original address or zero.
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + R"(
int main(void) {
  return address_bits() != ((uint64_t)(uintptr_t)&cell ^ UINT64_C(17));
}
)",
                  Optimization);
  // A non-default address-space conversion still has no C projection. Keep
  // the refusal check on an unsupported expression instead of rejecting XOR.
  auto *Return = llvm::cast<llvm::ReturnInst>(Function->back().getTerminator());
  Return->setOperand(0, llvm::ConstantExpr::getPtrToInt(
                            llvm::ConstantExpr::getAddrSpaceCast(
                                Global, llvm::PointerType::get(Context, 1)),
                            Word));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
               std::runtime_error);
}

TEST(LLVMCValues, LongPointerCastChainsKeepNamedBoundaries) {
  llvm::LLVMContext Context;
  llvm::Module Module("pointer_cast_chain", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "pointer_chain", Module);
  llvm::IRBuilder<llvm::NoFolder> B(
      llvm::BasicBlock::Create(Context, "entry", Function));
  llvm::Value *Value = Function->getArg(0);
  for (unsigned I = 0; I != 16384; ++I)
    Value = B.CreateIntToPtr(B.CreatePtrToInt(Value, Word), Pointer);
  B.CreateRet(B.CreatePtrToInt(Value, Word));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  ASSERT_LT(Source.size(), 4000000u);
  const char *Main = R"(
int main(void) {
  uint64_t cell = 17;
  return pointer_chain(&cell) != (uintptr_t)&cell;
}
)";
  for (const char *Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization);
}

TEST(LLVMCValues, DeepConstantExpressionsExhaustABoundedFold) {
  llvm::LLVMContext Context;
  llvm::Module Module("deep_constant_expression", Context);
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Byte = llvm::Type::getInt8Ty(Context);
  auto *Global = new llvm::GlobalVariable(
      Module, Byte, false, llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantInt::get(Byte, 0), "cell");
  llvm::Constant *Value = llvm::ConstantExpr::getPtrToInt(Global, Word);
  for (unsigned I = 0; I != 256; ++I) {
    Value = llvm::ConstantExpr::getAdd(Value, llvm::ConstantInt::get(Word, 13));
    Value = llvm::ConstantExpr::getXor(Value, llvm::ConstantInt::get(Word, 17));
  }
  auto *Function = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "deep_address_bits", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
  B.CreateRet(Value);
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  try {
    (void)neverd::LLVMCEmitter().emit(Module, Out, {});
    FAIL() << "deep constant expression unexpectedly emitted";
  } catch (const std::runtime_error &Error) {
    EXPECT_STREQ(Error.what(), "LLVM C constant-fold budget exceeded");
  }
}

// Exercise the typed expression projection inside an admitted scalar loop.
// The independent reference is the same LLVM function compiled directly by
// Clang, not another generated C expression with the same promotion rules.
std::string checkScalarLoopExpression(llvm::StringRef Body) {
  const std::string IR = R"(
define i64 @expression_loop(i64 %a, i64 %b, i32 %n) {
entry:
  br label %header
header:
  %i = phi i32 [0, %entry], [%next, %body]
  %state = phi i64 [%a, %entry], [%result, %body]
  %more = icmp ult i32 %i, %n
  br i1 %more, label %body, label %exit
body:
)" + Body.str() + R"(
  %next = add i32 %i, 1
  br label %header
exit:
  ret i64 %state
}
)";
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(IR, Error, Context);
  if (!Module || llvm::verifyModule(*Module, &llvm::errs())) {
    ADD_FAILURE() << Error.getMessage().str();
    return {};
  }
  std::string Source, Before, After, Reference;
  llvm::raw_string_ostream BeforeOut(Before);
  Module->print(BeforeOut, nullptr);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  llvm::raw_string_ostream Out(Source);
  EXPECT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  llvm::raw_string_ostream AfterOut(After);
  Module->print(AfterOut, nullptr);
  EXPECT_EQ(Before, After);
  EXPECT_NE(Source.find("for ("), std::string::npos) << Source;
  Module->getFunction("expression_loop")->setName("reference_loop");
  llvm::raw_string_ostream ReferenceOut(Reference);
  Module->print(ReferenceOut, nullptr);
  const std::string Main = R"(
extern uint64_t reference_loop(uint64_t, uint64_t, uint32_t);
int main(void) {
  const uint64_t values[] = {
    0, 1, 2, 7, 31, 32, 40, 63, 127, 128, 255, 256, 32767, 32768,
    65535, 65536, UINT32_MAX, UINT64_C(1) << 32,
    UINT64_C(1) << 63, UINT64_MAX, UINT64_C(0xfedcba9876543210)
  };
  for (unsigned x = 0; x < sizeof(values) / sizeof(values[0]); ++x)
    for (unsigned y = 0; y < sizeof(values) / sizeof(values[0]); ++y)
      for (unsigned n = 0; n < 5; ++n)
        if (expression_loop(values[x], values[y], n) !=
            reference_loop(values[x], values[y], n)) return 1;
  uint64_t random = 0x82439b7du;
  for (unsigned k = 0; k < 4096; ++k) {
    random ^= random << 13; random ^= random >> 7; random ^= random << 17;
    uint64_t a = random;
    random ^= random << 13; random ^= random >> 7; random ^= random << 17;
    if (expression_loop(a, random, k % 5) !=
        reference_loop(a, random, k % 5)) return 2;
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization, Reference,
                  /*CheckUndefinedBehavior=*/true);
  return Source;
}

TEST(LLVMCScalarExpressions, NarrowProductKeepsUnsignedPromotionAndWrapping) {
  const auto Source = checkScalarLoopExpression(R"(
  %x = trunc i64 %state to i16
  %y = trunc i64 %b to i16
  %product = mul i16 %x, %y
  %result = zext i16 %product to i64
)");
  EXPECT_NE(Source.find("(uint32_t)"), std::string::npos) << Source;
  EXPECT_NE(Source.find("(uint16_t)"), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, WidenedProductExecutesAtItsLLVMWidth) {
  checkScalarLoopExpression(R"(
  %x = trunc i64 %state to i32
  %y = trunc i64 %b to i32
  %wide_x = zext i32 %x to i64
  %wide_y = zext i32 %y to i64
  %result = mul i64 %wide_x, %wide_y
)");
}

TEST(LLVMCScalarExpressions, NarrowArithmeticNormalizesBeforeRightShift) {
  checkScalarLoopExpression(R"(
  %x = trunc i64 %state to i8
  %y = trunc i64 %b to i8
  %difference = sub i8 %x, %y
  %sum = add i8 %difference, 123
  %shifted = shl i8 %sum, 1
  %divided = lshr i8 %shifted, 2
  %result = zext i8 %divided to i64
)");
}

TEST(LLVMCScalarExpressions, WidenedLogicalShiftAcceptsTheFullShiftDomain) {
  checkScalarLoopExpression(R"(
  %x = trunc i64 %state to i32
  %wide = zext i32 %x to i64
  %amount = and i64 %b, 63
  %result = lshr i64 %wide, %amount
)");
}

TEST(LLVMCScalarExpressions, LowBitFromWideValueCannotWidenWordArithmetic) {
  checkScalarLoopExpression(R"(
  %bit = trunc i64 %state to i1
  %word = zext i1 %bit to i32
  %wrapped = add i32 %word, -1
  %result = zext i32 %wrapped to i64
)");
}

TEST(LLVMCScalarExpressions, SignedComparisonsRetainSignInterpretation) {
  for (unsigned Bits : {8, 16, 32}) {
    SCOPED_TRACE(Bits);
    const std::string Type = "i" + std::to_string(Bits);
    checkScalarLoopExpression(
        "  %x = trunc i64 %state to " + Type + "\n  %y = trunc i64 %b to " +
        Type + "\n  %less = icmp slt " + Type + " %x, %y\n" +
        "  %result = select i1 %less, i64 %b, i64 %state\n");
  }
  checkScalarLoopExpression(R"(
  %less = icmp slt i64 %state, %b
  %result = select i1 %less, i64 %b, i64 %state
)");
  checkScalarLoopExpression(R"(
  %less = icmp sgt i64 %state, -9223372036854775808
  %result = select i1 %less, i64 %b, i64 %state
)");
}

TEST(LLVMCScalarExpressions, SignedExtensionsKeepNegativeBitPatterns) {
  for (unsigned Bits : {8, 16, 32}) {
    SCOPED_TRACE(Bits);
    const std::string Type = "i" + std::to_string(Bits);
    checkScalarLoopExpression("  %x = trunc i64 %state to " + Type +
                              "\n  %wide = sext " + Type + " %x to i64\n" +
                              "  %result = xor i64 %wide, %b\n");
  }
}

TEST(LLVMCScalarExpressions, PrecedencePreservesNestedArithmeticAndSelections) {
  const auto Source = checkScalarLoopExpression(R"(
  %inner = sub i64 %b, 7
  %difference = sub i64 %state, %inner
  %other = add i64 %b, 9
  %product = mul i64 %difference, %other
  %bits = and i64 %state, 5
  %choose = icmp eq i64 %bits, 1
  %result = select i1 %choose, i64 %product, i64 %b
)");
  EXPECT_EQ(Source.find("(uint64_t)"), std::string::npos) << Source;
  EXPECT_NE(Source.find("(b - 7ull)"), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, BooleanArithmeticNormalizesAfterEveryOperation) {
  checkScalarLoopExpression(R"(
  %x = trunc i64 %state to i1
  %y = trunc i64 %b to i1
  %sum = add i1 %x, %y
  %result = zext i1 %sum to i64
)");
}

TEST(LLVMCScalarExpressions, UnsupportedOperationsUseTheExistingWriter) {
  checkScalarLoopExpression(R"(
  %amount = and i64 %b, 63
  %shifted = ashr i64 %state, %amount
  %divisor = or i64 %b, 1
  %result = udiv i64 %shifted, %divisor
)");
}

TEST(LLVMCScalarExpressions, DeepExpressionKeepsMaterializedBoundaries) {
  std::string Body;
  std::string Previous = "%state";
  for (unsigned I = 0; I != 96; ++I) {
    const std::string Name = I == 95 ? "%result" : "%v" + std::to_string(I);
    Body += "  " + Name + " = " + (I % 2 ? "xor" : "add") + " i64 " + Previous +
            ", %b\n";
    Previous = Name;
  }
  const auto Source = checkScalarLoopExpression(Body);
  EXPECT_LT(Source.size(), 20000u);
  EXPECT_NE(Source.find("uint64_t v"), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, CommutedAdditionCanUseACompoundUpdate) {
  const auto Source = checkScalarLoopExpression(R"(
  %result = add i64 %b, %state
)");
  EXPECT_NE(Source.find(" += "), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, ReversedSubtractionCannotUseACompoundUpdate) {
  const auto Source = checkScalarLoopExpression(R"(
  %result = sub i64 %b, %state
)");
  EXPECT_EQ(Source.find(" -= "), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, NeutralSelectionsBecomeConditionalUpdates) {
  for (const std::string Op : {"add", "sub", "xor", "or", "and"})
    for (bool IdentityWhenTrue : {false, true}) {
      SCOPED_TRACE(Op + (IdentityWhenTrue ? " true" : " false"));
      const std::string Identity = Op == "and" ? "-1" : "0";
      const std::string Selected = IdentityWhenTrue ? Identity + ", i64 %term"
                                                    : "%term, i64 " + Identity;
      const std::string Operands =
          Op == "add" || Op == "xor" ? "%selected, %base" : "%base, %selected";
      const auto Source = checkScalarLoopExpression(R"(
  %base = xor i64 %state, %b
  %bit = and i64 %b, 1
  %condition = icmp eq i64 %bit, 0
  %term = add i64 %b, 3
  %selected = select i1 %condition, i64 )" + Selected +
                                                    "\n  %result = " + Op +
                                                    " i64 " + Operands + "\n");
      EXPECT_NE(Source.find("if ("), std::string::npos) << Source;
      EXPECT_EQ(Source.find(" ? "), std::string::npos) << Source;
      const auto At = Source.find("    uint64_t result");
      ASSERT_NE(At, std::string::npos) << Source;
      const auto Declaration = Source.substr(At, Source.find('\n', At) - At);
      EXPECT_NE(Declaration.find(" = a;"), std::string::npos) << Source;
    }
}

TEST(LLVMCScalarExpressions, ConditionalUpdateKeepsOldDestinationCondition) {
  const auto Source = checkScalarLoopExpression(R"(
  %base = add i64 %state, 1
  %bit = and i64 %state, 1
  %condition = icmp eq i64 %bit, 0
  %selected = select i1 %condition, i64 %b, i64 0
  %result = add i64 %base, %selected
)");
  EXPECT_NE(Source.find(" ? "), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, UnchangedBaseNeedsNoAssignmentOrSnapshot) {
  const auto Source = checkScalarLoopExpression(R"(
  %bit = and i64 %state, 1
  %condition = icmp eq i64 %bit, 0
  %term = xor i64 %state, %b
  %selected = select i1 %condition, i64 %term, i64 0
  %result = add i64 %state, %selected
)");
  EXPECT_NE(Source.find("if ("), std::string::npos) << Source;
  EXPECT_NE(Source.find(" += "), std::string::npos) << Source;
  EXPECT_EQ(Source.find(" ? "), std::string::npos) << Source;
  const auto At = Source.find("    uint64_t result");
  ASSERT_NE(At, std::string::npos) << Source;
  const auto NameBegin = At + std::string("    uint64_t ").size();
  const auto Name =
      Source.substr(NameBegin, Source.find(' ', NameBegin) - NameBegin);
  EXPECT_EQ(Source.find(Name + " = " + Name + ";"), std::string::npos)
      << Source;
}

TEST(LLVMCScalarExpressions, ConditionalUpdateKeepsOldDestinationContribution) {
  const auto Source = checkScalarLoopExpression(R"(
  %base = add i64 %state, 1
  %term = xor i64 %state, %b
  %condition = icmp eq i64 %b, 0
  %selected = select i1 %condition, i64 0, i64 %term
  %result = add i64 %base, %selected
)");
  EXPECT_NE(Source.find(" ? "), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions,
     SharedInlinedConditionStillReadsTheOldDestination) {
  const auto Source = checkScalarLoopExpression(R"(
  %condition = icmp eq i64 %state, 0
  %selected = select i1 %condition, i64 %b, i64 0
  %increment = select i1 %condition, i64 1, i64 2
  %base = add i64 %state, %increment
  %result = add i64 %base, %selected
)");
  EXPECT_NE(Source.find(" ? "), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions,
     ConditionalUpdateUsesMaterializedConditionSnapshot) {
  // Exceed the expression-depth bound at the comparison itself. Multiple
  // uses alone do not keep a comparison from being inlined.
  std::string Body, Previous = "%state";
  for (unsigned I = 0; I != 16; ++I) {
    const std::string Name = "%v" + std::to_string(I);
    Body += "  " + Name + " = add i64 " + Previous + ", %b\n";
    Previous = Name;
  }
  Body += "  %condition = icmp eq i64 " + Previous + R"(, 0
  %selected = select i1 %condition, i64 7, i64 0
  %increment = select i1 %condition, i64 1, i64 2
  %base = add i64 %state, %increment
  %result = add i64 %base, %selected
)";
  const auto Source = checkScalarLoopExpression(Body);
  EXPECT_NE(Source.find("uint8_t condition"), std::string::npos) << Source;
  EXPECT_NE(Source.find("if (condition"), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, ConditionalTruthTestRetainsNarrowNormalization) {
  const auto Source = checkScalarLoopExpression(R"(
  %x = trunc i64 %a to i8
  %y = trunc i64 %b to i8
  %wrapped = add i8 %x, %y
  %condition = icmp eq i8 %wrapped, 0
  %selected = select i1 %condition, i64 7, i64 0
  %base = add i64 %state, 1
  %result = add i64 %base, %selected
)");
  EXPECT_NE(Source.find("if ("), std::string::npos) << Source;
  EXPECT_NE(Source.find("(uint8_t)"), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, NonIdentitySelectionKeepsBothArms) {
  const auto Source = checkScalarLoopExpression(R"(
  %condition = icmp eq i64 %b, 0
  %selected = select i1 %condition, i64 5, i64 1
  %base = xor i64 %state, %b
  %result = add i64 %base, %selected
)");
  EXPECT_NE(Source.find(" ? "), std::string::npos) << Source;
}

TEST(LLVMCScalarExpressions, SharedSelectionKeepsItsMaterializedValue) {
  const auto Source = checkScalarLoopExpression(R"(
  %condition = icmp eq i64 %b, 0
  %selected = select i1 %condition, i64 5, i64 0
  %base = xor i64 %state, %selected
  %result = add i64 %base, %selected
)");
  const auto Select = Source.find(" ? ");
  ASSERT_NE(Select, std::string::npos) << Source;
  EXPECT_EQ(Source.find(" ? ", Select + 1), std::string::npos) << Source;
}

TEST(LLVMCValues, CrossBlockHomesKeepConditionalAndWidthChangingStores) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @change_home(ptr)
define i64 @conditional_home(i32 %flag) {
entry:
  %home = alloca i64
  store i64 0, ptr %home
  %take = icmp ne i32 %flag, 0
  br i1 %take, label %set, label %exit
set:
  store i64 7, ptr %home
  br label %exit
exit:
  %value = load i64, ptr %home
  ret i64 %value
}
define i64 @narrowed_home(i32 %flag) {
entry:
  %home = alloca i64
  store i64 65535, ptr %home
  %take = icmp ne i32 %flag, 0
  br i1 %take, label %narrow, label %exit
narrow:
  %old = load i64, ptr %home
  %byte = trunc i64 %old to i8
  %wide = zext i8 %byte to i64
  store i64 %wide, ptr %home
  br label %exit
exit:
  %value = load i64, ptr %home
  ret i64 %value
}
define i64 @escaped_home() {
entry:
  %home = alloca i64
  store i64 7, ptr %home
  call void @change_home(ptr %home)
  br label %exit
exit:
  %value = load i64, ptr %home
  ret i64 %value
}
define i64 @snapshot_home(ptr %address) {
entry:
  %home = alloca i64
  %old = load i64, ptr %address
  store i64 %old, ptr %home
  call void @change_home(ptr %address)
  br label %exit
exit:
  %value = load i64, ptr %home
  ret i64 %value
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  Source += R"c(
void change_home(void *address) { *(uint64_t *)address = 9; }
int main(void) {
    uint64_t value = 7;
    return conditional_home(0) != 0 || conditional_home(1) != 7 ||
           narrowed_home(0) != 65535 || narrowed_home(1) != 255 ||
           escaped_home() != 9 || snapshot_home(&value) != 7 || value != 9;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, PointerFactsKeepObservationWidthAndInterveningWrites) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @clear_field(ptr)
define i32 @call_before_branch(ptr %field) {
entry:
  %old = load i64, ptr %field
  %nonzero = icmp ne i64 %old, 0
  call void @clear_field(ptr %field)
  br i1 %nonzero, label %retest, label %empty
retest:
  %now = load i64, ptr %field
  %still = icmp ne i64 %now, 0
  br i1 %still, label %present, label %changed
present: ret i32 1
changed: ret i32 2
empty: ret i32 3
}
define i32 @alias_before_retest(ptr %field, ptr %alias) {
entry:
  %old = load i64, ptr %field
  %nonzero = icmp ne i64 %old, 0
  br i1 %nonzero, label %write, label %empty
write:
  store i64 0, ptr %alias
  br label %retest
retest:
  %now = load i64, ptr %field
  %still = icmp ne i64 %now, 0
  br i1 %still, label %present, label %changed
present: ret i32 1
changed: ret i32 2
empty: ret i32 3
}
define i32 @narrow_home_retest(i64 %input) {
entry:
  %home = alloca i64
  store i64 %input, ptr %home
  %old = load i64, ptr %home
  %nonzero = icmp ne i64 %old, 0
  br i1 %nonzero, label %retest, label %empty
retest:
  %now = load i64, ptr %home
  %byte = trunc i64 %now to i8
  %still = icmp ne i8 %byte, 0
  br i1 %still, label %present, label %changed
present: ret i32 1
changed: ret i32 2
empty: ret i32 3
}
define i32 @narrow_field_retest(ptr %field) {
entry:
  %old = load i64, ptr %field
  %nonzero = icmp ne i64 %old, 0
  br i1 %nonzero, label %retest, label %empty
retest:
  %now = load i8, ptr %field
  %still = icmp ne i8 %now, 0
  br i1 %still, label %present, label %changed
present: ret i32 1
changed: ret i32 2
empty: ret i32 3
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  Source += R"c(
void clear_field(void *address) { *(uint64_t *)address = 0; }
int main(void) {
    const uint64_t inputs[] = {0, 1, 256, 257, UINT64_C(0x8000000000000000)};
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        uint64_t value = inputs[i];
        unsigned changed = value ? 2 : 3;
        if (call_before_branch(&value) != changed || value != 0) return 1;
        value = inputs[i];
        if (alias_before_retest(&value, &value) != changed || value != 0) return 2;
        value = inputs[i];
        unsigned narrowed = !value ? 3 : (uint8_t)value ? 1 : 2;
        if (narrow_home_retest(value) != narrowed) return 3;
        if (narrow_field_retest(&value) != narrowed) return 4;
    }
    return 0;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, WideFrameStoreRetainsBothRuntimeSelectedWords) {
  llvm::LLVMContext Context;
  llvm::Module Module("wide-frame-storage", Context);
  Module.setDataLayout("e-p:64:64-i128:128");
  llvm::IRBuilder<> B(Context);
  for (bool UseOr : {false, true}) {
    auto *Word = B.getInt64Ty();
    auto *Wide = B.getInt128Ty();
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word, Word, Word}, false),
        llvm::GlobalValue::ExternalLinkage,
        UseOr ? "select_frame_or" : "select_frame_add", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 96),
                                 nullptr, "frame");
    Frame->setAlignment(llvm::Align(16));
    auto *End = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72), "frame_end");
    auto *Base = B.CreatePtrToInt(End, Word, "rsp_init");
    auto *Address = B.CreateAdd(Base, B.getInt64(-24));
    auto *Pair =
        B.CreateOr(B.CreateZExt(Function->getArg(0), Wide),
                   B.CreateShl(B.CreateZExt(Function->getArg(1), Wide), 64));
    B.CreateAlignedStore(Pair, B.CreateIntToPtr(Address, B.getPtrTy()),
                         llvm::Align(16));
    auto *Offset = B.CreateShl(B.CreateAnd(Function->getArg(2), 1), 3);
    auto *Selected =
        UseOr ? B.CreateOr(Address, Offset) : B.CreateAdd(Address, Offset);
    B.CreateRet(B.CreateAlignedLoad(
        Word, B.CreateIntToPtr(Selected, B.getPtrTy()), llvm::Align(8)));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"c(
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_MAX, UINT64_C(0x123456789abcdef0),
                            UINT64_C(0xfedcba9876543210)};
  const uint64_t indices[] = {0, 1, 2, 3, 255, 256, UINT64_MAX};
  for (unsigned a = 0; a < sizeof(values) / sizeof(values[0]); ++a)
    for (unsigned b = 0; b < sizeof(values) / sizeof(values[0]); ++b)
      for (unsigned i = 0; i < sizeof(indices) / sizeof(indices[0]); ++i) {
        uint64_t expected = indices[i] & 1 ? values[b] : values[a];
        if (select_frame_add(values[a], values[b], indices[i]) != expected)
          return 1;
        if (select_frame_or(values[a], values[b], indices[i]) != expected)
          return 2;
      }
  return 0;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Source, {Optimization, "-fsanitize=address,undefined",
                 "-fno-sanitize-recover=all"});
}

TEST(LLVMCValues, BulkFrameMemoryKeepsContiguousBackingStorage) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1 immarg)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)
declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1 immarg)
define i64 @bulk_frame(ptr %input, ptr %output, i64 %length) {
entry:
  %frame = alloca [64 x i8], align 8
  %frame_end = getelementptr i8, ptr %frame, i64 64
  %begin = getelementptr i8, ptr %frame, i64 32
  %next = getelementptr i8, ptr %begin, i64 4
  call void @llvm.memset.p0.i64(ptr %begin, i8 90, i64 16, i1 false)
  store i32 7, ptr %begin, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr %begin, ptr %input, i64 %length, i1 false)
  call void @llvm.memmove.p0.p0.i64(ptr %next, ptr %begin, i64 12, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr %output, ptr %begin, i64 16, i1 false)
  %result = load i64, ptr %begin, align 8
  ret i64 %result
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  Source += R"c(
int main(void) {
    unsigned char input[16], output[16], expected[16];
    for (unsigned i = 0; i != 16; ++i) input[i] = i * 13;
    for (unsigned length = 0; length <= 16; ++length) {
        uint32_t seed = 7;
        uint64_t result;
        memset(expected, 90, sizeof(expected));
        memcpy(expected, &seed, sizeof(seed));
        memcpy(expected, input, length);
        memmove(expected + 4, expected, 12);
        memcpy(&result, expected, sizeof(result));
        if (bulk_frame(input, output, length) != result ||
            memcmp(output, expected, sizeof(output))) return 1;
    }
    return 0;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization, {}, true);
}

TEST(LLVMCValues, PackedBitConditionsPreserveWordStoresAndProducerEffects) {
  using namespace llvm;
  LLVMContext Context;
  Module Module("packed-condition-effects", Context);
  Module.setDataLayout("e-p:64:64");
  Module.setTargetTriple(Triple(sys::getDefaultTargetTriple()));
  auto *I64 = Type::getInt64Ty(Context);
  auto *Ptr = PointerType::getUnqual(Context);
  auto *Observe =
      Function::Create(FunctionType::get(I64, {I64, Ptr}, false),
                       GlobalValue::ExternalLinkage, "bit_observe", Module);
  auto *Mutate = Function::Create(
      FunctionType::get(Type::getVoidTy(Context), {Ptr}, false),
      GlobalValue::ExternalLinkage, "bit_mutate", Module);
  SmallVector<Function *, 28> Functions;
  SmallVector<CondBrInst *, 28> Branches;
  for (unsigned Width : {8u, 16u, 32u, 64u}) {
    for (unsigned Mode = 0; Mode != 7; ++Mode) {
      auto *F = Function::Create(
          FunctionType::get(I64, {I64, I64, Ptr}, false),
          GlobalValue::ExternalLinkage,
          "bit_reference_" + std::to_string(Functions.size()), Module);
      Functions.push_back(F);
      IRBuilder<NoFolder> B(BasicBlock::Create(Context, "entry", F));
      auto *Word = B.getIntNTy(Width);
      auto *Loaded = B.CreateLoad(I64, F->getArg(2), true, "captured_word");
      auto *X = B.CreateZExtOrTrunc(B.CreateXor(F->getArg(0), Loaded), Word);
      auto *Y = B.CreateZExtOrTrunc(
          B.CreateCall(Observe, {F->getArg(1), F->getArg(2)}), Word);
      auto *Eq = B.CreateICmpEQ(X, Y);
      auto *Less = B.CreateICmpULT(X, Y);
      auto *SignedGreater = B.CreateICmpSGT(X, Y);
      auto *SignedLess = B.CreateICmpSLT(X, Y);
      auto Constant = [&](uint64_t V) { return ConstantInt::get(Word, V); };
      Value *Packed = B.CreateZExt(Eq, Word);
      Packed =
          B.CreateOr(Packed, B.CreateSelect(Less, Constant(2), Constant(0)));
      Packed = B.CreateOr(
          Packed, B.CreateSelect(SignedGreater, Constant(0), Constant(4)));
      Packed = B.CreateOr(
          Packed, B.CreateAnd(B.CreateSExt(SignedLess, Word), Constant(8)));
      Packed =
          B.CreateOr(Packed, B.CreateAnd(B.CreateLShr(X, Constant(Width - 5)),
                                         Constant(16)));
      Packed =
          B.CreateOr(Packed, B.CreateAnd(B.CreateAShr(X, Constant(Width - 6)),
                                         Constant(32)));
      Packed = B.CreateOr(
          Packed, B.CreateXor(B.CreateShl(B.CreateZExt(Eq, Word), Constant(6)),
                              Constant(64)));
      auto *Output = B.CreateGEP(I64, F->getArg(2), B.getInt64(1));
      B.CreateStore(B.CreateZExtOrTrunc(Packed, I64), Output, true);
      B.CreateCall(Mutate, {F->getArg(2)});
      Value *Condition;
      if (Mode == 2) {
        Condition =
            B.CreateTrunc(B.CreateLShr(Packed, Constant(4)), B.getInt1Ty());
      } else {
        const uint64_t Masks[] = {2, 4, 0, 8, 64, 1, 32};
        const uint64_t Mask = Masks[Mode];
        auto *Masked = B.CreateAnd(Constant(Mask), Packed);
        Condition = Mode == 1   ? B.CreateICmpNE(Constant(Mask), Masked)
                    : Mode == 4 ? B.CreateICmpNE(Masked, Constant(0))
                    : Mode == 5 ? B.CreateICmpEQ(Masked, Constant(Mask))
                                : B.CreateICmpEQ(Masked, Constant(0));
      }
      auto *True = BasicBlock::Create(Context, "true", F);
      auto *False = BasicBlock::Create(Context, "false", F);
      Branches.push_back(B.CreateCondBr(Condition, True, False));
      B.SetInsertPoint(True);
      B.CreateRet(B.getInt64(0xfedcba9876543210ULL));
      B.SetInsertPoint(False);
      B.CreateRet(B.getInt64(0x1234567800000001ULL));
    }
  }
  ASSERT_FALSE(verifyModule(Module, &errs()));
  std::string Reference, Original;
  raw_string_ostream ReferenceOS(Reference), OriginalOS(Original);
  Module.print(ReferenceOS, nullptr);
  for (unsigned I = 0; I != Functions.size(); ++I)
    Functions[I]->setName("bit_projected_" + std::to_string(I));
  Module.print(OriginalOS, nullptr);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
  std::string Unchanged;
  raw_string_ostream UnchangedOS(Unchanged);
  Module.print(UnchangedOS, nullptr);
  EXPECT_EQ(Original, Unchanged);
  for (unsigned I = 0; I != Functions.size(); ++I) {
    SCOPED_TRACE(I);
    ASSERT_TRUE(neverd::llvmc::simplifyBitTests(*Functions[I]));
    auto *Condition = dyn_cast<ICmpInst>(Branches[I]->getCondition());
    ASSERT_NE(Condition, nullptr);
    if ((I % 7 == 2 || I % 7 == 6) && I / 7 < 3) {
      // Truncation exposes a narrow sign bit in the original wide SSA value.
      // Its mask is required; the packed flags must no longer feed the test.
      auto *Masked = dyn_cast<BinaryOperator>(Condition->getOperand(0));
      ASSERT_NE(Masked, nullptr);
      EXPECT_EQ(Masked->getOpcode(), Instruction::And);
      EXPECT_EQ(cast<ConstantInt>(Masked->getOperand(1))->getZExtValue(),
                uint64_t(1) << ((8u << (I / 7)) - 1));
      EXPECT_EQ(cast<BinaryOperator>(Masked->getOperand(0))->getOpcode(),
                Instruction::Xor);
    } else {
      EXPECT_FALSE(
          isa<BinaryOperator>(Condition->getOperand(0)) &&
          cast<BinaryOperator>(Condition->getOperand(0))->getOpcode() ==
              Instruction::And);
    }
  }
  ASSERT_FALSE(verifyModule(Module, &errs()));
  Source += R"c(
static unsigned calls;
uint64_t bit_observe(uint64_t y,void *out) {
  ++calls; ((uint64_t *)out)[0] ^= UINT64_C(0xfedc123456780001); return y;
}
void bit_mutate(void *out) { ++calls; ((uint64_t *)out)[0] += 0x713; }
)c";
  for (unsigned I = 0; I != Functions.size(); ++I)
    Source += "extern uint64_t bit_reference_" + std::to_string(I) +
              "(uint64_t,uint64_t,void*);\n";
  Source += R"c(
int main(void) {
  const uint64_t edges[]={0,1,0x7f,0x80,0x7fff,0x8000,0x7fffffff,0x80000000,
                         UINT64_C(1)<<63,UINT64_MAX};
  uint64_t seed=1;
  for(unsigned k=0;k<1024;k++) {
    seed=seed*UINT64_C(6364136223846793005)+1;
    uint64_t x=k<100 ? edges[k/10]:seed;
    uint64_t y=k<100 ? edges[k%10]:(seed^(seed>>29));
)c";
  for (unsigned I = 0; I != Functions.size(); ++I) {
    auto Index = std::to_string(I);
    Source += "{ uint64_t a[2]={k,0},b[2]={k,0}; calls=0; uint64_t "
              "expected=bit_reference_" +
              Index +
              "(x,y,a); if(calls!=2) return 1; calls=0; uint64_t "
              "actual=bit_projected_" +
              Index +
              "(x,y,b); if(calls!=2 || expected!=actual || a[0]!=b[0] || "
              "a[1]!=b[1]) return 2; }\n";
  }
  Source += "} return 0; }\n";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, Reference, true);
}

TEST(LLVMCValues, BitProjectionRetainsOpaqueValuesAndHonorsWorkBounds) {
  using namespace llvm;
  for (unsigned Case = 0; Case != 8; ++Case) {
    LLVMContext Context;
    Module Module("bit-boundaries", Context);
    auto *I64 = Type::getInt64Ty(Context);
    auto *F = Function::Create(
        FunctionType::get(Type::getInt1Ty(Context), {I64, I64}, false),
        GlobalValue::ExternalLinkage, "test", Module);
    IRBuilder<NoFolder> B(BasicBlock::Create(Context, "entry", F));
    Value *Packed = B.CreateSelect(B.CreateICmpULT(F->getArg(0), F->getArg(1)),
                                   B.getInt64(128), B.getInt64(0));
    if (Case == 0)
      Packed = B.CreateFreeze(Packed);
    if (Case == 1)
      Packed = B.CreateAdd(Packed, F->getArg(0));
    if (Case == 2)
      Packed = B.CreateShl(Packed, F->getArg(1));
    if (Case == 3)
      Packed = B.CreateShl(Packed, B.getInt64(64));
    if (Case == 4)
      Packed = B.CreateOr(Packed, F->getArg(0));
    if (Case == 5)
      Packed = B.CreateSelect(B.CreateICmpEQ(F->getArg(0), B.getInt64(0)),
                              Packed, F->getArg(1));
    if (Case == 6)
      Packed = B.CreateOr(Packed, PoisonValue::get(I64));
    B.CreateRet(B.CreateICmpEQ(
        B.CreateAnd(Packed, B.getInt64(Case == 7 ? 129 : 128)), B.getInt64(0)));
    ASSERT_FALSE(verifyModule(Module, &errs()));
    std::string Before, After;
    raw_string_ostream BeforeOS(Before), AfterOS(After);
    Module.print(BeforeOS, nullptr);
    EXPECT_FALSE(neverd::llvmc::simplifyBitTests(*F)) << Case;
    Module.print(AfterOS, nullptr);
    EXPECT_EQ(Before, After) << Case;
  }
  for (unsigned Depth : {40u, 80u}) {
    LLVMContext Context;
    Module Module("shared-bit-dag", Context);
    auto *F =
        Function::Create(FunctionType::get(Type::getInt1Ty(Context),
                                           {Type::getInt1Ty(Context)}, false),
                         GlobalValue::ExternalLinkage, "test", Module);
    IRBuilder<NoFolder> B(BasicBlock::Create(Context, "entry", F));
    Value *Packed =
        B.CreateSelect(F->getArg(0), B.getInt64(128), B.getInt64(0));
    for (unsigned I = 0; I < Depth; ++I)
      Packed = B.CreateOr(Packed, Packed);
    auto *Return = B.CreateRet(
        B.CreateICmpNE(B.CreateAnd(Packed, B.getInt64(128)), B.getInt64(0)));
    std::string Before, After;
    raw_string_ostream BeforeOS(Before), AfterOS(After);
    Module.print(BeforeOS, nullptr);
    EXPECT_FALSE(neverd::llvmc::simplifyBitTests(*F, 0));
    EXPECT_FALSE(
        neverd::llvmc::simplifyBitTests(*F, F->getInstructionCount() + 2));
    Module.print(AfterOS, nullptr);
    EXPECT_EQ(Before, After);
    EXPECT_EQ(neverd::llvmc::simplifyBitTests(*F), Depth == 40);
    if (Depth == 40)
      EXPECT_EQ(Return->getReturnValue(), F->getArg(0));
    ASSERT_FALSE(verifyModule(Module, &errs()));
  }
}

TEST(LLVMCValues, OmittedUnknownPointerKeepsTrapAndPointerType) {
  using namespace llvm;
  LLVMContext Context;
  Module M("unknown-pointer", Context);
  M.setDataLayout("e-p:64:64");
  auto *Ptr = PointerType::getUnqual(Context);
  auto *Void = Type::getVoidTy(Context);
  auto *F = Function::Create(FunctionType::get(Void, false),
                             GlobalValue::ExternalLinkage, "publish", M);
  auto *Sink = Function::Create(FunctionType::get(Void, {Ptr}, false),
                                GlobalValue::ExternalLinkage, "consume", M);
  IRBuilder<> B(BasicBlock::Create(Context, "entry", F));
  auto *Missing =
      neverd::llvm_source_unknown::createEntrySeed(B, B.getInt64Ty());
  auto *Address = B.CreateIntToPtr(Missing, Ptr);
  B.CreateCall(Sink, {Address});
  B.CreateCall(Sink, {Address});
  B.CreateRetVoid();
  ASSERT_FALSE(verifyModule(M, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
  EXPECT_NE(Source.find("no recovered machine state"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("__builtin_trap()"), std::string::npos) << Source;
  Source +=
      "void consume(void *p) { (void)p; }\nint main(void) { return 0; }\n";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, OnlyLazyUsesOfAnInlineValueInheritTheSelectTest) {
  using namespace llvm;
  for (bool Shared : {false, true}) {
    LLVMContext Context;
    Module M("lazy-observation", Context);
    M.setDataLayout("e-p:64:64");
    auto *I32 = Type::getInt32Ty(Context);
    auto *F = Function::Create(FunctionType::get(I32, {I32}, false),
                               GlobalValue::ExternalLinkage, "observed", M);
    auto *Entry = BasicBlock::Create(Context, "entry", F);
    auto *Known = BasicBlock::Create(Context, "known", F);
    auto *Join = BasicBlock::Create(Context, "join", F);
    IRBuilder<> B(Entry);
    auto *Missing = neverd::llvm_source_unknown::createEntrySeed(B, I32);
    auto *Zero = B.CreateICmpEQ(F->getArg(0), B.getInt32(0));
    B.CreateCondBr(Zero, Join, Known);
    B.SetInsertPoint(Known);
    auto *Value = B.CreateAdd(F->getArg(0), B.getInt32(1));
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    auto *Payload = B.CreatePHI(I32, 2, "payload");
    Payload->addIncoming(Missing, Entry);
    Payload->addIncoming(Value, Known);
    auto *Add = B.CreateAdd(Payload, B.getInt32(16));
    auto *Chosen = B.CreateSelect(Zero, B.getInt32(0), Add);
    B.CreateRet(Shared ? B.CreateAdd(Chosen, Add) : Chosen);
    ASSERT_FALSE(verifyModule(M, &errs()));
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    EXPECT_EQ(Source.find("no recovered machine state") != std::string::npos,
              Shared)
        << Source;
    if (!Shared)
      for (StringRef Level : {"-O0", "-O2"})
        compileAndRun(
            Source +
                "int main(void) { return observed(0) || observed(1) != 18; }\n",
            Level, {}, true);
  }
}

TEST(LLVMCValues, SelectedCopiesRequireTheCorrespondingEdge) {
  using namespace llvm;
  for (bool Negative : {false, true}) {
    LLVMContext Context;
    Module M("selected-copies", Context);
    M.setDataLayout("e-p:64:64");
    auto *I32 = Type::getInt32Ty(Context);
    auto *F = Function::Create(FunctionType::get(I32, {I32, I32}, false),
                               GlobalValue::ExternalLinkage, "observed", M);
    IRBuilder<> B(BasicBlock::Create(Context, "entry", F));
    auto *Missing = neverd::llvm_source_unknown::createEntrySeed(B, I32);
    auto *Zero = B.CreateICmpEQ(F->getArg(0), B.getInt32(0));
    auto *Payload = B.CreateSelect(Zero, Missing, F->getArg(0));
    auto *Right = B.CreateICmpEQ(F->getArg(1), B.getInt32(0));
    auto *Guard = B.CreateSelect(Zero, B.getInt1(!Negative), Right);
    auto *Observe = BasicBlock::Create(Context, "observe", F);
    auto *End = BasicBlock::Create(Context, "end", F);
    B.CreateCondBr(Guard, End, Observe);
    B.SetInsertPoint(Observe);
    B.CreateRet(B.CreateAdd(Payload, B.getInt32(5)));
    B.SetInsertPoint(End);
    B.CreateRet(B.getInt32(0));
    ASSERT_FALSE(verifyModule(M, &errs()));
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    EXPECT_EQ(Source.find("no recovered machine state") != std::string::npos,
              Negative)
        << Source;
  }
}

TEST(LLVMCValues, AvailabilityGuardsUseAllReachingIntegerComparisons) {
  using namespace llvm;
  for (unsigned Width : {8u, 32u, 64u})
    for (unsigned Mode = 0; Mode != 14; ++Mode) {
      SCOPED_TRACE(testing::Message() << Width << ':' << Mode);
      LLVMContext Context;
      Module Module("availability-paths", Context);
      Module.setDataLayout("e-p:64:64");
      auto *Word = IntegerType::get(Context, Width);
      auto *F = Function::Create(
          FunctionType::get(Type::getInt32Ty(Context), {Word, Word}, false),
          GlobalValue::ExternalLinkage, "observed", Module);
      auto *Entry = BasicBlock::Create(Context, "entry", F);
      auto *Known = BasicBlock::Create(Context, "known", F);
      auto *Unknown = BasicBlock::Create(Context, "unknown", F);
      auto *Join = BasicBlock::Create(Context, "join", F);
      auto *Distinct = BasicBlock::Create(Context, "distinct", F);
      auto *Observe = BasicBlock::Create(Context, "observe", F);
      auto *End = BasicBlock::Create(Context, "end", F);
      IRBuilder<> B(Entry);
      auto *Missing = neverd::llvm_source_unknown::createEntrySeed(B, Word);
      auto *Left = F->getArg(0);
      auto *Right = F->getArg(1);
      B.CreateCondBr(B.CreateICmpULT(Left, Right), Known, Unknown);
      B.SetInsertPoint(Known);
      auto *Sum = B.CreateAdd(Left, Right);
      B.CreateBr(Join);
      B.SetInsertPoint(Unknown);
      Value *UnknownLeft = Left;
      if (Mode == 9)
        UnknownLeft = B.CreateAdd(Left, ConstantInt::get(Word, 1));
      B.CreateBr(Join);
      B.SetInsertPoint(Join);
      auto *Payload = B.CreatePHI(Word, 2, "payload");
      Payload->addIncoming(Sum, Known);
      Payload->addIncoming(Missing, Unknown);
      if (Mode == 8 || Mode == 9) {
        auto *ComparedLeft = B.CreatePHI(Word, 2);
        ComparedLeft->addIncoming(Left, Known);
        ComparedLeft->addIncoming(UnknownLeft, Unknown);
        auto *ComparedRight = B.CreatePHI(Word, 2);
        ComparedRight->addIncoming(Right, Known);
        ComparedRight->addIncoming(Right, Unknown);
        B.CreateCondBr(B.CreateICmpNE(ComparedLeft, ComparedRight), Distinct,
                       End);
      } else if (Mode >= 10) {
        Value *Boolean = Mode == 12 ? B.CreateTrunc(Left, B.getInt1Ty())
                                    : B.CreateICmpEQ(Left, Right);
        if (Mode == 13)
          Boolean = B.CreateICmpNE(B.CreateZExt(Boolean, Word),
                                   ConstantInt::get(Word, 0));
        auto *Extended = Mode == 11 ? B.CreateSExt(Boolean, Word)
                                    : B.CreateZExt(Boolean, Word);
        auto *Zero = ConstantInt::get(Word, 0);
        auto *Different = Mode == 12   ? B.CreateICmpNE(Extended, Zero)
                          : Mode == 11 ? B.CreateICmpEQ(Zero, Extended)
                                       : B.CreateICmpEQ(Extended, Zero);
        B.CreateCondBr(Different, Distinct, End);
      } else if (Mode == 1)
        B.CreateBr(Distinct); // Equality can now observe the unknown arm.
      else if (Mode >= 5) {
        Value *Difference = Mode == 5   ? B.CreateSub(Left, Right)
                            : Mode == 6 ? B.CreateXor(Left, Right)
                                        : B.CreateAdd(Left, Right);
        auto *Zero = ConstantInt::get(Word, 0);
        auto *Different = Mode == 6 ? B.CreateICmpNE(Zero, Difference)
                                    : B.CreateICmpNE(Difference, Zero);
        B.CreateCondBr(Different, Distinct, End);
      } else
        B.CreateCondBr(B.CreateICmpNE(Left, Right), Distinct, End);
      B.SetInsertPoint(Distinct);
      if (Mode == 2)
        B.CreateBr(Observe); // Greater-than can now observe that arm.
      else {
        Value *Compared = Left;
        if (Mode == 4)
          Compared = B.CreateAdd(Left, ConstantInt::get(Word, 1));
        auto *Condition = Mode == 3 ? B.CreateICmpSLE(Compared, Right)
                                    : B.CreateICmpULE(Compared, Right);
        B.CreateCondBr(Condition, Observe, End);
      }
      B.SetInsertPoint(Observe);
      auto *Byte = B.CreateZExtOrTrunc(Payload, B.getInt8Ty());
      B.CreateRet(
          B.CreateOr(B.CreateZExt(Byte, B.getInt32Ty()), B.getInt32(65536)));
      B.SetInsertPoint(End);
      B.CreateRet(B.getInt32(0));
      ASSERT_FALSE(verifyModule(Module, &errs()));
      std::string Before, After;
      raw_string_ostream BeforeOS(Before), AfterOS(After);
      Module.print(BeforeOS, nullptr);
      neverd::CEmitterOptions Options;
      Options.PreserveLLVMFunctionTypes = true;
      std::string Source;
      raw_string_ostream OS(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
      const bool MustKeepGuard = Mode != 0 && Mode != 5 && Mode != 6 &&
                                 Mode != 8 && Mode != 10 && Mode != 11 &&
                                 Mode != 13;
      EXPECT_EQ(Source.find("no recovered machine state") != std::string::npos,
                MustKeepGuard)
          << Source;
      Module.print(AfterOS, nullptr);
      EXPECT_EQ(Before, After);
      if (MustKeepGuard) {
        const uint64_t Maximum =
            Width == 64 ? UINT64_MAX : (UINT64_C(1) << Width) - 1;
        const uint64_t X = Mode == 1 || Mode == 7 || Mode == 9 || Mode == 12 ? 7
                           : Mode == 2                                       ? 8
                           : Mode == 3 ? UINT64_C(1) << (Width - 1)
                                       : Maximum;
        const uint64_t Y =
            Mode < 3 || Mode == 7 || Mode == 9 || Mode == 12 ? 7 : 0;
        Source += "\n#define BAD_X UINT64_C(" + std::to_string(X) + ")\n";
        Source += "#define BAD_Y UINT64_C(" + std::to_string(Y) + ")\n";
        Source += R"c(
#include <signal.h>
#include <stdlib.h>
static void expected_unknown(int code) { (void)code; _Exit(0); }
int main(void) {
  if (observed(1, 2) != 65539u) return 1;
  if (signal(SIGILL, expected_unknown) == SIG_ERR) return 2;
#ifdef SIGTRAP
  if (signal(SIGTRAP, expected_unknown) == SIG_ERR) return 2;
#endif
  (void)observed(BAD_X, BAD_Y);
  return 3;
}
)c";
      } else
        Source += R"c(
int main(void) {
  for (unsigned x = 0; x != 256; ++x)
    for (unsigned y = 0; y != 256; ++y) {
      unsigned expected = x < y ? 65536u | ((x + y) & 255u) : 0;
      if (observed(x, y) != expected) return 1;
    }
  return 0;
}
)c";
      for (StringRef Level : {"-O0", "-O2"})
        compileAndRun(Source, Level, {}, true);
    }
}

TEST(LLVMCValues, AvailabilityProofsIgnoreUnrelatedLivePhiTraffic) {
  using namespace llvm;
  for (bool DeferredRecords : {false, true}) {
    SCOPED_TRACE(DeferredRecords);
    LLVMContext Context;
    Module Module("availability-unrelated-phis", Context);
    Module.setDataLayout("e-p:64:64");
    auto *Word = Type::getInt32Ty(Context);
    auto *F =
        Function::Create(FunctionType::get(Word, {Word, Word}, false),
                         GlobalValue::ExternalLinkage, "observed", Module);
    auto *Record = Function::Create(
        FunctionType::get(Type::getVoidTy(Context), {Word}, false),
        GlobalValue::ExternalLinkage, "record", Module);
    auto *Consume =
        Function::Create(Record->getFunctionType(),
                         GlobalValue::ExternalLinkage, "consume", Module);
    auto *Entry = BasicBlock::Create(Context, "entry", F);
    auto *Known = BasicBlock::Create(Context, "known", F);
    auto *Unknown = BasicBlock::Create(Context, "unknown", F);
    auto *Join = BasicBlock::Create(Context, "join", F);
    auto *Distinct = BasicBlock::Create(Context, "distinct", F);
    auto *Observe = BasicBlock::Create(Context, "observe", F);
    auto *End = BasicBlock::Create(Context, "end", F);
    IRBuilder<> B(Entry);
    auto *Missing = neverd::llvm_source_unknown::createEntrySeed(B, Word);
    auto *Left = F->getArg(0);
    auto *Right = F->getArg(1);
    B.CreateCondBr(B.CreateICmpULT(Left, Right), Known, Unknown);
    B.SetInsertPoint(Known);
    auto *Sum = B.CreateAdd(Left, Right);
    SmallVector<Value *> KnownValues, UnknownValues;
    for (unsigned I = 0; I != 2048; ++I)
      KnownValues.push_back(B.CreateAdd(Left, B.getInt32(I)));
    B.CreateBr(Join);
    B.SetInsertPoint(Unknown);
    for (unsigned I = 0; I != 2048; ++I)
      UnknownValues.push_back(B.CreateAdd(Right, B.getInt32(2 * I)));
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    auto *Payload = B.CreatePHI(Word, 2, "payload");
    Payload->addIncoming(Sum, Known);
    Payload->addIncoming(Missing, Unknown);
    SmallVector<Value *> Merged;
    for (unsigned I = 0; I != KnownValues.size(); ++I) {
      auto *Phi = B.CreatePHI(Word, 2);
      Phi->addIncoming(KnownValues[I], Known);
      Phi->addIncoming(DeferredRecords ? Missing : UnknownValues[I], Unknown);
      Merged.push_back(Phi);
    }
    // Every value is live, but each observation needs only its own PHI copy.
    // The first variant also exercises unrelated non-deferred scalar writes.
    if (!DeferredRecords)
      for (auto *Phi : Merged)
        B.CreateCall(Record, {Phi});
    B.CreateCondBr(B.CreateICmpNE(Left, Right), Distinct, End);
    B.SetInsertPoint(Distinct);
    B.CreateCondBr(B.CreateICmpULE(Left, Right), Observe, End);
    B.SetInsertPoint(Observe);
    if (DeferredRecords)
      for (auto *Phi : Merged)
        B.CreateCall(Record, {Phi});
    for (unsigned I = 0; I != 256; ++I)
      B.CreateCall(Consume, {Payload});
    B.CreateRet(B.getInt32(1));
    B.SetInsertPoint(End);
    B.CreateRet(B.getInt32(0));
    ASSERT_FALSE(verifyModule(Module, &errs()));
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
    ASSERT_EQ(Source.find("no recovered machine state"), std::string::npos);
    Source += std::string("\n#define DEFERRED_RECORDS ") +
              (DeferredRecords ? "1\n" : "0\n");
    Source += R"c(
static uint32_t records, consumed;
void record(uint32_t value) { records += value; }
void consume(uint32_t value) { consumed += value; }
int main(void) {
  for (unsigned x = 0; x != 16; ++x)
    for (unsigned y = 0; y != 16; ++y) {
      records = consumed = 0;
      if (observed(x, y) != (x < y)) return 1;
      unsigned expected = x < y ? 2048u * x + 2047u * 1024u
                               : DEFERRED_RECORDS ? 0
                                                  : 2048u * y + 2047u * 2048u;
      if (records != expected) return 2;
      if (consumed != (x < y ? 256u * (x + y) : 0)) return 3;
    }
  return 0;
}
)c";
    for (StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, true);
  }
}

TEST(LLVMCValues, AvailabilityProofsDoNotLeakThroughCachedExpressions) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i32 @missing() "neverd.source.unknown-value"
declare i32 @consume(i32)
define i32 @observed(i32 %left, i32 %right, i1 %force) {
entry:
  %absent = call i32 @missing()
  %lt = icmp ult i32 %left, %right
  br i1 %lt, label %known, label %unknown
known:
  %sum = add i32 %left, %right
  br label %join
unknown:
  br label %join
join:
  %payload = phi i32 [%sum, %known], [%absent, %unknown]
  %expression = add i32 %payload, 7
  %ne = icmp ne i32 %left, %right
  br i1 %ne, label %distinct, label %end
distinct:
  %le = icmp ule i32 %left, %right
  br i1 %le, label %safe, label %end
safe:
  %first = call i32 @consume(i32 %expression)
  ret i32 %first
end:
  br i1 %force, label %unsafe, label %ignored
unsafe:
  %second = call i32 @consume(i32 %expression)
  ret i32 %second
ignored:
  ret i32 0
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("no recovered machine state"), std::string::npos)
      << Source;
  Source += R"c(
#include <signal.h>
#include <stdlib.h>
uint32_t consume(uint32_t value) { return value; }
static void expected_unknown(int code) { (void)code; _Exit(0); }
int main(void) {
  if (observed(1, 2, 0) != 10) return 1;
  if (observed(1, 2, 1) != 10) return 2;
  if (signal(SIGILL, expected_unknown) == SIG_ERR) return 3;
#ifdef SIGTRAP
  if (signal(SIGTRAP, expected_unknown) == SIG_ERR) return 3;
#endif
  (void)observed(3, 1, 1);
  return 4;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

// A bit cast of a constant spells the constant with its own type. A literal
// 0 is an int, whose size Clang compares with the destination's, and undef
// prints as 0: Go's `cvtsi2sd` of a register optimization folds to undef
// printed `__builtin_bit_cast(uint64_t, 0)`.
TEST(LLVMCValues, AnMsvcDestructorCallPassesTheThisItsPrototypeTakes) {
  // A destructor whose code reads no `this` (`~Cleanup() { puts("cleanup");
  // }`) is called with no argument, and the unit declares it by its
  // synthetic prototype, `this` first: the call passes zero for it, as
  // HighC's does, or C rejects the call.
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"IR(
target triple = "x86_64-pc-windows-msvc"
declare void @"??1Cleanup@@QEAA@XZ"()
define void @release() {
entry:
  call void @"??1Cleanup@@QEAA@XZ"()
  ret void
}
)IR",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.Format = neverd::BinaryFormat::COFF;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("Cleanup_dtor(Cleanup* this)"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("Cleanup_dtor(0);"), std::string::npos) << Source;
}

TEST(LLVMCValues, ABitCastOfAConstantKeepsTheConstantsWidth) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"IR(
target triple = "x86_64-unknown-linux-gnu"
define double @convert_undef(ptr %state) {
entry:
  %r = call double asm sideeffect "ldmxcsr ($3)\0A\09cvtsi2sdq $2,$0\0A\09stmxcsr ($3)", "=&x,0,r,r,~{memory}"(double 0.000000e+00, i64 undef, ptr %state), !neverd.x86.fp-state !0
  ret double %r
}
define double @convert_zero(ptr %state) {
entry:
  %r = call double asm sideeffect "ldmxcsr ($3)\0A\09cvtsi2sdq $2,$0\0A\09stmxcsr ($3)", "=&x,0,r,r,~{memory}"(double 0.000000e+00, i64 0, ptr %state), !neverd.x86.fp-state !0
  ret double %r
}
!0 = !{}
)IR",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("cvtsi2sd"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_bit_cast(uint64_t, 0)"), std::string::npos)
      << Source;
  Source += R"c(
int main(void) {
  uint32_t state = 0x1F80;
  (void)convert_undef(&state);
  return convert_zero(&state) == 0.0 ? 0 : 1;
}
)c";
  compileAndRun(Source, "-O0");
}

TEST(LLVMCValues, OmittedFloatingBitcastsOfUndefHaveTypedResults) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"IR(
define double @as_double() {
  %bits = bitcast i64 undef to double
  ret double %bits
}
define i64 @as_word() {
  %frozen = freeze double poison
  %word = bitcast double %frozen to i64
  ret i64 %word
}
)IR",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source +=
      "\nint main(void) { return as_double() != 0.0 || as_word() != 0; }\n";
  compileAndRun(Source);
}

// Missing state none of whose observed bits it decides is not read. An MSVC
// CRT routine joins RAX unset on one path with a call's result and returns
// AL after `mov al, 1`; Go's runtime.f64equal keeps CL's SETNP byte of an
// unset RCX. Each printed `(known ? value : __builtin_trap())` around bits a
// mask then discarded, and trapped on every call. A reader of the unknown
// bits still finds the trap.
TEST(LLVMCValues, MissingStateWhoseBitsNoReaderObservesIsNotRead) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i64 @missing() "neverd.source.unknown-value"
define i8 @low_byte(i1 %path, i64 %value) {
entry:
  br i1 %path, label %set, label %unset
set:
  br label %join
unset:
  %absent = call i64 @missing()
  br label %join
join:
  %rax = phi i64 [%value, %set], [%absent, %unset]
  %high = and i64 %rax, -256
  %piece = or disjoint i64 %high, 1
  %al = trunc i64 %piece to i8
  ret i8 %al
}
define i8 @masked(i64 %flag) {
entry:
  %absent = call i64 @missing()
  %high = and i64 %absent, -256
  %low = and i64 %flag, 1
  %rcx = or i64 %high, %low
  %ecx = trunc i64 %rcx to i32
  %bit = and i32 %ecx, 1
  %byte = trunc i32 %bit to i8
  ret i8 %byte
}
define i64 @observed(i1 %path, i64 %value) {
entry:
  br i1 %path, label %set, label %unset
set:
  br label %join
unset:
  %absent = call i64 @missing()
  br label %join
join:
  %rax = phi i64 [%value, %set], [%absent, %unset]
  %high = and i64 %rax, -256
  %piece = or disjoint i64 %high, 1
  ret i64 %piece
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  // A definition's body, not the declaration printed first.
  const auto Body = [&](StringRef Name) {
    const std::string Head = (" " + Name + "(").str();
    for (size_t At = Source.find(Head); At != std::string::npos;
         At = Source.find(Head, At + 1)) {
      const size_t End = Source.find('\n', At);
      if (End != std::string::npos && Source[End - 1] == '{')
        return Source.substr(End, Source.find("\n}", End) - End);
    }
    return std::string();
  };
  ASSERT_FALSE(Body("low_byte").empty()) << Source;
  ASSERT_FALSE(Body("masked").empty()) << Source;
  EXPECT_EQ(Body("low_byte").find("__builtin_trap"), std::string::npos)
      << Source;
  EXPECT_EQ(Body("masked").find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(Body("observed").find("no recovered machine state"),
            std::string::npos)
      << Source;
  Source += R"c(
int main(void) {
  if (low_byte(0, 0) != 1 || low_byte(1, 0x1234) != 1) return 1;
  if (masked(1) != 1 || masked(0) != 0 || masked(3) != 1) return 2;
  if (observed(1, 0x1234) != 0x1201) return 3;
  return 0;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

// A copy of missing machine state that only other copies read prints no
// statement of its own. A copy of it that a store reads as its address is
// the missing state there: before, the store wrote through the first copy's
// variable, which nothing assigned.
TEST(LLVMCValues, ACopyOfACopyOfMissingStateIsTheMissingState) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i32 @missing() "neverd.source.unknown-value"
declare i32 @callee(i32)
define i32 @store_through(i32 %a) {
entry:
  %call = call i32 @callee(i32 %a)
  %absent = call i32 @missing()
  %wide = zext i32 %absent to i64
  %address = inttoptr i64 %wide to ptr
  store i32 7, ptr %address, align 1
  ret i32 %call
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  // No variable stands for either copy, and the store observes the state.
  EXPECT_EQ(Source.find("wide"), std::string::npos) << Source;
  const size_t Store = Source.find(" = 7;");
  ASSERT_NE(Store, std::string::npos) << Source;
  const size_t Line = Source.rfind('\n', Store);
  EXPECT_NE(
      Source.substr(Line, Store - Line).find("no recovered machine state"),
      std::string::npos)
      << Source;
  Source += R"c(
#include <signal.h>
#include <stdlib.h>
uint32_t callee(uint32_t value) { return value; }
static void expected_unknown(int code) { (void)code; _Exit(0); }
int main(void) {
  if (signal(SIGILL, expected_unknown) == SIG_ERR) return 3;
#ifdef SIGTRAP
  if (signal(SIGTRAP, expected_unknown) == SIG_ERR) return 3;
#endif
  (void)store_through(1);
  return 4;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, AMaskedMissingWordTrapsOnlyOnTheObservingPath) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i32 @missing() "neverd.source.unknown-value"
define i32 @observe_mask(i32 %take, ptr %out) {
entry:
  %word = call i32 @missing()
  %masked = and i32 %word, -16
  %skip = icmp eq i32 %take, 0
  br i1 %skip, label %done, label %write
write:
  store i32 %masked, ptr %out, align 4
  br label %done
done:
  ret i32 37
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("no recovered machine state"), std::string::npos)
      << Source;
  Source += R"c(
#include <signal.h>
#include <stdlib.h>
static void expected_trap(int code) { (void)code; _Exit(0); }
int main(void) {
  uint32_t value = 19;
  if (observe_mask(0, &value) != 37 || value != 19) return 1;
  if (signal(SIGILL, expected_trap) == SIG_ERR) return 2;
#ifdef SIGTRAP
  if (signal(SIGTRAP, expected_trap) == SIG_ERR) return 3;
#endif
  (void)observe_mask(1, &value);
  return 4;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level);
}

// Three ways to one join: the first test's true arm, and two arms of the test
// in its else. The last of them is laid out behind the join, so that test
// jumps to it. Before, nothing printed it, and its label was missing.
TEST(LLVMCValues, AnArmLaidOutBehindTheJoinIsPrinted) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i32 @missing() "neverd.source.unknown-value"
define i32 @three_ways(i32 %kind, ptr %out) {
entry:
  %large = icmp ugt i32 %kind, 1
  br i1 %large, label %other, label %small
small:
  %none = icmp eq i32 %kind, 0
  br i1 %none, label %zero, label %one
zero:
  store i32 10, ptr %out, align 4
  %unread = call i32 @missing()
  br label %join
join:
  %after = getelementptr i32, ptr %out, i64 1
  store i32 5, ptr %after, align 4
  ret i32 %kind
other:
  store i32 30, ptr %out, align 4
  br label %join
one:
  store i32 20, ptr %out, align 4
  %last = getelementptr i32, ptr %out, i64 2
  store i32 21, ptr %last, align 4
  br label %join
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS));
  Source += R"c(
int main(void) {
  static const uint32_t want[3][3] = {{10, 5, 0}, {20, 5, 21}, {30, 5, 0}};
  for (uint32_t kind = 0; kind < 3; ++kind) {
    uint32_t out[3] = {0, 0, 0};
    if (three_ways(kind, out) != kind) return 1;
    for (int i = 0; i < 3; ++i)
      if (out[i] != want[kind][i]) return 2;
  }
  return 0;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

// The IR of a function given as a drawing of its control flow. Its blocks stand
// in layout order, each with its number, what it does and where it goes: 'm'
// calls mark, 's' stores, 'u' reads a value nobody knows, 'p' marks which way
// led here. ">n" goes to block n, "?n:m" tests a bit of the argument of its
// own, "@n:m" asks the driver, "=n:m:k" is a switch, and "." returns.
std::string drawnFunction(llvm::StringRef Drawing) {
  struct Block {
    std::string Number, Work, Exit;
    llvm::SmallVector<llvm::StringRef, 3> To;
  };
  std::vector<Block> Blocks;
  llvm::SmallVector<llvm::StringRef, 8> Texts;
  Drawing.split(Texts, '|');
  Blocks.reserve(Texts.size());
  for (llvm::StringRef Text : Texts) {
    llvm::SmallVector<llvm::StringRef, 3> Parts;
    Text.split(Parts, ' ', -1, false);
    Blocks.push_back({Parts.front().str(),
                      Parts.size() > 2 ? Parts[1].str() : std::string(),
                      Parts.back().str(),
                      {}});
    llvm::StringRef(Blocks.back().Exit)
        .drop_front()
        .split(Blocks.back().To, ':', -1, false);
  }
  std::string IR;
  llvm::raw_string_ostream OS(IR);
  OS << "define i32 @meant(i32 %a, ptr %out) {\n";
  unsigned Bit = 0;
  for (const Block &B : Blocks) {
    const std::string &N = B.Number;
    OS << 'b' << N << ":\n";
    if (llvm::StringRef(B.Work).contains('p')) {
      OS << "  %p" << N << " = phi i32 ";
      llvm::ListSeparator Comma;
      unsigned Value = 100;
      for (const Block &From : Blocks)
        for (llvm::StringRef To : From.To)
          if (To == N)
            OS << Comma << "[ " << Value++ << ", %b" << From.Number << " ]";
      OS << '\n';
    }
    for (char Work : B.Work) {
      if (Work == 'm')
        OS << "  call void @mark(i32 " << N << ")\n";
      else if (Work == 'p')
        OS << "  call void @mark(i32 %p" << N << ")\n";
      else if (Work == 'u')
        OS << "  %u" << N << " = call i32 @missing()\n";
      else if (Work == 's')
        OS << "  %s" << N << " = getelementptr i32, ptr %out, i64 " << N
           << "\n  store i32 1, ptr %s" << N << ", align 4\n";
    }
    if (B.Exit[0] == '.') {
      OS << "  ret i32 " << N << '\n';
    } else if (B.Exit[0] == '>') {
      OS << "  br label %b" << B.To[0] << '\n';
    } else if (B.Exit[0] == '=') {
      OS << "  %v" << N << " = and i32 %a, 7\n  switch i32 %v" << N
         << ", label %b" << B.To[0] << " [ i32 1, label %b" << B.To[1]
         << " i32 2, label %b" << B.To[2] << " ]\n";
    } else {
      if (B.Exit[0] == '@')
        OS << "  %v" << N << " = call i32 @again()\n";
      else
        OS << "  %v" << N << " = and i32 %a, " << (1u << Bit++) << '\n';
      OS << "  %c" << N << " = icmp ne i32 %v" << N << ", 0\n  br i1 %c" << N
         << ", label %b" << B.To[0] << ", label %b" << B.To[1] << '\n';
    }
  }
  OS << "}\n";
  return IR;
}

// Print the function @meant of \p IR and run it beside that IR on every path.
void expectSamePaths(llvm::StringRef IR) {
  using namespace llvm;
  const std::string Meant = R"(
declare void @mark(i32)
declare i32 @again()
declare i32 @missing() "neverd.source.unknown-value"
)" + IR.str();
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(Meant, Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  Module->getFunction("meant")->setName("printed");
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS));
  Source += R"c(
uint32_t meant(uint32_t, void *);
static uint32_t trace[64], length, answers;
void mark(uint32_t value) { if (length < 64) trace[length++] = value; }
// Eight answers, then their opposites, and so on: no loop goes on for ever.
uint32_t again(void) {
  uint32_t go = answers & 1;
  answers = answers >> 1 | (go ^ 1) << 7;
  return go;
}
uint32_t missing(void) { return 0; }
int main(void) {
  for (uint32_t a = 0; a < 64; ++a) {
    uint32_t seen[2][64 + 32 + 2] = {{0}};
    for (int way = 0; way < 2; ++way) {
      uint32_t *out = seen[way] + 64;
      for (int i = 0; i < 64; ++i) trace[i] = 0;
      length = 0;
      answers = a >> 2;
      out[32] = way ? printed(a, out) : meant(a, out);
      out[33] = answers;
      for (int i = 0; i < 64; ++i) seen[way][i] = trace[i];
    }
    for (int i = 0; i < 64 + 32 + 2; ++i)
      if (seen[0][i] != seen[1][i]) return 1;
  }
  return 0;
}
)c";
  compileAndRun(Source, "-O1", Meant, true);
}

// A block prints at its place, at the jump that leads to it, or inside the
// form of a branch, and what falls into it, jumps to it or closes a brace in
// front of it has to agree on which. Every drawing lays a block out where one
// form lost it, printed it twice, or let another path run into it.
TEST(LLVMCValues, EveryBlockPrintsWhereItsPathsLead) {
  for (llvm::StringRef Drawing : {
           // The one way to a call comes over a block that only jumps.
           "0 ?5:1|3 p >5|5 s .|1 >3",
           "0 ?1:2|3 m >4|1 >3|4 s .|2 >3",
           "0 ?2:1|3 m >4|4 s .|2 >3|1 ?4:2",
           "0 ?7:2|6 m >7|7 s .|2 m >6",
           "0 ?1:2|3 m >5|5 m .|2 m @1:3|4 >5|1 m @1:4",
           "0 ?6:5|5 >7|6 >7|7 m >8|8 m .",
           "0 m ?2:1|3 m >4|2 >3|1 >3|4 m .",
           "0 ?2:1|3 m >4|4 m .|2 s >4|1 >3",
           // The arm of a branch is laid out before the join it goes to.
           "0 >1|1 @1:3|5 m >7|7 m .|3 s ?4:5|4 s >7",
           "0 ?7:8|8 m >9|11 s .|9 s >10|10 s >11|7 s >10",
           // What the region of a branch holds is laid out before it.
           "0 >4|5 ?6:8|4 m ?5:2|8 m >9|6 s >9|2 m .|9 m .",
           "0 >2|3 ?8:4|2 m @3:2|4 m >9|9 m .|8 s >9",
           "0 >2|6 m >7|2 ?8:5|5 m >6|8 m >9|7 s >9|9 s .",
           "0 ?3:1|1 >2|4 m .|3 s >4|2 u >4",
           "0 >3|2 m >5|3 ?7:5|5 m @2:6|6 s >7|7 >8|8 s .",
           // So is a later test of a chain that shares its other arm.
           "0 >3|4 ?6:5|3 ?6:4|5 s >7|7 m .|6 s >7",
           "0 >7|8 ?12:10|7 ?8:10|12 s >13|13 m .|10 s >13",
           // A loop goes back to a later test of such a chain.
           "0 ?1:2|2 ?5:3|1 m >4|4 >6|5 m >6|6 u @7:2|3 m >4|7 m .",
           // The skipped part ends in a test that has work to do first.
           "0 ?6:2|2 m >3|3 m ?6:5|5 .|6 .",
           "0 ?7:4|4 m >5|5 s ?7:6|6 .|7 .",
           "0 ?4:1|1 m >2|2 m =3:4:3|3 .|4 .",
           "0 >1|5 >7|8 m .|1 ?2:5|7 s =8:8:8|2 .",
           // The skipped part begins with blocks that only jump: a call that
           // returned went on to its landing pad.
           "0 ?7:1|1 ?6:2|2 m @8:4|4 >5|5 u >6|6 s >7|7 .|8 m .",
           // The arm that prints first goes on behind the other one's work.
           "0 ?4:7|8 >11|11 s .|4 m >10|10 m >11|7 s ?8:11",
       }) {
    SCOPED_TRACE(Drawing.str());
    expectSamePaths(drawnFunction(Drawing));
  }
}

// C leaves the second test of || and && out once the first decides. A call
// whose result the second one tests runs in any case, so it stands before.
TEST(LLVMCValues, ACallRunsWhicheverTestDecides) {
  for (llvm::StringRef Joined :
       {"or i1 %clear, %went", "and i1 %clear, %went", "or i1 %went, %clear",
        "and i1 %went, %clear"}) {
    SCOPED_TRACE(Joined.str());
    expectSamePaths(R"(
define i32 @meant(i32 %a, ptr %out) {
entry:
  %asks = icmp ne i32 %a, 7
  br i1 %asks, label %ask, label %last
ask:
  call void @mark(i32 1)
  %answer = call i32 @again()
  %went = icmp ne i32 %answer, 0
  %bit = and i32 %a, 2
  %clear = icmp eq i32 %bit, 0
  %joined = )" + Joined.str() +
                    R"(
  br i1 %joined, label %taken, label %last
taken:
  call void @mark(i32 2)
  br label %last
last:
  ret i32 %a
}
)");
  }
}

// Two tests that skip to one place print as one, without an else. That is
// right only where the place prints next. Here the join does, and the skipped
// block stands behind it: before, a failed test ran the join alone.
TEST(LLVMCValues, ACombinedTestSkipsOnlyToWhatPrintsNext) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare void @work(ptr)
define i32 @two_tests(i32 %a, i32 %b, ptr %out) {
entry:
  %low = icmp slt i32 %a, 0
  br i1 %low, label %other, label %second
second:
  %four = icmp eq i32 %b, 4
  br i1 %four, label %both, label %other
join:
  %last = getelementptr i32, ptr %out, i64 2
  store i32 7, ptr %last, align 4
  ret i32 %b
both:
  call void @work(ptr %out)
  %after = getelementptr i32, ptr %out, i64 1
  store i32 11, ptr %after, align 4
  br label %join
other:
  store i32 20, ptr %out, align 4
  br label %join
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS));
  Source += R"c(
void work(void* out) { *(uint32_t *)out = 10; }
int main(void) {
  static const uint32_t a[4] = {1, 1, 0x80000000u, 0x80000000u};
  static const uint32_t b[4] = {4, 5, 4, 5};
  static const uint32_t want[4][3] = {
      {10, 11, 7}, {20, 0, 7}, {20, 0, 7}, {20, 0, 7}};
  for (int way = 0; way < 4; ++way) {
    uint32_t out[3] = {0, 0, 0};
    if (two_tests(a[way], b[way], out) != b[way]) return 1;
    for (int i = 0; i < 3; ++i)
      if (out[i] != want[way][i]) return 2;
  }
  return 0;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

// A landing pad prints as code no C path reaches, so a call's normal edge
// is its only way on. Its destination here only jumps, past the handler
// laid out next: before, the call ran on into the handler.
TEST(LLVMCValues, ACallWithALandingPadGoesOnWhereItsNormalEdgeGoes) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i64 @raise_when(i64)
declare void @handled(i64)
declare i32 @__gxx_personality_v0(...)
define i64 @catch_value(i64 %a) personality ptr @__gxx_personality_v0 {
entry:
  %r = invoke i64 @raise_when(i64 %a) to label %cont unwind label %lpad
cont:
  br label %done
handler:
  call void @handled(i64 %a)
  br label %done
done:
  %v = phi i64 [ %r, %cont ], [ -8, %handler ]
  ret i64 %v
lpad:
  %lp = landingpad { ptr, i32 } catch ptr null
  br label %handler
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  // The call's value reaches the join, and the call jumps there.
  const size_t Call = Source.find("raise_when(a);");
  const size_t Handler = Source.find("handled(a);");
  ASSERT_NE(Call, std::string::npos) << Source;
  ASSERT_NE(Handler, std::string::npos) << Source;
  EXPECT_NE(Source.substr(Call, Handler - Call).find("goto L_done;"),
            std::string::npos)
      << Source;
  Source += R"c(
#include <stdlib.h>
uint64_t raise_when(uint64_t value) { return value + 1; }
void handled(uint64_t value) { (void)value; abort(); }
int main(void) { return catch_value(4) == 5 ? 0 : 1; }
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

// The same call whose destination only jumps to the block printed next: it
// falls through, with the copy of the edge it passes on. Before, it left the
// join's variable unset.
TEST(LLVMCValues, ACallWithALandingPadCopiesThroughABlockThatOnlyJumps) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i64 @raise_next(i64)
declare void @handled(i64)
declare i32 @__gxx_personality_v0(...)
define i64 @catch_next(i64 %a) personality ptr @__gxx_personality_v0 {
entry:
  %got = invoke i64 @raise_next(i64 %a) to label %cont unwind label %lpad
cont:
  br label %done
done:
  %v = phi i64 [ %got, %cont ], [ -8, %handler ]
  ret i64 %v
handler:
  call void @handled(i64 %a)
  br label %done
lpad:
  %lp = landingpad { ptr, i32 } catch ptr null
  br label %handler
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  const size_t Call = Source.find("raise_next(a);");
  ASSERT_NE(Call, std::string::npos) << Source;
  const size_t Return = Source.find("return", Call);
  ASSERT_NE(Return, std::string::npos) << Source;
  EXPECT_NE(Source.substr(Call, Return - Call).find(" = got"),
            std::string::npos)
      << Source;
  Source += R"c(
#include <stdlib.h>
uint64_t raise_next(uint64_t value) { return value + 1; }
void handled(uint64_t value) { (void)value; abort(); }
int main(void) { return catch_next(4) == 5 ? 0 : 1; }
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

// A call through a table slot prints the slot's reads inside the callee, so
// those reads lose their statements. Here code other than the call reads
// both, the slot to test it and the table to read the next field, as drop
// glue for a boxed trait object does: before, those reads named variables
// nothing assigned.
TEST(LLVMCValues, ATableCallFoldsOnlyReadsNothingElseReads) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
define i64 @drop(i64 %object, i64 %x) {
entry:
  %m = inttoptr i64 %object to ptr
  %table = load i64, ptr %m, align 1
  %first = inttoptr i64 %table to ptr
  %slot = load i64, ptr %first, align 1
  %none = icmp eq i64 %slot, 0
  br i1 %none, label %size, label %call
call:
  %target = inttoptr i64 %slot to ptr
  %ignored = call i64 %target(i64 %x)
  br label %size
size:
  %next = add i64 %table, 8
  %field = inttoptr i64 %next to ptr
  %bytes = load i64, ptr %field, align 1
  ret i64 %bytes
}
define i64 @two(i64 %object, i64 %x) {
entry:
  %m = inttoptr i64 %object to ptr
  %table = load i64, ptr %m, align 1
  %a1 = add i64 %table, 16
  %s1 = inttoptr i64 %a1 to ptr
  %f1 = load i64, ptr %s1, align 1
  %p1 = inttoptr i64 %f1 to ptr
  %r1 = call i64 %p1(i64 %x)
  %a2 = add i64 %table, 24
  %s2 = inttoptr i64 %a2 to ptr
  %f2 = load i64, ptr %s2, align 1
  %p2 = inttoptr i64 %f2 to ptr
  %r2 = call i64 %p2(i64 %r1)
  ret i64 %r2
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source += R"c(
static uint64_t seen;
static uint64_t record(uint64_t value) { seen = value; return 0; }
static uint64_t twice(uint64_t value) { return value * 2; }
static uint64_t plus_one(uint64_t value) { return value + 1; }
static uint64_t table[4];
int main(void) {
  uint64_t object = (uint64_t)(uintptr_t)table;
  table[0] = (uint64_t)(uintptr_t)&record;
  table[1] = 24;
  if (drop((uint64_t)(uintptr_t)&object, 5) != 24 || seen != 5)
    return 1;
  table[0] = 0;
  seen = 0;
  if (drop((uint64_t)(uintptr_t)&object, 6) != 24 || seen != 0)
    return 2;
  table[2] = (uint64_t)(uintptr_t)&twice;
  table[3] = (uint64_t)(uintptr_t)&plus_one;
  return two((uint64_t)(uintptr_t)&object, 20) == 41 ? 0 : 3;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, AvailabilityPhiSwapsKeepUnknownIterationsGuarded) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i32 @missing() "neverd.source.unknown-value"
define i32 @alternating(i32 %count) {
entry:
  %absent = call i32 @missing()
  br label %loop
loop:
  %left = phi i32 [23, %entry], [%right, %again]
  %right = phi i32 [%absent, %entry], [%left, %again]
  %remaining = phi i32 [%count, %entry], [%next, %again]
  %done = icmp eq i32 %remaining, 0
  br i1 %done, label %exit, label %again
again:
  %next = sub i32 %remaining, 1
  br label %loop
exit:
  ret i32 %left
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("no recovered machine state"), std::string::npos)
      << Source;
  Source += R"c(
#include <signal.h>
#include <stdlib.h>
static void expected_unknown(int code) { (void)code; _Exit(0); }
int main(void) {
  for (unsigned i = 0; i != 32; i += 2)
    if (alternating(i) != 23) return 1;
  if (signal(SIGILL, expected_unknown) == SIG_ERR) return 2;
#ifdef SIGTRAP
  if (signal(SIGTRAP, expected_unknown) == SIG_ERR) return 2;
#endif
  (void)alternating(1);
  return 3;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, AvailabilityNarrowZeroTestCannotEquateWholeWords) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Module = parseAssemblyString(R"(
declare i32 @missing() "neverd.source.unknown-value"
define i32 @observed(i32 %left, i32 %right) {
entry:
  %absent = call i32 @missing()
  %same = icmp eq i32 %left, %right
  br i1 %same, label %known, label %unknown
known:
  br label %join
unknown:
  br label %join
join:
  %payload = phi i32 [17, %known], [%absent, %unknown]
  %difference = sub i32 %left, %right
  %byte = trunc i32 %difference to i8
  %zero = icmp eq i8 %byte, 0
  br i1 %zero, label %observe, label %ignore
observe:
  ret i32 %payload
ignore:
  ret i32 0
}
)",
                                    Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("no recovered machine state"), std::string::npos)
      << Source;
  Source += R"c(
#include <signal.h>
#include <stdlib.h>
static void expected_unknown(int code) { (void)code; _Exit(0); }
int main(void) {
  if (observed(7, 7) != 17 || observed(7, 8) != 0) return 1;
  if (signal(SIGILL, expected_unknown) == SIG_ERR) return 2;
#ifdef SIGTRAP
  if (signal(SIGTRAP, expected_unknown) == SIG_ERR) return 2;
#endif
  (void)observed(256, 0);
  return 3;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, IntegerSlicesRetainFreezeAndPoisonPromises) {
  using namespace llvm;
  for (unsigned Case = 0; Case != 6; ++Case) {
    SCOPED_TRACE(Case);
    LLVMContext Context;
    Module Module("slice-boundaries", Context);
    auto *I64 = Type::getInt64Ty(Context);
    auto *F = Function::Create(
        FunctionType::get(Type::getInt8Ty(Context), {I64}, false),
        GlobalValue::ExternalLinkage, "test", Module);
    IRBuilder<NoFolder> B(BasicBlock::Create(Context, "entry", F));
    Value *Packed = B.CreateAnd(F->getArg(0), B.getInt64(255));
    if (Case == 0)
      Packed = B.CreateFreeze(Packed);
    if (Case == 1)
      Packed = B.CreateShl(Packed, B.getInt64(1), "", true);
    if (Case == 2)
      Packed = B.CreateLShr(Packed, B.getInt64(1), "", true);
    if (Case == 3)
      Packed = B.CreateOr(Packed, PoisonValue::get(I64));
    auto *Slice = cast<TruncInst>(B.CreateTrunc(Packed, B.getInt8Ty()));
    if (Case == 4)
      Slice->setHasNoUnsignedWrap(true);
    if (Case == 5)
      Slice->setHasNoSignedWrap(true);
    B.CreateRet(Slice);
    ASSERT_FALSE(verifyModule(Module, &errs()));
    std::string Before, After;
    raw_string_ostream BeforeOS(Before), AfterOS(After);
    Module.print(BeforeOS, nullptr);
    EXPECT_FALSE(neverd::llvmc::simplifyIntegerSlices(*F));
    Module.print(AfterOS, nullptr);
    EXPECT_EQ(Before, After);
  }
}

TEST(LLVMCValues, IntegerSlicesFollowWideProducersWithoutObservingUpperState) {
  using namespace llvm;
  for (unsigned Width : {64u, 80u, 128u})
    for (unsigned Start : {0u, Width - 16})
      for (bool DirectWide : {false, true})
        for (bool ObserveUnknown : {false, true}) {
          SCOPED_TRACE(Width);
          SCOPED_TRACE(DirectWide);
          SCOPED_TRACE(Start);
          SCOPED_TRACE(ObserveUnknown);
          LLVMContext Context;
          Module Module("wide-slice", Context);
          Module.setDataLayout("e-p:64:64");
          auto *I16 = Type::getInt16Ty(Context);
          auto *I64 = Type::getInt64Ty(Context);
          auto *Wide = IntegerType::get(Context, Width);
          auto *Word = DirectWide ? Wide : I64;
          auto *F = Function::Create(
              FunctionType::get(I16, {PointerType::getUnqual(Context)}, false),
              GlobalValue::ExternalLinkage, "wide_slice", Module);
          IRBuilder<> B(BasicBlock::Create(Context, "entry", F));
          auto *Load = B.CreateAlignedLoad(Wide, F->getArg(0), Align(1));
          auto *Low = B.CreateZExtOrTrunc(
              B.CreateLShr(Load, ConstantInt::get(Wide, Start)), Word);
          auto *Known =
              B.CreateAnd(B.CreateTrunc(Low, I16), B.getInt16(0x4700));
          auto *Unknown = neverd::llvm_source_unknown::createEntrySeed(B, Word);
          APInt UpperMask = APInt::getHighBitsSet(Word->getBitWidth(),
                                                  Word->getBitWidth() - 16);
          if (ObserveUnknown)
            UpperMask.setBit(0);
          auto *Upper = B.CreateAnd(Unknown, ConstantInt::get(Word, UpperMask));
          B.CreateRet(
              B.CreateTrunc(B.CreateOr(Upper, B.CreateZExt(Known, Word)), I16));
          ASSERT_FALSE(verifyModule(Module, &errs()));
          std::string Before;
          raw_string_ostream BeforeOS(Before);
          Module.print(BeforeOS, nullptr);
          for (bool PreserveTypes : {false, true}) {
            SCOPED_TRACE(PreserveTypes);
            neverd::CEmitterOptions Options;
            Options.PreserveLLVMFunctionTypes = PreserveTypes;
            std::string Source;
            raw_string_ostream OS(Source);
            ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
            EXPECT_EQ(Source.find("no recovered machine state") !=
                          std::string::npos,
                      ObserveUnknown);
            if (ObserveUnknown)
              continue;
            Source += "#define SLICE_BYTE " + std::to_string(Start / 8) + "\n";
            Source += R"c(
int main(void) {
  uint8_t memory[16];
  uint64_t seed = 1;
  for (unsigned i = 0; i < 1024; ++i) {
    for (unsigned j = 0; j < sizeof memory; ++j) {
      seed = seed * UINT64_C(6364136223846793005) + 1;
      memory[j] = (uint8_t)(seed >> 32);
    }
    uint16_t expected = ((uint16_t)memory[SLICE_BYTE] |
                         (uint16_t)memory[SLICE_BYTE + 1] << 8) & 0x4700;
    if (wide_slice(memory) != expected) return 1;
  }
  return 0;
}
)c";
            for (StringRef Level : {"-O0", "-O2"})
              compileAndRun(Source, Level, {}, true);
          }
          std::string After;
          raw_string_ostream AfterOS(After);
          Module.print(AfterOS, nullptr);
          EXPECT_EQ(Before, After);
        }
}

TEST(LLVMCValues, MaskedJoinObservesOnlySelectedCallResultBits) {
  using namespace llvm;
  for (unsigned Mask : {1u, 255u, 257u, 511u}) {
    SCOPED_TRACE(Mask);
    LLVMContext Context;
    Module Module("masked-join", Context);
    Module.setDataLayout("e-p:64:64");
    auto *I32 = Type::getInt32Ty(Context);
    auto *F = Function::Create(FunctionType::get(I32, {I32}, false),
                               GlobalValue::ExternalLinkage, "masked", Module);
    auto *Entry = BasicBlock::Create(Context, "entry", F);
    auto *Call = BasicBlock::Create(Context, "call", F);
    auto *Exit = BasicBlock::Create(Context, "exit", F);
    IRBuilder<> B(Entry);
    B.CreateCondBr(B.CreateIsNull(F->getArg(0)), Exit, Call);
    B.SetInsertPoint(Call);
    auto *Upper = neverd::llvm_source_unknown::createEntrySeed(B, I32);
    auto Byte = Module.getOrInsertFunction("read_byte", B.getInt8Ty(), I32);
    auto *Low = B.CreateZExt(B.CreateCall(Byte, {F->getArg(0)}), I32);
    auto *Combined = B.CreateOr(B.CreateAnd(Upper, ~255u), Low);
    B.CreateBr(Exit);
    B.SetInsertPoint(Exit);
    auto *Joined = B.CreatePHI(I32, 2);
    Joined->addIncoming(B.getInt32(1), Entry);
    Joined->addIncoming(Combined, Call);
    B.CreateRet(B.CreateAnd(Joined, Mask));
    ASSERT_FALSE(verifyModule(Module, &errs()));
    std::string Source;
    raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, {}));
    EXPECT_EQ(Source.find("__builtin_trap") != std::string::npos, Mask > 255)
        << Source;
    EXPECT_NE(Source.find("read_byte("), std::string::npos) << Source;
  }
}

TEST(LLVMCValues, IntegerSlicesKeepCallsVolatileReadsAndWholeWordStores) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Error;
  auto Module = parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare i64 @slice_producer()
define i16 @slice_reference(i16 %value, ptr %memory, ptr %whole) {
  %call = call i64 @slice_producer()
  %observed = load volatile i64, ptr %memory, align 1
  %both = or i64 %call, %observed
  %upper = and i64 %both, -4294901761
  %low = zext i16 %value to i64
  %shift = shl i64 %low, 16
  %packed = or i64 %upper, %shift
  store i64 %packed, ptr %whole, align 1
  %read = lshr i64 %packed, 16
  %slice = trunc i64 %read to i16
  ret i16 %slice
})ir",
                                    Error, Context);
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  std::string Reference;
  raw_string_ostream ReferenceOS(Reference);
  Module->print(ReferenceOS, nullptr);
  auto *F = Module->getFunction("slice_reference");
  F->setName("slice_projected");
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS));
  Source += R"c(
static unsigned calls;
uint64_t slice_producer(void) { ++calls; return UINT64_C(0xfedcba9876543210); }
extern uint16_t slice_reference(uint16_t, void *, void *);
int main(void) {
  uint64_t seed = 1;
  for (unsigned i = 0; i < 1024; ++i) {
    seed = seed * UINT64_C(6364136223846793005) + 1;
    uint64_t a = 0, b = 0;
    calls = 0;
    uint16_t expected = slice_reference((uint16_t)i, &seed, &a);
    if (calls != 1) return 1;
    calls = 0;
    uint16_t actual = slice_projected((uint16_t)i, &seed, &b);
    if (calls != 1 || actual != expected || a != b) return 2;
  }
  return 0;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, Reference, true);
  EXPECT_TRUE(neverd::llvmc::simplifyIntegerSlices(*F));
  EXPECT_EQ(cast<ReturnInst>(F->back().getTerminator())->getReturnValue(),
            F->getArg(0));
  unsigned Reads = 0, Calls = 0, Stores = 0;
  for (const auto &I : F->front()) {
    Reads += isa<LoadInst>(I) && cast<LoadInst>(I).isVolatile();
    Calls += isa<CallInst>(I);
    Stores += isa<StoreInst>(I);
  }
  EXPECT_EQ(Reads, 1u);
  EXPECT_EQ(Calls, 1u);
  EXPECT_EQ(Stores, 1u);
}

TEST(LLVMCValues, IntegerSlicesGiveEachPredecessorOneJoinValue) {
  using namespace llvm;
  LLVMContext Context;
  SMDiagnostic Error;
  // Two switch cases reach the join from one block, so its PHI has two
  // entries for that block, and LLVM requires them to agree. Slicing each
  // entry on its own gave the narrow join two different values for the
  // block, which failed verification and left the C unit empty.
  auto Module = parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
define i16 @cases_reference(i32 %selector, i32 %value) {
entry:
  %wide = mul i32 %value, 65537
  switch i32 %selector, label %other [
    i32 0, label %join
    i32 1, label %join
  ]
other:
  %alternate = xor i32 %value, 21845
  br label %join
join:
  %merged = phi i32 [ %wide, %entry ], [ %wide, %entry ], [ %alternate, %other ]
  %low = trunc i32 %merged to i16
  ret i16 %low
})ir",
                                    Error, Context);
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(verifyModule(*Module, &errs()));
  std::string Reference;
  raw_string_ostream ReferenceOS(Reference);
  Module->print(ReferenceOS, nullptr);
  auto *F = Module->getFunction("cases_reference");
  // The IR function promises only the low 16 bits. Widen them at the C
  // boundary so the caller also gets a defined result on Darwin arm64.
  Reference += R"ir(
define i32 @cases_reference_word(i32 %selector, i32 %value) {
  %low = call i16 @cases_reference(i32 %selector, i32 %value)
  %word = zext i16 %low to i32
  ret i32 %word
}
)ir";
  F->setName("cases_projected");
  std::string Source;
  raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS));
  Source += R"c(
extern uint32_t cases_reference_word(uint32_t, uint32_t);
int main(void) {
  uint32_t seed = 1;
  for (uint32_t selector = 0; selector < 4; ++selector)
    for (unsigned i = 0; i < 256; ++i) {
      seed = seed * 1103515245u + 12345u;
      if (cases_projected(selector, seed) != cases_reference_word(selector, seed))
        return 1;
    }
  return 0;
}
)c";
  for (StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, Reference, true);
  EXPECT_TRUE(neverd::llvmc::simplifyIntegerSlices(*F));
  EXPECT_FALSE(verifyFunction(*F, &errs()));
  const PHINode *Narrow = nullptr;
  for (const PHINode &Phi : F->back().phis())
    if (Phi.getType()->isIntegerTy(16))
      Narrow = &Phi;
  ASSERT_NE(Narrow, nullptr);
  SmallVector<const Value *, 2> FromEntry;
  for (unsigned I = 0; I < Narrow->getNumIncomingValues(); ++I)
    if (Narrow->getIncomingBlock(I) == &F->front())
      FromEntry.push_back(Narrow->getIncomingValue(I));
  ASSERT_EQ(FromEntry.size(), 2u);
  EXPECT_EQ(FromEntry[0], FromEntry[1]);
}

TEST(LLVMCValues, ReturnOnlyJoinsKeepEffectsAndFullStatusOnEachEdge) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare i64 @observe_status(i64, ptr)
define i64 @before(i64 %key, ptr %out) {
entry:
  %first = call i64 @observe_status(i64 %key, ptr %out)
  %failed = icmp ne i64 %first, 0
  br i1 %failed, label %common_return, label %next
next:
  %key2 = add i64 %key, 37
  %second = call i64 @observe_status(i64 %key2, ptr %out)
  %failed2 = icmp ne i64 %second, 0
  br i1 %failed2, label %common_return, label %success
success:
  %p = getelementptr i64, ptr %out, i64 1
  store volatile i64 123, ptr %p, align 8
  br label %common_return
common_return:
  %joined_status = phi i64 [ %first, %entry ], [ %second, %next ], [ 0, %success ]
  ret i64 %joined_status
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Reference;
  llvm::raw_string_ostream ReferenceOS(Reference);
  Module->print(ReferenceOS, nullptr);
  Module->getFunction("before")->setName("after");
  std::string Original;
  llvm::raw_string_ostream OriginalOS(Original);
  Module->print(OriginalOS, nullptr);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_EQ(Source.find("common_return"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("joined_status"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("goto L_return_edge"), std::string::npos) << Source;
  std::string Unchanged;
  llvm::raw_string_ostream UnchangedOS(Unchanged);
  Module->print(UnchangedOS, nullptr);
  EXPECT_EQ(Original, Unchanged);
  Source += R"c(
extern uint64_t before(uint64_t,void*);
static unsigned mode,calls;
uint64_t observe_status(uint64_t key,void *out) {
  ++calls;uint64_t *p=out;p[0]=p[0]*31+key;
  if(calls==mode) return key|UINT64_C(0xfedc000000000001);
  return 0;
}
int main(void) {
  for(mode=0;mode<3;mode++) for(unsigned k=0;k<2048;k++) {
    uint64_t a[2]={k*13,0xabc},b[2]={k*13,0xabc};
    calls=0;uint64_t x=before(k,a);unsigned n=calls;
    calls=0;uint64_t y=after(k,b);
    if(x!=y || calls!=n || a[0]!=b[0] || a[1]!=b[1]) return 1;
    if(calls!=(mode==1 ? 1:2) || (mode==0 && b[1]!=123) || (mode!=0 && b[1]!=0xabc)) return 2;
  }
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, Reference, true);
}

TEST(LLVMCValues, ReturnDistributionRetainsEffectsAndProtectedControlFlow) {
  for (unsigned Case = 0; Case != 4; ++Case) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
declare i32 @personality(...)
define i64 @work(i1 %choose, ptr %p) {
entry:
  br i1 %choose, label %left, label %right
left:
  br label %done
right:
  br label %done
done:
  %value = phi i64 [ 11, %left ], [ 17, %right ]
  ret i64 %value
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    auto *F = Module->getFunction("work");
    auto &Done = F->back();
    llvm::IRBuilder<> B(Done.getTerminator());
    if (Case == 0)
      B.CreateStore(B.getInt64(31), F->getArg(1), true);
    else if (Case == 1) {
      auto *Load = B.CreateLoad(B.getInt64Ty(), F->getArg(1), true);
      Done.getTerminator()->setOperand(0, Load);
    } else if (Case == 2)
      F->setPersonalityFn(Module->getFunction("personality"));
    else
      new llvm::GlobalVariable(
          *Module, B.getPtrTy(), true, llvm::GlobalValue::ExternalLinkage,
          llvm::BlockAddress::get(F, &Done), "return_address");
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    std::string Before;
    llvm::raw_string_ostream BeforeOS(Before);
    Module->print(BeforeOS, nullptr);
    EXPECT_FALSE(neverd::llvmc::distributeReturnEdges(*F));
    std::string After;
    llvm::raw_string_ostream AfterOS(After);
    Module->print(AfterOS, nullptr);
    EXPECT_EQ(Before, After);
  }
}

TEST(LLVMCValues, ConciseGEPsKeepSignedIndicesAndAddressWidthWrapping) {
  for (unsigned Bits : {32u, 64u}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
define i64 @address_bits(ptr %base, i8 %small, i64 %wide) {
  %a = getelementptr [16 x i32], ptr %base, i64 %wide, i8 %small
  %b = getelementptr i8, ptr %a, i64 -19
  %bits = ptrtoint ptr %b to i64
  ret i64 %bits
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setDataLayout(Bits == 32 ? "e-p:32:32" : "e-p:64:64");
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
    EXPECT_EQ(Source.find("(uint" + std::to_string(Bits) + "_t)0x"),
              std::string::npos);
    Source += "\n#define ADDRESS_BITS " + std::to_string(Bits) + "\n";
    Source += R"c(
int main(void) {
  for(unsigned k=0;k<4096;k++) {
    uint64_t base=UINT64_C(0xfffffffffffeff00)+(uint64_t)k*77;
    uint64_t wide=UINT64_C(0xabcdef0012345678)+(uint64_t)k*123;
    uint8_t small=(uint8_t)k;
    uint64_t expected=base+wide*64+(uint64_t)(int64_t)(int8_t)small*4-19;
    if(ADDRESS_BITS==32) expected=(uint32_t)expected;
    if(address_bits((void*)(uintptr_t)base,small,wide)!=expected) return 1;
  }
  return 0;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, true);
  }
}

TEST(LLVMCValues, FrameBaseOffsetsUseThePointerIndexWidth) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:32:32"
define void @frame_offset() {
entry:
  %frame = alloca [64 x i8], align 8
  %frame_end = getelementptr i8, ptr %frame, i64 4294967328
  store i8 7, ptr %frame_end
  ret void
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  const auto &Frame = llvm::cast<llvm::AllocaInst>(
      Module->getFunction("frame_offset")->getEntryBlock().front());
  // GEP truncates the index before pointer arithmetic: 2^32 + 32 is 32
  // in the guest's 32-bit address domain, and outside the frame at 64 bits.
  EXPECT_EQ(
      neverd::llvmc::syntheticFrameBaseOffset(Frame, Module->getDataLayout()),
      32u);
  EXPECT_FALSE(neverd::llvmc::syntheticFrameBaseOffset(
      Frame, llvm::DataLayout("e-p:64:64")));
  EXPECT_FALSE(neverd::llvmc::syntheticFrameBaseOffset(
      Frame, llvm::DataLayout("e-p:128:128")));
}

void checkSelectedTableStorage(bool NativeI386) {
  for (auto Arch : NativeI386
                       ? std::vector{neverd::Arch::X86, neverd::Arch::ARM}
                       : std::vector{neverd::Arch::X64, neverd::Arch::AArch64})
    for (auto Format : {neverd::BinaryFormat::ELF, neverd::BinaryFormat::COFF,
                        neverd::BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Arch));
      SCOPED_TRACE(static_cast<int>(Format));
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Error;
      auto Module = llvm::parseAssemblyString(R"ir(
@selected_values = private constant [4 x i32] [i32 73, i32 19, i32 211, i32 6]
@unrelated_values = private constant [2 x i32] [i32 999, i32 888]
define i32 @table_selection(i32 %index) {
  %slot = getelementptr [4 x i32], ptr @selected_values, i32 0, i32 %index
  %value = load i32, ptr %slot
  ret i32 %value
}
)ir",
                                              Error, Context);
      ASSERT_TRUE(Module) << Error.getMessage().str();
      Module->setDataLayout(
          Arch == neverd::Arch::X86 || Arch == neverd::Arch::ARM ? "e-p:32:32"
                                                                 : "e-p:64:64");
      neverd::CEmitterOptions Options;
      Options.TheArch = Arch;
      Options.Format = Format;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          neverd::LLVMCEmitter().emit(*Module, Out, Options, nullptr, nullptr,
                                      Module->getFunction("table_selection")));
      EXPECT_EQ(Source.find("unrelated_values"), std::string::npos);
      const std::string Main = R"(
int main(void) {
  const uint32_t expected[] = {73, 19, 211, 6};
  for (uint32_t i = 0; i < 4; ++i)
    if (table_selection(i) != expected[i]) return 1;
  return 0;
}
)";
      for (llvm::StringRef Optimization : {"-O0", "-O2"})
        compileAndRun(Source + Main, Optimization, {}, true, NativeI386);
    }
}

TEST(LLVMCValues, SelectedFunctionKeepsSynthesizedTableStorage) {
  checkSelectedTableStorage(false);
}

TEST(LLVMCValues, SelectedFunctionKeeps32BitSynthesizedTableStorage) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
  checkSelectedTableStorage(true);
#else
  GTEST_SKIP() << "32-bit scalar C execution requires Linux i386 support";
#endif
}

TEST(LLVMCValues, ZeroLengthStorageKeepsItsAddressWithoutAnElement) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
%Row = type { i32 }
@empty_rows = internal constant [0 x %Row] zeroinitializer
@__nd_data_3000.data = internal global [0 x i8] zeroinitializer
@two_words = internal global [2 x i32] zeroinitializer
define i64 @row_address() {
  ret i64 ptrtoint (ptr @empty_rows to i64)
}
define i64 @byte_address() {
  ret i64 ptrtoint (ptr @__nd_data_3000.data to i64)
}
define i32 @read_word(i32 %index) {
  %at = getelementptr [2 x i32], ptr @two_words, i32 0, i32 %index
  %word = load i32, ptr %at
  ret i32 %word
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  Source += R"c(
_Static_assert(sizeof(empty_rows) == 0, "record storage");
_Static_assert(sizeof(unk_3000) == 0, "image storage");
int main(void) {
  return row_address() != (uintptr_t)empty_rows ||
         byte_address() != (uintptr_t)unk_3000 ||
         read_word(0) || read_word(1);
}
)c";
  compileAndRun(Source, "-O2", {}, true, false, {}, {},
                {"-Werror=excess-initializers"});
}

TEST(LLVMCValues, SelectedGlobalInitializersKeepForwardStorageAndProviders) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
@selected_storage = internal global [1 x ptr] [ptr @later_storage]
@selected_provider = internal global [1 x ptr] [ptr @fragment_provider]
@later_storage = internal global [2 x i32] [i32 23, i32 41]
@unused_storage = internal global [1 x ptr] [ptr @unused_provider]
declare i32 @fragment_provider(i32)
declare i32 @unused_provider(i32)
define i32 @selected_dependencies(i32 %index) {
  %base = load ptr, ptr @selected_storage
  %slot = getelementptr i32, ptr %base, i32 %index
  %value = load i32, ptr %slot
  %callee = load ptr, ptr @selected_provider
  %result = call i32 %callee(i32 %value)
  ret i32 %result
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(
      *Module, Out, Options, nullptr, nullptr,
      Module->getFunction("selected_dependencies")));
  EXPECT_EQ(Source.find("unused_storage"), std::string::npos);
  EXPECT_EQ(Source.find("unused_provider"), std::string::npos);
  const std::string Runtime = R"(
uint32_t fragment_provider(uint32_t value) { return value * 7; }
int main(void) {
  return selected_dependencies(0) != 161 || selected_dependencies(1) != 287;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Runtime, Optimization, {}, true);
}

TEST(LLVMCValues, SelectedScalarCallsDeclareExternalAndUnemittedProviders) {
  llvm::LLVMContext Context;
  llvm::Module Module("scalar-fragment", Context);
  Module.setDataLayout("e-p:64:64");
  Module.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  auto *Word = llvm::Type::getInt64Ty(Context);
  auto *Signature = llvm::FunctionType::get(Word, {Word}, false);
  auto *External =
      llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage,
                             "fragment_external", Module);
  auto *Caller = llvm::Function::Create(
      Signature, llvm::GlobalValue::ExternalLinkage, "fragment_call", Module);
  auto *Defined =
      llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage,
                             "fragment_defined", Module);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Defined));
  B.CreateRet(B.CreateAdd(Defined->getArg(0), B.getInt64(11)));
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
  auto *First = B.CreateCall(External, {Caller->getArg(0)});
  auto *Second = B.CreateCall(Defined, {Caller->getArg(0)});
  B.CreateRet(B.CreateXor(First, Second));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options, nullptr,
                                          nullptr, Caller));
  EXPECT_NE(Source.find("fragment_external(uint64_t);"), std::string::npos);
  EXPECT_NE(Source.find("fragment_defined(uint64_t);"), std::string::npos);
  const std::string Reference = R"(
define i64 @fragment_external(i64 %x) {
  %value = xor i64 %x, 2305843009213693952
  ret i64 %value
}
define i64 @fragment_defined(i64 %x) {
  %value = add i64 %x, 11
  ret i64 %value
}
)";
  const std::string Main = R"(
int main(void) {
  const uint64_t inputs[] = {0, 1, 77, UINT64_MAX, UINT64_C(1) << 63};
  for (unsigned i = 0; i < 5; ++i) {
    uint64_t x = inputs[i];
    if (fragment_call(x) != ((x ^ (UINT64_C(1) << 61)) ^ (x + 11)))
      return 1;
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source + Main, Optimization, Reference);
}

TEST(LLVMCValues, VariadicCallSiteKeepsWindowsFloatingRegisterDuplicates) {
  using namespace neverd;
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() !=
      llvm::Triple::x86_64)
    GTEST_SKIP() << "Native Windows x64 ABI execution requires x64";
  for (bool Preserve : {false, true}) {
    SCOPED_TRACE(Preserve);
    llvm::LLVMContext Context;
    llvm::Module Module("call-site-varargs", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    auto *Declared = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt64Ty(), {Builder.getInt32Ty()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "observed_callee", Module);
    auto *Caller = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt64Ty(), false),
        llvm::GlobalValue::ExternalLinkage, "call_site", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
    auto *SiteType = llvm::FunctionType::get(Builder.getInt64Ty(),
                                             {Builder.getInt32Ty()}, true);
    auto *Call =
        Builder.CreateCall(SiteType, Declared,
                           {Builder.getInt32(7),
                            llvm::ConstantFP::get(Builder.getDoubleTy(), 1.5)});
    Call->setCallingConv(llvm::CallingConv::Win64);
    Builder.CreateRet(Call);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.PreserveLLVMFunctionTypes = Preserve;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Output, Options));
    // Keep the ordinary declaration intact. The exact call owns its ellipsis,
    // FP carriers and ABI; a compiler must not substitute the declaration's
    // non-variadic convention while lowering a cast to that call type.
    ASSERT_NE(Source.find("observed_callee(uint32_t);"), std::string::npos)
        << Source;
    const std::string Harness = R"(
#include <stdint.h>
#if defined(_MSC_VER) && defined(_M_X64)
#include <stdarg.h>
#define ABI
#else
#define ABI __attribute__((ms_abi))
#define va_list __builtin_ms_va_list
#define va_start(ap, last) __builtin_ms_va_start(ap, last)
#define va_arg(ap, type) __builtin_va_arg(ap, type)
#define va_end(ap) __builtin_ms_va_end(ap)
#endif
static unsigned calls, errors;
uint64_t ABI observed_callee(uint32_t first, ...) {
  va_list ap; va_start(ap, first); ++calls;
  errors += va_arg(ap, double) != 1.5; va_end(ap); return first;
}
extern uint64_t call_site(void);
int main(void) { return call_site() != 7 || calls != 1 || errors; }
)";
    for (llvm::StringRef Optimization : {"-O0", "-O2"})
      compileAndRun(Source, Optimization, {}, false, false, {}, Harness);
  }
}

TEST(LLVMCValues, AFixedCallSiteKeepsItsOwnCallingConvention) {
  using namespace neverd;
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() !=
      llvm::Triple::x86_64)
    GTEST_SKIP() << "Native Windows x64 ABI execution requires x64";
  for (bool Preserve : {false, true}) {
    SCOPED_TRACE(Preserve);
    llvm::LLVMContext Context;
    llvm::Module Module("call-site-convention", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    auto *Declared = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt64Ty(), {Builder.getInt32Ty()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "observed_callee", Module);
    auto *Caller = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt64Ty(), false),
        llvm::GlobalValue::ExternalLinkage, "call_site", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
    auto *Call = Builder.CreateCall(Declared, {Builder.getInt32(7)});
    Call->setCallingConv(llvm::CallingConv::Win64);
    Builder.CreateRet(Call);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.PreserveLLVMFunctionTypes = Preserve;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, Output, Options));
    ASSERT_NE(Source.find("observed_callee(uint32_t);"), std::string::npos)
        << Source;
    const std::string Harness = R"(
#include <stdint.h>
#if defined(_MSC_VER) && defined(_M_X64)
#define ABI
#else
#define ABI __attribute__((ms_abi))
#endif
static unsigned calls, errors;
uint64_t ABI observed_callee(uint32_t first) {
  ++calls; errors += first != 7; return first;
}
extern uint64_t call_site(void);
int main(void) { return call_site() != 7 || calls != 1 || errors; }
)";
    for (llvm::StringRef Optimization : {"-O0", "-O2"})
      compileAndRun(Source, Optimization, {}, false, false, {}, Harness);
  }
}

TEST(LLVMCValues, AUnitLeavesOutOnlyTheDefinitionItCannotWrite) {
  // LLVM C refuses a compare-exchange whose synchronization scope the C
  // builtin cannot state: a unit that lists what it leaves out keeps the
  // others.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define i64 @before_exchange(i64 %x) {
  %r = add i64 %x, 1
  ret i64 %r
}
define i1 @scoped_exchange(ptr %p, i64 %expected, i64 %desired) {
  %exchange = cmpxchg ptr %p, i64 %expected, i64 %desired syncscope("singlethread") seq_cst seq_cst
  %ok = extractvalue { i64, i1 } %exchange, 1
  ret i1 %ok
}
define i64 @after_exchange(i64 %x) {
  %r = mul i64 %x, 3
  ret i64 %r
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("aarch64-linux-gnu"));
  Module->setDataLayout("e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128");
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::AArch64;
  Options.EmitIncludes = false;
  std::vector<neverd::CEmitterOptions::RefusedDefinition> Refused;
  Options.RefusedDefinitions = &Refused;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  ASSERT_EQ(Refused.size(), 1u) << Source;
  EXPECT_EQ(Refused.front().Name, "scoped_exchange");
  EXPECT_EQ(Refused.front().Reason, "unsupported LLVM C cmpxchg shape");
  // Each kept definition is written; the left-out one is only declared.
  const auto Defines = [&](llvm::StringRef Name) {
    llvm::SmallVector<llvm::StringRef> Lines;
    llvm::StringRef(Source).split(Lines, '\n');
    return llvm::any_of(Lines, [&](llvm::StringRef Line) {
      return Line.contains((Name + "(").str()) && Line.ends_with(") {");
    });
  };
  EXPECT_TRUE(Defines("before_exchange")) << Source;
  EXPECT_TRUE(Defines("after_exchange")) << Source;
  EXPECT_FALSE(Defines("scoped_exchange")) << Source;
  // Without the list, the definition fails the unit.
  Options.RefusedDefinitions = nullptr;
  std::string Unit;
  llvm::raw_string_ostream UnitOS(Unit);
  EXPECT_THROW(neverd::LLVMCEmitter().emit(*Module, UnitOS, Options),
               std::runtime_error);
}

TEST(LLVMCValues, AnImageObjectTakesAFrameAddressAsItsInteger) {
  // A frame address stored into image storage as an integer is spelled as
  // an address by the pointer-offset printer. The object has the integer
  // type of its storage, so the store converts it, as other integer stores
  // do: assigning the address itself is a constraint violation C compilers
  // reject (-Wint-conversion).
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@__nd_data_6000 = external global i64
define i64 @keep_frame() {
entry:
  %frame = alloca [16 x i8], align 16
  %slot = getelementptr i8, ptr %frame, i64 8
  %bits = ptrtoint ptr %slot to i64
  store i64 %bits, ptr @__nd_data_6000, align 8
  ret i64 %bits
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::BinaryImage Img;
  Img.Arch = neverd::Arch::X64;
  Img.Bits = neverd::Bitness::Bits64;
  Img.Format = neverd::BinaryFormat::ELF;
  neverd::Segment Data;
  Data.Name = ".data";
  Data.VA = 0x6000;
  Data.Size = 8;
  Data.Flags = neverd::SegmentFlags::Readable | neverd::SegmentFlags::Writable;
  Data.Data.assign(8, 0);
  Img.Segments.push_back(std::move(Data));
  neverd::Symbol Object;
  Object.Name = "kept_frame";
  Object.Addr = 0x6000;
  Object.Size = 8;
  Img.Symbols.push_back(Object);
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::ELF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Img));
  EXPECT_NE(Source.find("kept_frame = (uint64_t)(uintptr_t)("),
            std::string::npos)
      << Source;
  Source += R"c(
uint64_t kept_frame;
int main(void) { return keep_frame() == kept_frame ? 0 : 1; }
)c";
  compileAndRun(Source, "-O0");
}

TEST(LLVMCValues, AUnitLeavesOutOnlyStorageNamingAnotherFunctionsBlock) {
  // C spells a block's address only in a label table its own function
  // defines. Storage another function reads, whose initializer names that
  // block, stays declared only, with why, where the unit lists what it leaves
  // out; it is declared extern, as a static declaration would define it as
  // zeros, and every function is kept.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
@resume_table = internal global [2 x ptr] [ptr blockaddress(@owner, %resume), ptr null]
define i64 @owner() {
entry:
  br label %resume
resume:
  ret i64 17
}
define ptr @reader(i64 %i) {
  %slot = getelementptr [2 x ptr], ptr @resume_table, i64 0, i64 %i
  %v = load ptr, ptr %slot
  ret ptr %v
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
  Module->setDataLayout("e-m:e-p:64:64-i64:64-n8:16:32:64-S128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X64;
  Options.Format = neverd::BinaryFormat::ELF;
  Options.EmitIncludes = false;
  std::vector<neverd::CEmitterOptions::RefusedDefinition> Refused;
  Options.RefusedDefinitions = &Refused;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  ASSERT_EQ(Refused.size(), 1u) << Source;
  EXPECT_EQ(Refused.front().Name, "resume_table");
  EXPECT_NE(Refused.front().Reason.find("blockaddress(@owner, %resume)"),
            std::string::npos)
      << Refused.front().Reason;
  llvm::SmallVector<llvm::StringRef> Lines;
  llvm::StringRef(Source).split(Lines, '\n');
  const auto Has = [&](auto Predicate) {
    return llvm::any_of(Lines, Predicate);
  };
  EXPECT_TRUE(Has([](llvm::StringRef Line) {
    return Line.contains("extern ") && Line.ends_with(" resume_table[2];");
  })) << Source;
  EXPECT_FALSE(Has([](llvm::StringRef Line) {
    return Line.contains("resume_table[2] =") ||
           (Line.contains("static ") && Line.contains("resume_table"));
  })) << Source;
  EXPECT_TRUE(Has([](llvm::StringRef Line) {
    return Line.contains("owner(") && Line.ends_with(") {");
  })) << Source;
  EXPECT_TRUE(Has([](llvm::StringRef Line) {
    return Line.contains("reader(") && Line.ends_with(") {");
  })) << Source;
  // Without the list, the storage fails the unit.
  Options.RefusedDefinitions = nullptr;
  std::string Unit;
  llvm::raw_string_ostream UnitOS(Unit);
  EXPECT_THROW(neverd::LLVMCEmitter().emit(*Module, UnitOS, Options),
               std::runtime_error);
}

TEST(LLVMCValues, AUnitLeavesOutOnlyTheDefinitionThatFailsVerification) {
  // A definition whose IR fails verification has no C, as one whose C throws
  // has none: a unit that lists what it leaves out names the verifier's
  // finding and keeps the others, which call it as a declaration. The unit
  // was empty before, and its caller printed nothing but notes.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define i64 @before_join(i64 %x) {
  %r = add i64 %x, 1
  ret i64 %r
}
define i64 @broken_join(i32 %selector, i64 %x) {
entry:
  %a = add i64 %x, 1
  %b = add i64 %x, 2
  switch i32 %selector, label %join [ i32 0, label %join ]
join:
  %merged = phi i64 [ %a, %entry ], [ %b, %entry ]
  ret i64 %merged
}
define i64 @calls_join(i64 %x) {
  %r = call i64 @broken_join(i32 1, i64 %x)
  ret i64 %r
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("aarch64-linux-gnu"));
  Module->setDataLayout("e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128");
  ASSERT_TRUE(llvm::verifyModule(*Module));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::AArch64;
  Options.EmitIncludes = false;
  std::vector<neverd::CEmitterOptions::RefusedDefinition> Refused;
  Options.RefusedDefinitions = &Refused;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  ASSERT_EQ(Refused.size(), 1u) << Source;
  EXPECT_EQ(Refused.front().Name, "broken_join");
  EXPECT_TRUE(llvm::StringRef(Refused.front().Reason)
                  .starts_with("IR verification failed: PHI node "))
      << Refused.front().Reason;
  const auto Defines = [&](llvm::StringRef Name) {
    llvm::SmallVector<llvm::StringRef> Lines;
    llvm::StringRef(Source).split(Lines, '\n');
    return llvm::any_of(Lines, [&](llvm::StringRef Line) {
      return Line.contains((Name + "(").str()) && Line.ends_with(") {");
    });
  };
  EXPECT_TRUE(Defines("before_join")) << Source;
  EXPECT_TRUE(Defines("calls_join")) << Source;
  EXPECT_FALSE(Defines("broken_join")) << Source;
  EXPECT_NE(Source.find("broken_join("), std::string::npos) << Source;
  // The caller's module keeps the body it gave.
  EXPECT_FALSE(Module->getFunction("broken_join")->isDeclaration());
  // Without the list, the unit fails.
  Options.RefusedDefinitions = nullptr;
  std::string Unit;
  llvm::raw_string_ostream UnitOS(Unit);
  EXPECT_FALSE(neverd::LLVMCEmitter().emit(*Module, UnitOS, Options));
  EXPECT_TRUE(Unit.empty()) << Unit;
}

TEST(LLVMCValues, EarlyBodyRefusalRetainsTheCalleeDeclaration) {
  for (bool CalleeLast : {false, true}) {
    SCOPED_TRACE(CalleeLast);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
declare void @take_address(i64, ptr)
define i64 @resume_owner() {
entry:
  br label %resume
resume:
  ret i64 17
}
define void @refused_callback(i1 %condition, ptr %frame) noinline optnone {
entry:
  br i1 %condition, label %left, label %right
left:
  br label %join
right:
  br label %join
join:
  call void @take_address(i64 ptrtoint (ptr blockaddress(@resume_owner, %resume) to i64), ptr %frame)
  ret void
}
define i64 @retained_caller(ptr %frame) {
  call void @refused_callback(i1 true, ptr %frame)
  ret i64 17
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setTargetTriple(llvm::Triple("x86_64-linux-gnu"));
    Module->setDataLayout("e-m:e-p:64:64-i64:64-n8:16:32:64-S128");
    if (CalleeLast)
      Module->getFunctionList().splice(
          Module->end(), Module->getFunctionList(),
          Module->getFunction("refused_callback")->getIterator());
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.Format = neverd::BinaryFormat::ELF;
    std::vector<neverd::CEmitterOptions::RefusedDefinition> Refused;
    Options.RefusedDefinitions = &Refused;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
    ASSERT_EQ(Refused.size(), 1u) << Source;
    EXPECT_EQ(Refused.front().Name, "refused_callback");
    EXPECT_NE(Refused.front().Reason.find("blockaddress"), std::string::npos);
    llvm::SmallVector<llvm::StringRef> Lines;
    llvm::StringRef(Source).split(Lines, '\n');
    EXPECT_TRUE(llvm::any_of(Lines, [](llvm::StringRef Line) {
      return Line.starts_with("void refused_callback(") && Line.ends_with(");");
    })) << Source;
    EXPECT_FALSE(llvm::any_of(Lines, [](llvm::StringRef Line) {
      return Line.starts_with("void refused_callback(") &&
             Line.ends_with(") {");
    })) << Source;
    // The rejected body remains external. Compile and execute the retained
    // caller against an independently supplied implementation of that ABI.
    const std::string Harness = R"c(
#include <stdint.h>
static void *expected;
static unsigned calls, errors;
void refused_callback(uint8_t condition, void *frame) {
  ++calls;
  errors += condition != 1 || frame != expected;
}
extern uint64_t retained_caller(void *);
int main(void) {
  uint64_t frame = 0;
  expected = &frame;
  return retained_caller(&frame) != 17 || calls != 1 || errors;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, true, false, {}, Harness);
    Options.RefusedDefinitions = nullptr;
    std::string Strict;
    llvm::raw_string_ostream StrictOS(Strict);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(*Module, StrictOS, Options),
                 std::runtime_error);
  }
}

TEST(LLVMCValues, SavedFrameAddressKeepsItsIntegerCarrier) {
  // A finally callback retains stack-register homes, even when its restored
  // link and stack registers have no source-level consumer. Their surviving
  // assignments must still obey the local declarations.
  for (const neverd::Arch Arch : {neverd::Arch::X64, neverd::Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Arch));
    for (const neverd::BinaryFormat Format :
         {neverd::BinaryFormat::ELF, neverd::BinaryFormat::COFF,
          neverd::BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Error;
      auto Module = llvm::parseAssemblyString(R"ir(
declare ptr @llvm.returnaddress.p0(i32)
define void @saved_frame(i8 %condition, ptr %out) noinline optnone {
frame_setup:
  %restored_link = alloca i64, align 8
  %stack = alloca i64, align 8
  %restored_sp = alloca i64, align 8
  %saved = alloca i64, align 8
  %frame = alloca [96 x i8], align 16
  %frame_end = getelementptr inbounds i8, ptr %frame, i64 16
  %rsp_init = ptrtoint ptr %frame_end to i64
  br label %bb_0

bb_0:
  store i64 %rsp_init, ptr %stack, align 8
  %link = call ptr @llvm.returnaddress.p0(i32 0)
  %retaddr = ptrtoint ptr %link to i64
  %stack_value = load i64, ptr %stack, align 8
  %address = add i64 %stack_value, -16
  store i64 %address, ptr %saved, align 8
  %slot_bits = add i64 %address, 8
  %slot = inttoptr i64 %slot_bits to ptr
  store i64 %retaddr, ptr %slot, align 1
  %cond = icmp ne i8 %condition, 0
  br i1 %cond, label %bb_1, label %bb_2

bb_1:
  store i64 99, ptr %out
  br label %bb_3
bb_2:
  store i64 100, ptr %out
  br label %bb_3

bb_3:
  %restore_address = load i64, ptr %saved, align 8
  %read_bits = add i64 %restore_address, 8
  %read_slot = inttoptr i64 %read_bits to ptr
  %link_value = load i64, ptr %read_slot, align 1
  store i64 %link_value, ptr %restored_link, align 8
  %restore_stack = load i64, ptr %saved, align 8
  %stack_end = add i64 %restore_stack, 16
  store i64 %stack_end, ptr %restored_sp, align 8
  ret void
}
)ir",
                                              Error, Context);
      ASSERT_TRUE(Module) << Error.getMessage().str();
      Module->setDataLayout("e-p:64:64-i64:64-n8:16:32:64-S128");
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      neverd::CEmitterOptions Options;
      Options.TheArch = Arch;
      Options.Format = Format;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
      Source += R"c(
int main(void) {
  uint64_t output = 0;
  saved_frame(0, &output);
  if (output != 100) return 1;
  saved_frame(1, &output);
  if (output != 99) return 2;
  return 0;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        compileAndRun(Source, Level, {}, true);
    }
  }
}

namespace {

void checkImageByteFrameStores(bool NativeI386) {
  const auto Architectures =
      NativeI386 ? std::array{neverd::Arch::X86, neverd::Arch::ARM}
                 : std::array{neverd::Arch::X64, neverd::Arch::AArch64};
  for (const auto Arch : Architectures)
    for (const auto Format :
         {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF,
          neverd::BinaryFormat::MachO})
      for (bool Volatile : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(Arch));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(Volatile);
        llvm::LLVMContext Context;
        llvm::SMDiagnostic Error;
        std::string IR = R"ir(
target datalayout = "e-p:64:64-i64:64"
@__nd_data_2000 = internal global [24 x i8] zeroinitializer
define i32 @store_frame_address(i32 %value) {
entry:
  %frame = alloca [32 x i8], align 16
  %base = ptrtoint ptr %frame to i64
  %address = add i64 %base, 8
  %slot = inttoptr i64 %address to ptr
  store i32 %value, ptr %slot, align 1
  %image = getelementptr i8, ptr @__nd_data_2000, i64 1
  store volatile i64 %address, ptr %image, align 1
  %bits = load volatile i64, ptr %image, align 1
  %restored = inttoptr i64 %bits to ptr
  %result = load i32, ptr %restored, align 1
  %before = load i8, ptr @__nd_data_2000, align 1
  %end = getelementptr i8, ptr @__nd_data_2000, i64 9
  %after = load i8, ptr %end, align 1
  %outside = or i8 %before, %after
  %unchanged = icmp eq i8 %outside, 0
  %answer = select i1 %unchanged, i32 %result, i32 0
  ret i32 %answer
}
)ir";
        if (NativeI386) {
          for (const auto &[From, To] :
               {std::pair{"e-p:64:64-i64:64", "e-p:32:32"},
                std::pair{"i64", "i32"}, std::pair{"i32 9", "i32 5"}})
            for (size_t At = IR.find(From); At != std::string::npos;
                 At = IR.find(From, At + std::char_traits<char>::length(To)))
              IR.replace(At, std::char_traits<char>::length(From), To);
        }
        auto Module = llvm::parseAssemblyString(IR, Error, Context);
        ASSERT_TRUE(Module) << Error.getMessage().str();
        for (auto &Block : *Module->getFunction("store_frame_address"))
          for (auto &Inst : Block) {
            if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst))
              if (Store->isVolatile())
                Store->setVolatile(Volatile);
            if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
              if (Load->isVolatile())
                Load->setVolatile(Volatile);
          }
        ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
        neverd::CEmitterOptions Options;
        Options.TheArch = Arch;
        Options.Format = Format;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
        ASSERT_NE(Source.find("image_bits"), std::string::npos);
        if (Volatile) {
          EXPECT_EQ(Source.find("image_byte"), std::string::npos) << Source;
          EXPECT_EQ(llvm::StringRef(Source).count(
                        "volatile struct __attribute__((packed, may_alias))"),
                    2u)
              << Source;
        }
        Source += R"c(
int main(void) {
  return store_frame_address(0x87654321U) != 0x87654321U ||
         store_frame_address(0x12345678U) != 0x12345678U;
}
)c";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          compileAndRun(Source, Level, {}, true, NativeI386);
      }
}

} // namespace

TEST(LLVMCValues, ImageByteStoresRetainFrameAddressBits) {
  checkImageByteFrameStores(false);
}

TEST(LLVMCValues, ImageByteStoresRetain32BitFrameAddressBits) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
  checkImageByteFrameStores(true);
#else
  GTEST_SKIP() << "32-bit address execution requires Linux i386 support";
#endif
}

TEST(LLVMCValues, GlobalInitializersDeclareExternalImageStorageFirst) {
  for (bool Earlier : {false, true}) {
    SCOPED_TRACE(Earlier);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    const std::string External = "@__nd_data_3000 = external global i8\n";
    auto Module = llvm::parseAssemblyString((Earlier ? External : "") + R"ir(
@first = internal global [1 x ptr] [ptr @__nd_data_3000]
define ptr @get_image_address() {
  %address = load ptr, ptr @first
  ret ptr %address
}
)ir" + (Earlier ? "" : External),
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setDataLayout("e-p:64:64");
    const std::map<neverd::va_t, std::string> Names{{0x3000, "external_image"}};
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.UserNames = &Names;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
    Source += R"c(
uint8_t external_image = 71;
int main(void) {
  return get_image_address() != &external_image ||
         *(uint8_t *)get_image_address() != 71;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Source, Level, {}, true);
  }
}

TEST(LLVMCValues, WindowsPersonalityRetainsHeaderContextTypes) {
  for (const auto Arch :
       {neverd::Arch::ARM, neverd::Arch::X64, neverd::Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Arch));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(R"ir(
declare i32 @__C_specific_handler(ptr, ptr, ptr, ptr)
define i32 @dispatch_exception(ptr %exception, ptr %frame, ptr %context,
                                ptr %dispatcher) {
  %result = call i32 @__C_specific_handler(ptr %exception, ptr %frame,
                                          ptr %context, ptr %dispatcher)
  ret i32 %result
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setDataLayout(Arch == neverd::Arch::ARM ? "e-p:32:32"
                                                    : "e-p:64:64");
    neverd::CEmitterOptions Options;
    Options.TheArch = Arch;
    Options.Format = neverd::BinaryFormat::COFF;
    Options.EmitIncludes = false;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
    const std::string Prelude = R"c(
#include <stdint.h>
typedef enum { disposition_continue, disposition_search, disposition_nested,
               disposition_collided } EXCEPTION_DISPOSITION;
struct _EXCEPTION_RECORD { int value; };
struct _CONTEXT { int value; };
struct _DISPATCHER_CONTEXT { int value; };
EXCEPTION_DISPOSITION __C_specific_handler(struct _EXCEPTION_RECORD *, void *,
                                           struct _CONTEXT *,
                                           struct _DISPATCHER_CONTEXT *);
)c";
    const std::string Harness = R"c(
EXCEPTION_DISPOSITION __C_specific_handler(struct _EXCEPTION_RECORD *exception,
    void *frame, struct _CONTEXT *context, struct _DISPATCHER_CONTEXT *dispatcher) {
  return exception->value == 11 && *(int *)frame == 23 && context->value == 37 &&
         dispatcher->value == 41 ? disposition_collided : disposition_nested;
}
int main(void) {
  struct _EXCEPTION_RECORD exception = {11};
  struct _CONTEXT context = {37};
  struct _DISPATCHER_CONTEXT dispatcher = {41};
  int frame = 23;
  if (dispatch_exception(&exception, &frame, &context, &dispatcher) != 3) return 1;
  frame = 24;
  return dispatch_exception(&exception, &frame, &context, &dispatcher) != 2;
}
)c";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndRun(Prelude + Source + Harness, Level, {}, true);
  }
}

TEST(LLVMCValues, GlobalInitializersDeclareInteriorImageAliases) {
  for (bool Selected : {false, true})
    for (bool HasFunction : {false, true}) {
      SCOPED_TRACE(Selected);
      SCOPED_TRACE(HasFunction);
      if (Selected && !HasFunction)
        continue;
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Error;
      auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
@__nd_codeptr_2000 = external global [32 x i8]
@first = internal global [1 x ptr] [ptr getelementptr (i8, ptr @__nd_codeptr_2000, i64 8)]
define ptr @get_image_address() {
  %address = load ptr, ptr @first
  ret ptr %address
}
)ir",
                                              Error, Context);
      ASSERT_TRUE(Module) << Error.getMessage().str();
      auto *Function = Module->getFunction("get_image_address");
      if (!HasFunction) {
        Function->eraseFromParent();
        Function = nullptr;
      }
      const std::map<neverd::va_t, std::string> Names{
          {0x2008, "external_image"}};
      neverd::CEmitterOptions Options;
      Options.UserNames = &Names;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options, nullptr,
                                              nullptr,
                                              Selected ? Function : nullptr));
      ASSERT_LT(Source.find("extern uint8_t external_image;"),
                Source.find("first[1] ="));
      Source += R"c(
uint8_t external_image = 71;
int main(void) { return first[0] != &external_image; }
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        compileAndRun(Source, Level, {}, true);
    }
}

TEST(LLVMCValues, InitializerDeclarationsKeepOriginalImageValidation) {
  for (llvm::StringRef Storage : {"[16 x i8]", "i32", "[8 x i16]"})
    for (bool Selected : {false, true}) {
      SCOPED_TRACE(Storage.str());
      SCOPED_TRACE(Selected);
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Error;
      const std::string IR = "target datalayout = \"e-p:64:64\"\n"
                             "@first = internal global ptr @__nd_data_2000\n"
                             "@__nd_data_2000 = external global " +
                             Storage.str() +
                             ", !neverd.source.image-storage !0\n"
                             "define ptr @image_address() {\n"
                             "  %value = load ptr, ptr @first\n"
                             "  ret ptr %value\n}\n!0 = !{}\n";
      auto Module = llvm::parseAssemblyString(IR, Error, Context);
      ASSERT_TRUE(Module) << Error.getMessage().str();
      auto *Function =
          Selected ? Module->getFunction("image_address") : nullptr;
      neverd::CEmitterOptions Options;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (Storage != "[16 x i8]") {
        EXPECT_THROW(neverd::LLVMCEmitter().emit(*Module, Out, Options, nullptr,
                                                 nullptr, Function),
                     std::invalid_argument);
        continue;
      }
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options, nullptr,
                                              nullptr, Function));
      EXPECT_NE(Source.find("(original loaded image storage)"),
                std::string::npos)
          << Source;
      Source += R"c(
uint8_t unk_2000[16] = {79};
int main(void) {
  return image_address() != unk_2000 || *(uint8_t *)image_address() != 79;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        compileAndRun(Source, Level, {}, true);
    }
}

TEST(LLVMCValues, HeaderContextTagsDoNotRequireDebugTypedefs) {
  class ContextDebug : public neverd::NullDebugContext {
  public:
    std::optional<neverd::FunctionSym>
    resolveFunction(neverd::va_t VA) const override {
      if (VA != 0x1000)
        return std::nullopt;
      neverd::FunctionSym Function;
      Function.Addr = VA;
      Function.Name = "context_address";
      Function.ReturnType = neverd::NdType::makePtr(neverd::NdType::makeVoid());
      Function.Params.emplace_back(
          "context", neverd::NdType::makePtr(
                         neverd::NdType::makeNamedRecord("_CONTEXT", 0)));
      return Function;
    }
  } Debug;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare i32 @__C_specific_handler(ptr, ptr, ptr, ptr)
define ptr @context_address(ptr %context) {
  %result = call i32 @__C_specific_handler(ptr null, ptr null,
                                          ptr %context, ptr null)
  ret ptr %context
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  neverd::rewrite_source::setOriginalVA(*Module->getFunction("context_address"),
                                        0x1000);
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<neverd::TypeRef> &Types) {
    for (const auto &Type : Types)
      EXPECT_NE(Type->SourceName, "_CONTEXT");
    return neverd::CRecordDefinitions{};
  };
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options, &Debug));
  EXPECT_NE(Source.find("struct _CONTEXT*"), std::string::npos) << Source;
  const auto Include = Source.find("#include <excpt.h>");
  ASSERT_NE(Include, std::string::npos);
  // Independent header supplies tags but deliberately no _CONTEXT typedef.
  Source.replace(Include, std::string("#include <excpt.h>").size(), R"c(
#define EXCEPTION_DISPOSITION int
struct _CONTEXT { int value; };
struct _EXCEPTION_RECORD;
struct _DISPATCHER_CONTEXT;
int __C_specific_handler(struct _EXCEPTION_RECORD *, void *, struct _CONTEXT *,
                          struct _DISPATCHER_CONTEXT *);
)c");
  Source += R"c(
static struct _CONTEXT *observed;
int __C_specific_handler(struct _EXCEPTION_RECORD *record, void *frame,
    struct _CONTEXT *context, struct _DISPATCHER_CONTEXT *dispatcher) {
  observed = context; return 1;
}
int main(void) {
  struct _CONTEXT context = {73};
  return context_address(&context) != &context || observed != &context;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, {}, true);
}

TEST(LLVMCValues, SegmentedLoadsKeepFullOffsetsAndPointerBits) {
#if defined(__x86_64__) && defined(__linux__)
  llvm::LLVMContext Context;
  llvm::Module Module("segmented-offsets", Context);
  Module.setTargetTriple(llvm::Triple("x86_64-pc-windows-msvc"));
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Pointer =
      llvm::PointerType::get(Context, neverd::kLLVMX86GSAddressSpace);
  std::string Checks;
  for (unsigned Bits : {8u, 16u, 32u, 64u, 0u})
    for (bool Volatile : {false, true})
      for (unsigned OffsetKind : {0u, 1u, 2u, 3u, 4u, 5u}) {
        const std::string Name = "read_segment_" + std::to_string(Bits) + "_" +
                                 std::to_string(Volatile) + "_" +
                                 std::to_string(OffsetKind);
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
        llvm::Value *Offset = Function->getArg(0);
        if (OffsetKind == 0)
          Offset = B.getInt64(0);
        else if (OffsetKind == 2)
          Offset = B.getInt64(0x100000020);
        else if (OffsetKind == 3)
          Offset = B.CreateZExt(B.CreateTrunc(Offset, B.getInt32Ty()),
                                B.getInt64Ty());
        if (OffsetKind == 4)
          Offset = B.getInt32(0xfffffff0);
        else if (OffsetKind == 5)
          Offset = B.getInt16(0xfff0);
        auto *Address = B.CreateIntToPtr(Offset, Pointer);
        llvm::Type *Type =
            Bits ? static_cast<llvm::Type *>(B.getIntNTy(Bits)) : B.getPtrTy();
        auto *Value = B.CreateLoad(Type, Address);
        Value->setAlignment(llvm::Align(1));
        Value->setVolatile(Volatile);
        B.CreateRet(Bits ? B.CreateZExtOrTrunc(Value, B.getInt64Ty())
                         : B.CreatePtrToInt(Value, B.getInt64Ty()));
        const char *ExpectedOffset = OffsetKind == 4   ? "0xfffffff0"
                                     : OffsetKind == 5 ? "0xfff0"
                                     : OffsetKind == 0 ? "0"
                                     : OffsetKind == 3 ? "0x20"
                                                       : "0x100000020";
        const char *ExpectedValue = Bits == 8    ? "0xef"
                                    : Bits == 16 ? "0xcdef"
                                    : Bits == 32 ? "0x89abcdef"
                                                 : "0x1234567889abcdef";
        Checks +=
            "if (syscall(SYS_arch_prctl, ARCH_SET_GS, (uintptr_t)bytes + 1 - "
            "UINT64_C(" +
            std::string(ExpectedOffset) + "))) return 3;\n";
        Checks += "if (" + Name + "(UINT64_C(0x100000020)) != UINT64_C(" +
                  ExpectedValue + ")) failed = 1;\n";
      }
  auto *Store = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getInt32Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "write_segment_narrow", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Store));
  B.CreateStore(Store->getArg(0), B.CreateIntToPtr(B.getInt16(0xfff0), Pointer))
      ->setVolatile(true);
  B.CreateRetVoid();
  Checks += R"(
  if (syscall(SYS_arch_prctl, ARCH_SET_GS,
              (uintptr_t)bytes + 1 - UINT64_C(0xfff0))) return 3;
  write_segment_narrow(0x76543210);
  failed |= bytes[1] != 0x10 || bytes[2] != 0x32 ||
            bytes[3] != 0x54 || bytes[4] != 0x76;
  // A float read through GS keeps its bits, and a double written through it
  // writes its bits.
  if (syscall(SYS_arch_prctl, ARCH_SET_GS,
              (uintptr_t)bytes + 1 - UINT64_C(0x20))) return 3;
  failed |= read_segment_float(0x20) != UINT64_C(0x76543210);
  if (syscall(SYS_arch_prctl, ARCH_SET_GS,
              (uintptr_t)bytes + 1 - UINT64_C(0x10))) return 3;
  write_segment_double(-2.0);
  failed |= bytes[1] != 0 || bytes[7] != 0 || bytes[8] != 0xc0;
)";
  auto *ReadFloat = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "read_segment_float", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", ReadFloat));
  auto *Float = B.CreateLoad(B.getFloatTy(),
                             B.CreateIntToPtr(ReadFloat->getArg(0), Pointer));
  B.CreateRet(
      B.CreateZExt(B.CreateBitCast(Float, B.getInt32Ty()), B.getInt64Ty()));
  auto *WriteDouble = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getDoubleTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "write_segment_double", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", WriteDouble));
  B.CreateStore(WriteDouble->getArg(0),
                B.CreateIntToPtr(B.getInt64(0x10), Pointer));
  B.CreateRetVoid();
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  // A 32-bit observer matches the Windows intrinsic's offset contract while
  // executing real GS memory on the host. Expected bytes are independent of
  // the emitter and include an unaligned pointer load and a zero offset.
  const std::string Harness = R"(
#define _GNU_SOURCE 1
#include <stdint.h>
#include <asm/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#define SEG_READ(name, type, opcode, constraint) \
static type name(uint32_t offset) { \
  type value; \
  __asm__ volatile(opcode " %%gs:(%1), %0" : constraint(value) \
                   : "r"((uintptr_t)offset) : "memory"); \
  return value; \
}
SEG_READ(__readgsbyte, uint8_t, "movb", "=q")
SEG_READ(__readgsword, uint16_t, "movw", "=r")
SEG_READ(__readgsdword, uint32_t, "movl", "=r")
SEG_READ(__readgsqword, uint64_t, "movq", "=r")
)";
  const std::string Main = R"(
int main(void) {
  uintptr_t saved_gs;
  static unsigned char bytes[] = {0, 0xef, 0xcd, 0xab, 0x89, 0x78, 0x56, 0x34, 0x12};
  int failed = 0;
  if (syscall(SYS_arch_prctl, ARCH_GET_GS, &saved_gs)) return 2;
)";
  for (auto Format : {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.Format = Format;
    Options.EmitIncludes = false;
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Harness + Source + Main + Checks +
              "if (syscall(SYS_arch_prctl, ARCH_SET_GS, saved_gs)) return 4;\n"
              "return failed; }\n",
          {Level, "-fPIE", "-pie", "-Werror=int-conversion"});
  }
  RecordProperty("native_gs_loads", 240);
  RecordProperty("native_gs_stores", 4);
  RecordProperty("native_executables", 4);
#else
  GTEST_SKIP() << "native GS-base execution requires Linux x86-64";
#endif
}

TEST(LLVMCValues, AnOffsetIntoAnOwnedImageObjectIsNoStringLiteral) {
  // A whole module defines the image bytes it reads. A table's address taken
  // as an integer and moved by a constant is still an offset into that
  // object: the zero word there is an entry, not an empty wide string whose
  // literal the index would then run past.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@__nd_data_5000 = internal constant [20 x i8] c"\00\00\80\3F\07\00\00\00\00\00\00\00\05\00\00\00\09\00\00\00", align 16
define i32 @entry_after(i64 %index) {
  %scaled = shl i64 %index, 2
  %address = add i64 %scaled, add (i64 ptrtoint (ptr getelementptr inbounds (i8, ptr @__nd_data_5000, i64 4) to i64), i64 4)
  %pointer = inttoptr i64 %address to ptr
  %value = load i32, ptr %pointer, align 4
  ret i32 %value
}
define i32 @entry_before(i64 %index) {
  %scaled = shl i64 %index, 2
  %address = add i64 %scaled, sub (i64 ptrtoint (ptr getelementptr inbounds (i8, ptr @__nd_data_5000, i64 12) to i64), i64 4)
  %pointer = inttoptr i64 %address to ptr
  %value = load i32, ptr %pointer, align 4
  ret i32 %value
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::BinaryImage Img;
  Img.Arch = neverd::Arch::X64;
  Img.Bits = neverd::Bitness::Bits64;
  Img.Format = neverd::BinaryFormat::ELF;
  neverd::Segment Data;
  Data.Name = ".rodata";
  Data.VA = 0x5000;
  Data.Size = 20;
  Data.Flags = neverd::SegmentFlags::Readable;
  Data.Data = {0, 0, 0x80, 0x3F, 7, 0, 0, 0, 0, 0,
               0, 0, 5,    0,    0, 0, 9, 0, 0, 0};
  Img.Segments.push_back(std::move(Data));
  // The bytes at 0x5008 read alone as an empty wide string.
  ASSERT_TRUE(neverd::stringLiteralAt(&Img, nullptr, 0x5008,
                                      /*AllowEmpty=*/true));
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::ELF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Img));
  EXPECT_EQ(Source.find("\"\""), std::string::npos) << Source;
  Source += R"c(
int main(void) {
  if (entry_after(0) != 0 || entry_after(1) != 5 || entry_after(2) != 9)
    return 1;
  return entry_before(0) == 0 && entry_before(-1) == 7 && entry_before(1) == 5
             ? 0
             : 2;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

/// The C of \p IR for an image of \p Format.
std::string volatileAccesses(const char *IR, neverd::BinaryFormat Format) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
  if (!Module) {
    ADD_FAILURE() << Diagnostic.getMessage().str();
    return {};
  }
  neverd::CEmitterOptions Options;
  Options.Format = Format;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  EXPECT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  return Source;
}

TEST(LLVMCValues, AnAccessThroughAPointerIsKeptForItsFault) {
  // A Windows program can catch the fault of a read whose value it does not
  // use, and see what was written before one. An object the unit names is
  // always there.
  for (neverd::BinaryFormat Format :
       {neverd::BinaryFormat::COFF, neverd::BinaryFormat::ELF}) {
    const std::string Source = volatileAccesses(R"(
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@named = internal global i32 0
define i32 @accesses(ptr %from, ptr %to) {
  %byte = load volatile i8, ptr %from, align 1
  %field = getelementptr inbounds i8, ptr %from, i64 8
  %word = load volatile i64, ptr %field, align 1
  %pointer = load volatile ptr, ptr %from, align 1
  %real = load volatile double, ptr %from, align 1
  %wide = load volatile i128, ptr %from, align 1
  store volatile i32 5, ptr %to, align 1
  store volatile i32 6, ptr @named, align 4
  %used = load volatile i32, ptr %to, align 1
  ret i32 %used
}
)",
                                                Format);
    for (const char *Read :
         {"(void)*((uint8_t volatile*)(", "(void)*((uint64_t volatile*)(",
          "(void)*((double volatile*)(",
          "(void)((const volatile struct __attribute__((packed, may_alias)) { "
          "__uint128_t value; } *)("})
      EXPECT_NE(Source.find(Read), std::string::npos) << Read << "\n" << Source;
    // C names no variable for what nobody reads.
    for (const char *Name : {"byte", "word", "pointer", "real", "wide"})
      EXPECT_EQ(Source.find(Name), std::string::npos) << Name << "\n" << Source;
    EXPECT_NE(Source.find("*(uint32_t*)&named = 6;"), std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("*(volatile uint32_t*)(to) = 5;") !=
                  std::string::npos,
              Format == neverd::BinaryFormat::COFF)
        << Source;
  }
}

TEST(LLVMCValues, AWideVolatileAccessClaimsNoAlignment) {
  // The machine moves 16 bytes to and from any address. Compilers move a
  // 16-byte object of C, also a volatile one, with instructions that fault
  // for its alignment alone.
  std::string Source = volatileAccesses(R"(
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
@named = global i128 7, align 16
define void @moved(ptr %from, ptr %to) {
  %unread = load volatile i128, ptr %from, align 1
  %value = load volatile i128, ptr %from, align 1
  store volatile i128 %value, ptr %to, align 1
  ret void
}
define void @aligned(ptr %from, ptr %to) {
  %value = load volatile i128, ptr %from, align 16
  store volatile i128 %value, ptr %to, align 16
  ret void
}
define void @object(ptr %to) {
  %value = load volatile i128, ptr @named, align 1
  store volatile i128 %value, ptr %to, align 1
  ret void
}
)",
                                        neverd::BinaryFormat::COFF);
  // One that is known to be aligned needs no other form.
  EXPECT_NE(Source.find("*((__uint128_t volatile*)(from))"), std::string::npos)
      << Source;
  Source += R"c(
int main(void) {
  _Alignas(16) unsigned char from[48], to[48];
  for (int offset = 0; offset < 16; ++offset) {
    for (int i = 0; i < 48; ++i)
      from[i] = (unsigned char)(i * 5 + offset), to[i] = 0;
    moved(from + offset, to + 15 - offset);
    if (__builtin_memcmp(from + offset, to + 15 - offset, 16))
      return 1;
  }
  aligned(from, to + 16);
  if (__builtin_memcmp(from, to + 16, 16))
    return 2;
  object(to + 3);
  return to[3] != 7 || to[4];
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndRun(Source, Level, /*ReferenceIR=*/{},
                  /*CheckUndefinedBehavior=*/true);
}

TEST(LLVMCValues, AConversionOfANamedLoadConvertsAsItsInstruction) {
  // A load that reads as its own name lends that name to a cast of it only
  // where the cast keeps the value. A conversion to or from floating point
  // states its signedness: C would convert the unsigned carrier as unsigned.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @conversions(ptr %word, ptr %real, ptr %out) {
  %bits = load volatile i32, ptr %word, align 4
  %signed = sitofp i32 %bits to float
  %signed_bits = bitcast float %signed to i32
  %unsigned = uitofp i32 %bits to float
  %unsigned_bits = bitcast float %unsigned to i32
  %wide = sitofp i32 %bits to double
  %wide_bits = bitcast double %wide to i64
  %number = load volatile double, ptr %real, align 8
  %to_signed = fptosi double %number to i32
  %narrow = fptrunc double %number to float
  %narrow_bits = bitcast float %narrow to i32
  store i32 %signed_bits, ptr %out, align 4
  %second = getelementptr inbounds i8, ptr %out, i64 4
  store i32 %unsigned_bits, ptr %second, align 4
  %third = getelementptr inbounds i8, ptr %out, i64 8
  store i32 %to_signed, ptr %third, align 4
  %fourth = getelementptr inbounds i8, ptr %out, i64 12
  store i32 %narrow_bits, ptr %fourth, align 4
  ret i64 %wide_bits
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::ELF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source += R"c(
static uint32_t float_bits(float value) {
  uint32_t bits;
  __builtin_memcpy(&bits, &value, 4);
  return bits;
}
static uint64_t double_bits(double value) {
  uint64_t bits;
  __builtin_memcpy(&bits, &value, 8);
  return bits;
}
int main(void) {
  const uint32_t words[] = {0, 1, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu,
                            0x01000001u, 0xA5A5A5A5u};
  const double reals[] = {0.0, -1.5, 2147483520.0, -2147483648.0, 1e-3,
                          16777217.0, -3.999};
  for (unsigned i = 0; i < 7; ++i) {
    volatile uint32_t word = words[i];
    volatile double real = reals[i];
    uint32_t out[4];
    const uint64_t wide = conversions((void *)&word, (void *)&real, out);
    if (out[0] != float_bits((float)(int32_t)words[i])) return 1 + i * 8;
    if (out[1] != float_bits((float)words[i])) return 2 + i * 8;
    if (wide != double_bits((double)(int32_t)words[i])) return 3 + i * 8;
    if (out[2] != (uint32_t)(int32_t)reals[i]) return 4 + i * 8;
    if (out[3] != float_bits((float)reals[i])) return 5 + i * 8;
  }
  return 0;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues,
     AStoreThroughAJoinedFramePointerReachesTheSlotsDirectReadsTake) {
  // A sorting network picks one of two stack elements and writes both of its
  // words through the pointer: the second by an offset added after the pick.
  // The direct reads that follow take those same bytes, so the elements stay
  // in the frame's own storage, where the word after one is the next.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @place(i64 %choose, i32 %low, i32 %high) {
entry:
  %frame = alloca [64 x i8], align 16
  %frame_end = getelementptr inbounds i8, ptr %frame, i64 48
  %first = getelementptr inbounds i8, ptr %frame, i64 8
  %first_high = getelementptr inbounds i8, ptr %frame, i64 12
  %second = getelementptr inbounds i8, ptr %frame, i64 16
  %second_high = getelementptr inbounds i8, ptr %frame, i64 20
  store i32 1, ptr %first, align 4
  store i32 2, ptr %first_high, align 4
  store i32 3, ptr %second, align 4
  store i32 4, ptr %second_high, align 4
  %first_address = ptrtoint ptr %first to i64
  %second_address = ptrtoint ptr %second to i64
  %is_first = icmp eq i64 %choose, 0
  br i1 %is_first, label %join, label %other
other:
  br label %join
join:
  %target = phi i64 [ %first_address, %entry ], [ %second_address, %other ]
  %target_pointer = inttoptr i64 %target to ptr
  store i32 %low, ptr %target_pointer, align 4
  %after = add i64 %target, 4
  %after_pointer = inttoptr i64 %after to ptr
  store i32 %high, ptr %after_pointer, align 4
  %a = load i32, ptr %first, align 4
  %b = load i32, ptr %first_high, align 4
  %c = load i32, ptr %second, align 4
  %d = load i32, ptr %second_high, align 4
  %a64 = zext i32 %a to i64
  %b64 = zext i32 %b to i64
  %c64 = zext i32 %c to i64
  %d64 = zext i32 %d to i64
  %b_shifted = shl i64 %b64, 16
  %c_shifted = shl i64 %c64, 32
  %d_shifted = shl i64 %d64, 48
  %ab = or i64 %a64, %b_shifted
  %cd = or i64 %c_shifted, %d_shifted
  %all = or i64 %ab, %cd
  ret i64 %all
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  neverd::CEmitterOptions Options;
  Options.Format = neverd::BinaryFormat::ELF;
  Options.TheArch = neverd::Arch::X64;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, OS, Options));
  Source += R"c(
int main(void) {
  if (place(0, 7, 8) != 0x0004000300080007ull) return 1;
  if (place(1, 7, 8) != 0x0008000700020001ull) return 2;
  return 0;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndRun(Source, Optimization);
}

TEST(LLVMCValues, ACallThroughAPointerTakesItsRegisterPairAsOneInteger) {
  // The code may read both result registers of a callee it reaches through a
  // pointer, EDX:EAX on i386. A C record of two words returns through a hidden
  // pointer there, which would shift every argument: the call is typed as
  // returning the 64-bit integer that occupies the pair, and its halves are
  // the two results. A callee that returns one word still calls correctly.
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386 execution";
#else
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define i32 @both(ptr %callee, i32 %a, i32 %b) {
  %pair = call { i32, i32 } %callee(i32 %a, i32 %b)
  %low = extractvalue { i32, i32 } %pair, 0
  %high = extractvalue { i32, i32 } %pair, 1
  %mixed = mul i32 %high, 31
  %sum = add i32 %low, %mixed
  ret i32 %sum
}
define i32 @first(ptr %callee, i32 %a, i32 %b) {
  %pair = call { i32, i32 } %callee(i32 %a, i32 %b)
  %low = extractvalue { i32, i32 } %pair, 0
  ret i32 %low
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("i386-linux-gnu"));
  Module->setDataLayout("e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-"
                        "i128:128-f64:32:64-f80:32-n8:16:32-S128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X86;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  EXPECT_NE(Source.find("uint64_t (*)(uint32_t, uint32_t)"), std::string::npos)
      << Source;
  Source += R"c(
__attribute__((noinline)) static unsigned long long wide(unsigned a,
                                                         unsigned b) {
  return ((unsigned long long)(a ^ b) << 32) | (a + b);
}
__attribute__((noinline)) static unsigned narrow(unsigned a, unsigned b) {
  return a * 3u - b;
}
int main(void) {
  void *volatile callee = (void *)wide;
  if (both(callee, 7, 9) != 16u + (7u ^ 9u) * 31u) return 1;
  if (first(callee, 0x80000000u, 5) != 0x80000005u) return 2;
  callee = (void *)narrow;
  return first(callee, 7, 9) != 12u ? 3 : 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt, {}, false, /*NativeI386=*/true);
  // The same rule types the call on 32-bit ARM, whose pair is r0:r1; a
  // 64-bit target returns such a record in its registers already.
  for (const auto &[Architecture, Triple, Layout, Pair] :
       {std::tuple{neverd::Arch::ARM, "armv7-linux-gnueabi",
                   "e-m:e-p:32:32-Fi8-i64:64-v128:64:128-a:0:32-n32-S64", true},
        // o32 returns the pair in v0:v1 in either byte order; the integer's
        // bytes are the two words in memory order on both.
        std::tuple{neverd::Arch::MIPS32, "mips-linux-gnu",
                   "E-m:m-p:32:32-i8:8:32-i16:16:32-i64:64-n32-S64", true},
        std::tuple{neverd::Arch::MIPS32EL, "mipsel-linux-gnu",
                   "e-m:m-p:32:32-i8:8:32-i16:16:32-i64:64-n32-S64", true},
        std::tuple{neverd::Arch::X64, "x86_64-linux-gnu",
                   "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-"
                   "f80:128-n8:16:32:64-S128",
                   false}}) {
    Module->setTargetTriple(llvm::Triple(Triple));
    Module->setDataLayout(Layout);
    Options.TheArch = Architecture;
    std::string Text;
    llvm::raw_string_ostream TextOut(Text);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, TextOut, Options));
    EXPECT_EQ(Text.find("uint64_t (*)(uint32_t, uint32_t)") !=
                  std::string::npos,
              Pair)
        << Text;
  }
#endif
}

TEST(LLVMCValues, ANamedCalleeOfNoDeclarationTakesItsRegisterPairAsOneInteger) {
  // The code reads both result registers of a function of no body here and
  // no C declaration of its own, as a Rust function returns a fat pointer in
  // EDX:EAX on i386 (std's catch_unwind::cleanup). A record result would
  // come back through a hidden pointer, which would take the first
  // argument's place: the unit declares the routine as returning the 64-bit
  // integer that occupies the pair, and the call's halves are its words.
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386 execution";
#else
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare { i32, i32 } @fat(i32)
define i32 @both(i32 %a) {
  %pair = call { i32, i32 } @fat(i32 %a)
  %low = extractvalue { i32, i32 } %pair, 0
  %high = extractvalue { i32, i32 } %pair, 1
  %mixed = mul i32 %high, 31
  %sum = add i32 %low, %mixed
  ret i32 %sum
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("i386-linux-gnu"));
  Module->setDataLayout("e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-"
                        "i128:128-f64:32:64-f80:32-n8:16:32-S128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X86;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  EXPECT_NE(Source.find("uint64_t fat(uint32_t);"), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find(")fat)("), std::string::npos) << Source;
  Source += R"c(
unsigned long long fat_definition(unsigned a) __asm__("fat");
__attribute__((noinline)) unsigned long long fat_definition(unsigned a) {
  return ((unsigned long long)(a ^ 5u) << 32) | (a + 1u);
}
int main(void) { return both(7) != 8u + (7u ^ 5u) * 31u; }
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt, {}, false, /*NativeI386=*/true);
#endif
}

TEST(LLVMCValues, ADefinitionReturnsItsRegisterPairAsNativeCallersReadIt) {
  // The translated body returns two words in EDX:EAX, as native code that
  // calls it reads them, and its own callers read both halves. A record
  // result would return through memory: the definition returns the 64-bit
  // integer that occupies the pair.
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux i386 execution";
#else
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
define { i32, i32 } @made(i32 %a) {
  %x = xor i32 %a, 5
  %y = add i32 %a, 1
  %p0 = insertvalue { i32, i32 } undef, i32 %y, 0
  %p1 = insertvalue { i32, i32 } %p0, i32 %x, 1
  ret { i32, i32 } %p1
}
define i32 @twice(i32 %a) {
  %pair = call { i32, i32 } @made(i32 %a)
  %low = extractvalue { i32, i32 } %pair, 0
  %high = extractvalue { i32, i32 } %pair, 1
  %mixed = mul i32 %high, 31
  %sum = add i32 %low, %mixed
  ret i32 %sum
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  Module->setTargetTriple(llvm::Triple("i386-linux-gnu"));
  Module->setDataLayout("e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-"
                        "i128:128-f64:32:64-f80:32-n8:16:32-S128");
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  neverd::CEmitterOptions Options;
  Options.TheArch = neverd::Arch::X86;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options));
  EXPECT_NE(Source.find("uint64_t made(uint32_t"), std::string::npos) << Source;
  Source += R"c(
int main(void) {
  unsigned long long (*volatile native)(unsigned) =
      (unsigned long long (*)(unsigned))made;
  if (native(7) != (((unsigned long long)(7u ^ 5u) << 32) | 8u)) return 1;
  return twice(7) != 8u + (7u ^ 5u) * 31u ? 2 : 0;
}
)c";
  for (const char *Opt : {"-O0", "-O2"})
    compileAndRun(Source, Opt, {}, false, /*NativeI386=*/true);
#endif
}

TEST(LLVMCValues, UnextendedNarrowArgumentsArriveAsWholeWords) {
  // The code reads only the low byte and the low half of its first two
  // arguments, as code an int was declared to take may: its callers leave the
  // upper bits as they are. Where C would let the definition assume them
  // zero, the definition takes whole words and narrows them itself. The
  // third argument says its callers extend it, and keeps its narrow type.
  llvm::LLVMContext Context;
  llvm::Module Module("narrow-arguments", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(),
                              {B.getInt8Ty(), B.getInt16Ty(), B.getInt8Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "spread", Module);
  Fn->getArg(2)->addAttr(llvm::Attribute::ZExt);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
  auto *Bytes = B.CreateMul(B.CreateZExt(Fn->getArg(0), B.getInt32Ty()),
                            B.getInt32(0x01010101));
  auto *Half = B.CreateShl(B.CreateZExt(Fn->getArg(1), B.getInt32Ty()), 3);
  B.CreateRet(B.CreateAdd(
      B.CreateXor(Bytes, Half),
      B.CreateMul(B.CreateZExt(Fn->getArg(2), B.getInt32Ty()), B.getInt32(7))));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  using neverd::Arch;
  using neverd::BinaryFormat;
  for (const auto &[TheArch, Format, Widened] :
       {std::tuple{Arch::ARM, BinaryFormat::ELF, true},
        std::tuple{Arch::X86, BinaryFormat::COFF, true},
        std::tuple{Arch::X64, BinaryFormat::ELF, true},
        std::tuple{Arch::X64, BinaryFormat::MachO, true},
        std::tuple{Arch::AArch64, BinaryFormat::MachO, true},
        std::tuple{Arch::MIPS32, BinaryFormat::ELF, true},
        std::tuple{Arch::X64, BinaryFormat::COFF, false},
        std::tuple{Arch::AArch64, BinaryFormat::ELF, false}}) {
    SCOPED_TRACE(static_cast<unsigned>(TheArch));
    SCOPED_TRACE(static_cast<unsigned>(Format));
    neverd::CEmitterOptions Options;
    Options.TheArch = TheArch;
    Options.Format = Format;
    Options.EmitIncludes = false;
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Stream, Options));
    const bool Words =
        Source.find("uint32_t spread(uint32_t arg0_word, uint32_t arg1_word, "
                    "uint8_t arg2)") != std::string::npos;
    EXPECT_EQ(Words, Widened) << Source;
    EXPECT_EQ(Source.find("uint8_t arg0 = (uint8_t)arg0_word;") !=
                  std::string::npos,
              Widened)
        << Source;
    EXPECT_EQ(Source.find("uint16_t arg1 = (uint16_t)arg1_word;") !=
                  std::string::npos,
              Widened)
        << Source;
    if (TheArch != Arch::X64 || Format != BinaryFormat::ELF)
      continue;
    // A caller of the original's int prototype passes bits above the byte
    // and the half, through no C conversion; the result is the one their low
    // bits give. A volatile pointer keeps the compiler from seeing the callee.
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun("#include <stdint.h>\n" +
                                                    Source + R"(
typedef uint32_t (*int_prototype)(uint32_t, uint32_t, uint8_t);
static int_prototype volatile call_as_int = (int_prototype)spread;
int main(void) {
  return call_as_int(0x4455667u, 0x12340005u, 1) !=
         ((0x67u * 0x01010101u) ^ (5u << 3)) + 7u;
}
)",
                                                {Level});
  }
}

// A member read prints as the member at each use of its value, which reads
// the member again there. A store to that member between the load and a use
// would make the use read what the store left, so such a load reads into its
// temporary where it stands. Each function below is the optimized form of the
// C its comment gives, and the printed unit must compute what that C does.
TEST(LLVMCValues, AMemberReadKeepsItsValueAcrossAStoreToTheMember) {
  class NodeDebug : public neverd::NullDebugContext {
  public:
    static neverd::TypeRef nodePointer() {
      auto Node = neverd::NdType::makeNamedRecord("node", 32);
      fill(*Node);
      return neverd::NdType::makePtr(Node);
    }
    void completeType(const neverd::TypeRef &Type) const override {
      if (Type && Type->SourceName == "node" && Type->FieldDisplayNames.empty())
        fill(*Type);
    }
    std::optional<neverd::FunctionSym>
    resolveFunction(neverd::va_t VA) const override {
      const auto Known = Functions.find(VA);
      return Known == Functions.end() ? std::nullopt
                                      : std::optional(Known->second);
    }
    bool hasInfo() const override { return true; }
    std::map<neverd::va_t, neverd::FunctionSym> Functions;

  private:
    static void fill(neverd::NdType &Node) {
      const auto Other = [] {
        return neverd::NdType::makePtr(
            neverd::NdType::makeNamedRecord("node", 32));
      };
      Node.FieldDisplayNames = {"next", "v", "notify", "bins"};
      Node.FieldDisplayOffsets = {0, 8, 16, 24};
      Node.FieldDisplayTypes = {
          Other(), neverd::NdType::makeInt(4, /*S=*/true),
          neverd::NdType::makePtr(
              neverd::NdType::makeFunc(neverd::NdType::makeVoid(), {Other()})),
          neverd::NdType::makePtr(Other())};
    }
  } Debug;

  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare void @observe(ptr)
declare void @poke(ptr)

; old = n->next; n->next = 0; return old;
define ptr @take(ptr %n) {
  %old = load ptr, ptr %n
  store ptr null, ptr %n
  ret ptr %old
}

; old = n->v; n->v = v; return old + 1;
define i32 @bump(ptr %n, i32 %v) {
  %slot = getelementptr i8, ptr %n, i64 8
  %old = load i32, ptr %slot
  store i32 %v, ptr %slot
  %sum = add i32 %old, 1
  ret i32 %sum
}

; old = n->next; n->next = s->next; if (old) observe(old);
define void @assign(ptr %n, ptr %s) {
entry:
  %old = load ptr, ptr %n
  %new = load ptr, ptr %s
  store ptr %new, ptr %n
  %none = icmp eq ptr %old, null
  br i1 %none, label %done, label %release
release:
  call void @observe(ptr %old)
  br label %done
done:
  ret void
}

; old = n->next; n->next = 0; return old->v;
define i32 @value_of_old(ptr %n) {
  %old = load ptr, ptr %n
  %slot = getelementptr i8, ptr %old, i64 8
  store ptr null, ptr %n
  %v = load i32, ptr %slot
  ret i32 %v
}

; old = n->v; ((char *)&n->v)[1] = 1; return old;
define i32 @value_before_byte(ptr %n) {
  %slot = getelementptr i8, ptr %n, i64 8
  %old = load i32, ptr %slot
  %byte = getelementptr i8, ptr %n, i64 9
  store i8 1, ptr %byte
  ret i32 %old
}

; old = n->next; n->next = 0; return flag ? 0 : old;
define ptr @take_unless(ptr %n, i1 %flag) {
entry:
  %old = load ptr, ptr %n
  store ptr null, ptr %n
  br i1 %flag, label %other, label %join
other:
  br label %join
join:
  %picked = phi ptr [ %old, %entry ], [ null, %other ]
  call void @observe(ptr %picked)
  ret ptr %picked
}

; The same as take, with the address as an integer.
define i64 @take_as_node(ptr %n) {
  %old = load i64, ptr %n
  store i64 0, ptr %n
  ret i64 %old
}

; if (first || second) { old = n->next; observe(old); n->next = 0;
; return old; } return 0;
define ptr @take_after_tail(ptr %n, i1 %first, i1 %second) {
entry:
  br i1 %first, label %one, label %middle
middle:
  br i1 %second, label %two, label %none
one:
  br label %tail
two:
  br label %tail
none:
  ret ptr null
tail:
  %old = load ptr, ptr %n
  call void @observe(ptr %old)
  br label %next
next:
  store ptr null, ptr %n
  ret ptr %old
}

; v = n->bins[i]->v; n->bins[i] = 0; return v; with n->bins and v in
; locals.
define i32 @kept_value_of_bin(ptr %n, i64 %i) {
  %home = alloca i64
  %kept = alloca i32
  %slot = getelementptr i8, ptr %n, i64 24
  %bins = load i64, ptr %slot
  store i64 %bins, ptr %home
  %base = load i64, ptr %home
  %scaled = shl i64 %i, 3
  %address = add i64 %base, %scaled
  %at = inttoptr i64 %address to ptr
  %old = load i64, ptr %at
  %object = inttoptr i64 %old to ptr
  %member = getelementptr i8, ptr %object, i64 8
  %v = load i32, ptr %member
  store i32 %v, ptr %kept
  store i64 0, ptr %at
  %value = load i32, ptr %kept
  ret i32 %value
}

; The same as take, with the old pointer in a local.
define ptr @kept_take(ptr %n) {
  %home = alloca ptr
  %old = load ptr, ptr %n
  store ptr %old, ptr %home
  store ptr null, ptr %n
  %kept = load ptr, ptr %home
  ret ptr %kept
}

; v = n->next->v; n->next = 0; return v; with v in a local.
define i32 @kept_value_of_old(ptr %n) {
  %home = alloca i32
  %old = load ptr, ptr %n
  %slot = getelementptr i8, ptr %old, i64 8
  %v = load i32, ptr %slot
  store i32 %v, ptr %home
  store ptr null, ptr %n
  %kept = load i32, ptr %home
  ret i32 %kept
}

; return table[n->v++];
define i32 @next_entry(ptr %n, ptr %table) {
  %slot = getelementptr i8, ptr %n, i64 8
  %i = load i32, ptr %slot
  %bumped = add i32 %i, 1
  store i32 %bumped, ptr %slot
  %wide = zext i32 %i to i64
  %at = getelementptr i32, ptr %table, i64 %wide
  %value = load i32, ptr %at
  ret i32 %value
}

; old = n->next; if (flag) n->next = 0; observe(old); return old;
define ptr @take_if(ptr %n, i1 %flag) {
entry:
  %old = load ptr, ptr %n
  br i1 %flag, label %wipe, label %done
wipe:
  store ptr null, ptr %n
  br label %done
done:
  call void @observe(ptr %old)
  ret ptr %old
}

; old = n->next; if (flag) { observe(n); old = n->next; } n->next = 0;
; return old;
define ptr @take_latest(ptr %n, i1 %flag) {
entry:
  %first = load ptr, ptr %n
  br i1 %flag, label %more, label %join
more:
  call void @observe(ptr %n)
  %second = load ptr, ptr %n
  br label %join
join:
  %old = phi ptr [ %first, %entry ], [ %second, %more ]
  store ptr null, ptr %n
  ret ptr %old
}

; notify = n->notify; n->notify = 0; notify(n);
define void @fire(ptr %n) {
  %slot = getelementptr i8, ptr %n, i64 16
  %notify = load ptr, ptr %slot
  store ptr null, ptr %slot
  call void %notify(ptr %n)
  ret void
}

; old = n->bins[i]; n->bins[i] = s; return old; with n->bins in a local.
define i64 @replace_bin(ptr %n, i64 %s, i64 %i) {
  %home = alloca i64
  %slot = getelementptr i8, ptr %n, i64 24
  %bins = load i64, ptr %slot
  store i64 %bins, ptr %home
  %base = load i64, ptr %home
  %scaled = shl i64 %i, 3
  %address = add i64 %base, %scaled
  %at = inttoptr i64 %address to ptr
  %old = load i64, ptr %at
  store i64 %s, ptr %at
  ret i64 %old
}

; return n->bins[n->v++]; with n->bins in a local.
define i64 @next_bin(ptr %n) {
  %home = alloca i64
  %slot = getelementptr i8, ptr %n, i64 24
  %bins = load i64, ptr %slot
  store i64 %bins, ptr %home
  %counter = getelementptr i8, ptr %n, i64 8
  %i = load i32, ptr %counter
  %bumped = add i32 %i, 1
  store i32 %bumped, ptr %counter
  %base = load i64, ptr %home
  %wide = zext i32 %i to i64
  %scaled = shl i64 %wide, 3
  %address = add i64 %base, %scaled
  %at = inttoptr i64 %address to ptr
  %picked = load i64, ptr %at
  ret i64 %picked
}

; old = n->next; n->next = 0; ((void (**)(node *))old->next)[5](old);
define void @call_old(ptr %n) {
  %old = load i64, ptr %n
  store i64 0, ptr %n
  %object = inttoptr i64 %old to ptr
  %table = load i64, ptr %object
  %address = add i64 %table, 40
  %slot = inttoptr i64 %address to ptr
  %method = load ptr, ptr %slot
  call void %method(i64 %old)
  ret void
}

; if (flag) n->next = 0; n->v++; return n->next;
define ptr @next_after_either(ptr %n, i1 %flag) {
entry:
  br i1 %flag, label %wipe, label %keep
keep:
  %first = load ptr, ptr %n
  br label %join
wipe:
  store ptr null, ptr %n
  %second = load ptr, ptr %n
  br label %join
join:
  %next = phi ptr [ %first, %keep ], [ %second, %wipe ]
  %counter = getelementptr i8, ptr %n, i64 8
  %count = load i32, ptr %counter
  %more = add i32 %count, 1
  store i32 %more, ptr %counter
  ret ptr %next
}

; old = n->v; for (k = 0; k != count; ++k) { total += old; n->v = k; }
; return total;
define i32 @sum_first(ptr %n, i32 %count) {
entry:
  %slot = getelementptr i8, ptr %n, i64 8
  %old = load i32, ptr %slot
  %none = icmp eq i32 %count, 0
  br i1 %none, label %done, label %loop
loop:
  %k = phi i32 [ 0, %entry ], [ %k.next, %loop ]
  %total = phi i32 [ 0, %entry ], [ %total.next, %loop ]
  %total.next = add i32 %total, %old
  store i32 %k, ptr %slot
  %k.next = add i32 %k, 1
  %more = icmp ne i32 %k.next, %count
  br i1 %more, label %loop, label %done
done:
  %result = phi i32 [ 0, %entry ], [ %total.next, %loop ]
  ret i32 %result
}

; for (k = 0; k != count; ++k) { n->v = k; total += n->v; } return total;
define i32 @sum_stored(ptr %n, i32 %count) {
entry:
  %slot = getelementptr i8, ptr %n, i64 8
  %none = icmp eq i32 %count, 0
  br i1 %none, label %done, label %loop
loop:
  %k = phi i32 [ 0, %entry ], [ %k.next, %loop ]
  %total = phi i32 [ 0, %entry ], [ %total.next, %loop ]
  store i32 %k, ptr %slot
  %stored = load i32, ptr %slot
  %total.next = add i32 %total, %stored
  %k.next = add i32 %k, 1
  %more = icmp ne i32 %k.next, %count
  br i1 %more, label %loop, label %done
done:
  %result = phi i32 [ 0, %entry ], [ %total.next, %loop ]
  ret i32 %result
}

; next = n->next; n->v = 7; return next;
define ptr @next_after_value(ptr %n) {
  %next = load ptr, ptr %n
  %slot = getelementptr i8, ptr %n, i64 8
  store i32 7, ptr %slot
  ret ptr %next
}

; n->next = n; return n->next;
define ptr @next_after_store_before(ptr %n) {
  store ptr %n, ptr %n
  %next = load ptr, ptr %n
  ret ptr %next
}

; old = n->v; poke(n); return old + n->v; where poke changes n->v.
define i32 @value_around_call(ptr %n) {
  %slot = getelementptr i8, ptr %n, i64 8
  %old = load i32, ptr %slot
  call void @poke(ptr %n)
  %new = load i32, ptr %slot
  %sum = add i32 %old, %new
  ret i32 %sum
}

; old = n->v; m->v = 9; return old; where m may be n.
define i32 @value_around_other(ptr %n, ptr %m) {
  %slot = getelementptr i8, ptr %n, i64 8
  %old = load i32, ptr %slot
  %other = getelementptr i8, ptr %m, i64 8
  store i32 9, ptr %other
  ret i32 %old
}

; old = table[i]; table[j] = 0; return old; where j may be i.
define i32 @entry_around_store(ptr %table, i64 %i, i64 %j) {
  %at = getelementptr i32, ptr %table, i64 %i
  %old = load i32, ptr %at
  %to = getelementptr i32, ptr %table, i64 %j
  store i32 0, ptr %to
  ret i32 %old
}

; old = n->v; scratch = 4; return old; where nothing else sees scratch.
define i32 @value_around_local(ptr %n) {
  %scratch = alloca i32
  %slot = getelementptr i8, ptr %n, i64 8
  %old = load i32, ptr %slot
  store volatile i32 4, ptr %scratch
  ret i32 %old
}

; v = n->next->v; scratch = 4; *out = v; observe(&scratch); where n->next was
; read before scratch's address left, so it cannot point at scratch.
define void @value_before_escape(ptr %n, ptr %out) {
  %scratch = alloca i32
  %next = load ptr, ptr %n
  %slot = getelementptr i8, ptr %next, i64 8
  %v = load i32, ptr %slot
  store volatile i32 4, ptr %scratch
  store i32 %v, ptr %out
  call void @observe(ptr %scratch)
  ret void
}

; observe(&scratch); v = n->next->v; scratch = 4; *out = v; where n->next was
; read after scratch's address left, so it may point at scratch.
define void @value_after_escape(ptr %n, ptr %out) {
  %scratch = alloca i32
  call void @observe(ptr %scratch)
  %next = load ptr, ptr %n
  %slot = getelementptr i8, ptr %next, i64 8
  %v = load i32, ptr %slot
  store volatile i32 4, ptr %scratch
  store i32 %v, ptr %out
  ret void
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  neverd::va_t VA = 0x1000;
  for (llvm::Function &Function : *Module) {
    if (Function.isDeclaration())
      continue;
    // A pointer is a node's address, but for the table of integers.
    const auto TypeOf = [](const llvm::Type *Type,
                           llvm::StringRef Name) -> neverd::TypeRef {
      if (Type->isVoidTy())
        return neverd::NdType::makeVoid();
      if (Type->isPointerTy())
        return Name == "table"
                   ? neverd::NdType::makePtr(neverd::NdType::makeInt(4))
                   : NodeDebug::nodePointer();
      return neverd::NdType::makeInt(
          Type->isIntegerTy(1) ? 1 : Type->getIntegerBitWidth() / 8,
          /*S=*/false);
    };
    neverd::FunctionSym Symbol;
    Symbol.Addr = VA;
    Symbol.Name = Function.getName().str();
    Symbol.ReturnType = Function.getName().ends_with("_as_node")
                            ? NodeDebug::nodePointer()
                            : TypeOf(Function.getReturnType(), "");
    for (const llvm::Argument &Argument : Function.args())
      Symbol.Params.emplace_back(
          Argument.getName().str(),
          TypeOf(Argument.getType(), Argument.getName()));
    Debug.Functions[VA] = std::move(Symbol);
    neverd::rewrite_source::setOriginalVA(Function, VA);
    VA += 0x10;
  }
  neverd::CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.RecordDefinitions = [](const std::vector<neverd::TypeRef> &) {
    neverd::CRecordDefinitions Definitions;
    Definitions.Text = "struct node { struct node *next; int32_t v; "
                       "void (*notify)(struct node *); "
                       "struct node **bins; };\n";
    Definitions.Records = {{"node", false}};
    Definitions.Tags = {{"node", false}};
    return Definitions;
  };
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, Options, &Debug));
  Out.flush();
  // A store to another member, or one that runs before the load each time
  // the load runs, leaves the read at its use.
  const auto Body = [&](llvm::StringRef Head) {
    const size_t At = Source.find(Head.str() + " {\n");
    if (At == std::string::npos)
      return std::string();
    return Source.substr(At, Source.find("\n}\n", At) - At);
  };
  EXPECT_NE(Body("node* next_after_value(node* n)")
                .find("    n->v = 7;\n    return n->next;"),
            std::string::npos)
      << Source;
  EXPECT_NE(Body("node* next_after_store_before(node* n)")
                .find(";\n    return n->next;"),
            std::string::npos)
      << Source;
  EXPECT_NE(
      Body("uint32_t sum_stored(node* n, uint32_t count)").find(" + n->v;\n"),
      std::string::npos)
      << Source;
  const std::string Either =
      Body("node* next_after_either(node* n, uint8_t flag)");
  EXPECT_NE(Either.find("    n->v += 1;\n    return n->next;"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Either.find(" = n->next;"), std::string::npos) << Source;
  // A member read through the temporary names the member still.
  EXPECT_NE(Body("uint32_t value_of_old(node* n)")
                .find("return ((node*)(uintptr_t)old0)->v;"),
            std::string::npos)
      << Source;
  // A local that holds the read's value is assigned where the load stands,
  // and needs no temporary beside it.
  const std::string Kept = Body("node* kept_take(node* n)");
  EXPECT_NE(Kept.find("    home0 = n->next;\n    n->next = ((void*)0);\n"
                      "    return home0;"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Kept.find("old"), std::string::npos) << Source;
  // A store to a local that nothing else can see changes no member.
  EXPECT_NE(
      Body("uint32_t value_around_local(node* n)").find("    return n->v;"),
      std::string::npos)
      << Source;
  // A local's address that leaves only after the read's pointer was read
  // cannot be that pointer: the read prints at its use, past the local's
  // store.  Once the address has left, the read is taken before the store.
  const std::string Before =
      Body("void value_before_escape(node* n, node* out)");
  ASSERT_NE(Before.find("= 4;"), std::string::npos) << Source;
  EXPECT_GT(Before.find("n->next->v"), Before.find("= 4;")) << Source;
  const std::string After = Body("void value_after_escape(node* n, node* out)");
  ASSERT_NE(After.find("= 4;"), std::string::npos) << Source;
  ASSERT_NE(After.find("n->next->v"), std::string::npos) << Source;
  EXPECT_LT(After.find("n->next->v"), After.find("= 4;")) << Source;
  const std::string Program = R"c(
#include <stdint.h>
typedef struct node {
  struct node *next;
  int32_t v;
  void (*notify)(struct node *);
  struct node **bins;
} node;
)c" + Source + R"c(
static void *seen;
void observe(void *n) { seen = n; }
static int fired;
static void on_fire(void *n) { fired += ((node *)n)->v; }
static uint64_t called;
static void on_called(uint64_t object) { called = object; }
void poke(void *n) { ((node *)n)->v += 100; }
int main(void) {
  node a = {0, 5, 0, 0}, b = {&a, 7, 0, 0}, c = {0, 1, 0, 0};
  if ((node *)take(&b) != &a || b.next)
    return 1;
  if (bump(&a, 40) != 6 || a.v != 40)
    return 2;
  node t = {&a, 2, 0, 0}, s = {&c, 3, 0, 0};
  assign(&t, &s);
  if (seen != &a || t.next != &c)
    return 3;
  b.next = &a;
  a.v = 9;
  if (value_of_old(&b) != 9 || b.next)
    return 4;
  b.next = &a;
  if (kept_value_of_old(&b) != 9 || b.next)
    return 5;
  a.v = 0x0505;
  if (value_before_byte(&a) != 0x0505 || a.v != 0x0105)
    return 17;
  b.next = &a;
  if ((node *)take_unless(&b, 0) != &a || b.next || seen != &a)
    return 18;
  b.next = &a;
  if (take_unless(&b, 1) || b.next || seen)
    return 19;
  b.next = &a;
  if ((node *)take_as_node(&b) != &a || b.next)
    return 25;
  b.next = &a;
  if ((node *)take_after_tail(&b, 1, 0) != &a || b.next || seen != &a)
    return 26;
  b.next = &a;
  if ((node *)take_after_tail(&b, 0, 1) != &a || b.next)
    return 27;
  b.next = &a;
  if (take_after_tail(&b, 0, 0) || b.next != &a)
    return 28;
  b.next = &a;
  if ((node *)kept_take(&b) != &a || b.next)
    return 20;
  int32_t table[4] = {10, 11, 12, 13};
  a.v = 2;
  if (next_entry(&a, table) != 12 || a.v != 3)
    return 6;
  b.next = &a;
  seen = 0;
  if ((node *)take_if(&b, 1) != &a || b.next || seen != &a)
    return 7;
  b.next = &a;
  if ((node *)take_if(&b, 0) != &a || b.next != &a)
    return 8;
  b.next = &a;
  seen = 0;
  if ((node *)take_latest(&b, 0) != &a || b.next || seen)
    return 9;
  b.next = &c;
  if ((node *)take_latest(&b, 1) != &c || b.next || seen != &b)
    return 10;
  a.v = 4;
  a.notify = (void (*)(node *))on_fire;
  fire(&a);
  if (fired != 4 || a.notify)
    return 11;
  node *bins[3] = {&a, &b, &c};
  node holder = {0, 0, 0, bins};
  if (replace_bin(&holder, (uint64_t)(uintptr_t)&c, 1) !=
          (uint64_t)(uintptr_t)&b ||
      bins[1] != &c)
    return 12;
  holder.v = 0;
  if (next_bin(&holder) != (uint64_t)(uintptr_t)&a || holder.v != 1)
    return 21;
  bins[2] = &b;
  b.v = 33;
  if (kept_value_of_bin(&holder, 2) != 33 || bins[2])
    return 29;
  void *methods[6] = {0, 0, 0, 0, 0, (void *)on_called};
  node object = {(node *)methods, 3, 0, 0};
  b.next = &object;
  call_old(&b);
  if (called != (uint64_t)(uintptr_t)&object || b.next)
    return 22;
  b.next = &a;
  b.v = 0;
  if ((node *)next_after_either(&b, 0) != &a || b.next != &a || b.v != 1)
    return 23;
  if (next_after_either(&b, 1) || b.next || b.v != 2)
    return 24;
  a.v = 5;
  if (sum_first(&a, 3) != 15 || a.v != 2)
    return 13;
  if (sum_stored(&a, 4) != 6 || a.v != 3)
    return 14;
  a.next = &c;
  if ((node *)next_after_value(&a) != &c || a.v != 7)
    return 15;
  if ((node *)next_after_store_before(&a) != &a)
    return 16;
  a.v = 5;
  if (value_around_call(&a) != 110 || a.v != 105)
    return 30;
  a.v = 5;
  if (value_around_other(&a, &a) != 5 || a.v != 9)
    return 31;
  int32_t entries[4] = {10, 11, 12, 13};
  if (entry_around_store(entries, 2, 2) != 12 || entries[2])
    return 32;
  a.v = 6;
  if (value_around_local(&a) != 6)
    return 33;
  int32_t out = 0;
  a.v = 21;
  b.next = &a;
  value_before_escape(&b, (node *)(void *)&out);
  if (out != 21)
    return 34;
  out = 0;
  value_after_escape(&b, (node *)(void *)&out);
  if (out != 21)
    return 35;
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level});
}

TEST(LLVMCValues, APartialMergeThatOnlyFeedsItsLoopsReadsNoMissingState) {
  // A byte merged into a register whose upper bytes were never recovered,
  // carried around two loops and joined with the state a call leaves, reads
  // nothing unless a reader of the merge does: here only a compare of the
  // merged word observes the missing bytes.
  using namespace llvm;
  for (bool Compared : {false, true}) {
    SCOPED_TRACE(Compared);
    LLVMContext Context;
    Module M("dead-merge-cycle", Context);
    M.setDataLayout("e-p:64:64");
    auto *I8 = Type::getInt8Ty(Context);
    auto *I64 = Type::getInt64Ty(Context);
    auto *Ptr = PointerType::getUnqual(Context);
    auto *Flush = Function::Create(
        FunctionType::get(Type::getVoidTy(Context), {Ptr}, false),
        GlobalValue::ExternalLinkage, "flush", M);
    auto *F = Function::Create(FunctionType::get(I64, {Ptr, I64}, false),
                               GlobalValue::ExternalLinkage, "walk", M);
    auto *Entry = BasicBlock::Create(Context, "entry", F);
    auto *Outer = BasicBlock::Create(Context, "outer", F);
    auto *Inner = BasicBlock::Create(Context, "inner", F);
    auto *Merge = BasicBlock::Create(Context, "merge", F);
    auto *Call = BasicBlock::Create(Context, "call", F);
    auto *Join = BasicBlock::Create(Context, "join", F);
    auto *Exit = BasicBlock::Create(Context, "exit", F);
    IRBuilder<> B(Entry);
    auto *Missing = neverd::llvm_source_unknown::createEntrySeed(B, I64);
    B.CreateBr(Outer);
    B.SetInsertPoint(Outer);
    auto *OuterIndex = B.CreatePHI(I64, 2, "outer.index");
    auto *OuterRegister = B.CreatePHI(I64, 2, "outer.register");
    B.CreateBr(Inner);
    B.SetInsertPoint(Inner);
    auto *Index = B.CreatePHI(I64, 2, "index");
    auto *Register = B.CreatePHI(I64, 2, "register");
    auto *Byte = B.CreateLoad(I8, B.CreateGEP(I8, F->getArg(0), Index), "byte");
    B.CreateCondBr(B.CreateICmpEQ(Byte, B.getInt8(0)), Call, Merge);
    B.SetInsertPoint(Merge);
    auto *Merged = B.CreateOr(B.CreateAnd(Register, B.getInt64(-256)),
                              B.CreateZExt(Byte, I64), "merged");
    auto *Next = B.CreateAdd(Index, B.getInt64(1), "next");
    Value *More = B.CreateICmpULT(Next, F->getArg(1));
    if (Compared)
      More = B.CreateAnd(More, B.CreateICmpNE(Merged, B.getInt64(0)));
    B.CreateCondBr(More, Inner, Join);
    B.SetInsertPoint(Call);
    B.CreateCall(Flush, {F->getArg(0)});
    auto *After = neverd::llvm_source_unknown::create(B, I64);
    auto *Skip = B.CreateAdd(Index, B.getInt64(1), "skip");
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    auto *JoinIndex = B.CreatePHI(I64, 2, "join.index");
    auto *JoinRegister = B.CreatePHI(I64, 2, "join.register");
    B.CreateCondBr(B.CreateICmpULT(JoinIndex, F->getArg(1)), Outer, Exit);
    B.SetInsertPoint(Exit);
    B.CreateRet(JoinIndex);
    OuterIndex->addIncoming(B.getInt64(0), Entry);
    OuterIndex->addIncoming(JoinIndex, Join);
    OuterRegister->addIncoming(Missing, Entry);
    OuterRegister->addIncoming(JoinRegister, Join);
    Index->addIncoming(OuterIndex, Outer);
    Index->addIncoming(Next, Merge);
    Register->addIncoming(OuterRegister, Outer);
    Register->addIncoming(Merged, Merge);
    JoinIndex->addIncoming(Next, Merge);
    JoinIndex->addIncoming(Skip, Call);
    JoinRegister->addIncoming(Merged, Merge);
    JoinRegister->addIncoming(After, Call);
    ASSERT_FALSE(verifyModule(M, &errs()));
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    EXPECT_EQ(Source.find("no recovered machine state") != std::string::npos,
              Compared)
        << Source;
    if (!Compared)
      for (StringRef Level : {"-O0", "-O2"})
        compileAndRun(Source + "void flush(void *bytes) { (void)bytes; }\n"
                               "int main(void) {\n"
                               "  unsigned char bytes[] = {1, 0, 3, 4};\n"
                               "  return walk(bytes, 4) != 4;\n"
                               "}\n",
                      Level, {}, true);
  }
}

TEST(LLVMCValues, AByteResultWithUnobservedUpperBitsKeepsTheCall) {
  using namespace llvm;
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    LLVMContext Context;
    Module M("partial-call", Context);
    M.setDataLayout("e-p:64:64");
    auto *I8 = Type::getInt8Ty(Context);
    auto *I64 = Type::getInt64Ty(Context);
    auto *Byte = Function::Create(FunctionType::get(I8, false),
                                  GlobalValue::ExternalLinkage, "read_byte", M);
    auto *F = Function::Create(FunctionType::get(I64, {I64}, false),
                               GlobalValue::ExternalLinkage, "read_result", M);
    auto *Entry = BasicBlock::Create(Context, "entry", F);
    auto *Loop = BasicBlock::Create(Context, "loop", F);
    IRBuilder<> B(Entry);
    // The ABI provides the low byte. SSA carries the other seven from
    // the call clobber, but no read of the byte consumes those bits.
    auto *Low = B.CreateCall(Byte);
    auto *Missing = neverd::llvm_source_unknown::create(B, I64);
    auto *High = B.CreateTrunc(B.CreateLShr(Missing, 8), B.getIntNTy(56));
    auto *Mixed = B.CreateOr(B.CreateShl(B.CreateZExt(High, I64), 8),
                             B.CreateZExt(Low, I64), "mixed");
    // A second edge makes the merged word a distinct materialized
    // value even if the eventual join is a closed copy cycle.
    auto *Skip = BasicBlock::Create(Context, "skip", F);
    B.CreateCondBr(B.CreateICmpEQ(F->getArg(0), B.getInt64(1)), Skip, Loop);
    B.SetInsertPoint(Skip);
    auto *Other = B.CreatePHI(I64, 1);
    Other->addIncoming(Mixed, Entry);
    B.CreateBr(Loop);
    B.SetInsertPoint(Loop);
    auto *Index = B.CreatePHI(I64, 3, "index");
    auto *Reg = B.CreatePHI(I64, 3, "reg");
    Index->addIncoming(F->getArg(0), Entry);
    Reg->addIncoming(Mixed, Entry);
    Index->addIncoming(B.getInt64(3), Skip);
    Reg->addIncoming(Other, Skip);
    // A reader beyond the bit-propagation limit must still trap.
    Value *Last = Reg;
    for (unsigned I = 0;
         I < neverd::limits::backend::kLLVMCObservedMissingStateReaderDepth;
         ++I) {
      auto *Prev = B.GetInsertBlock();
      auto *Next = BasicBlock::Create(Context, "next", F);
      B.CreateBr(Next);
      B.SetInsertPoint(Next);
      auto *Copy = B.CreatePHI(I64, 1, "copy");
      Copy->addIncoming(Last, Prev);
      Last = Copy;
    }
    auto *NextIndex = B.CreateSub(Index, B.getInt64(1));
    Index->addIncoming(NextIndex, B.GetInsertBlock());
    Reg->addIncoming(Last, B.GetInsertBlock());
    auto *Exit = BasicBlock::Create(Context, "exit", F);
    B.CreateCondBr(B.CreateICmpEQ(NextIndex, B.getInt64(0)), Exit, Loop);
    B.SetInsertPoint(Exit);
    B.CreateRet(Observed ? Last : B.CreateZExt(Low, I64));
    ASSERT_FALSE(verifyModule(M, &errs()));
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Source;
    raw_string_ostream OS(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, OS, Options));
    EXPECT_EQ(Source.find("no recovered machine state") != std::string::npos,
              Observed)
        << Source;
    if (!Observed)
      for (StringRef Level : {"-O0", "-O2"})
        compileAndRun(Source + R"(
static unsigned calls;
uint8_t read_byte(void) { ++calls; return 0x95; }
int main(void) {
  if (read_result(1) != 0x95 || calls != 1) return 1;
  return read_result(4) != 0x95 || calls != 2;
}
)",
                      Level, {}, true);
  }
}
