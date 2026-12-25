//===- X86VirtualizationSourceTests.cpp - VMX/SVM source tests -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the shared pipeline and both source routes across x86/x64 native
/// formats. Privileged success is not assumed; isolated system-memory probes
/// compare faults with the original bytes on the same host.
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/render/X86/X86AmxState.h"
#include "../../../lib/backend/c/render/X86/X86Sgx.h"
#include "../../../lib/backend/c/render/X86/X86SystemState.h"
#include "../../../lib/backend/c/render/X86/X86Virtualization.h"
#include "../../HostCompiler.h"
#include "X86AMXFixtures.h"
#include "X86SHA512Reference.h"
#include "X86SystemStateFixtures.h"
#include "X86VirtualizationFixtures.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/backend/c/render/X86/X86SegmentAsm.h"
#include "neverd/backend/codegen/CodeGen.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/X86/X86AmxAsm.h"
#include "neverd/backend/llvm/X86/X86AmxNative.h"
#include "neverd/backend/llvm/X86/X86DescriptorStateNative.h"
#include "neverd/backend/llvm/X86/X86FlagsNative.h"
#include "neverd/backend/llvm/X86/X86ScalarSystemNative.h"
#include "neverd/backend/llvm/X86/X86SegmentMoveNative.h"
#include "neverd/backend/llvm/X86/X86SgxAsm.h"
#include "neverd/backend/llvm/X86/X86SgxNative.h"
#include "neverd/backend/llvm/X86/X86SystemStateAsm.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/Transforms/Utils/Cloning.h"

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::test;

namespace {
constexpr va_t Entry = 0x1000;

BinaryImage image(Arch A, BinaryFormat Format, std::vector<uint8_t> Bytes) {
  BinaryImage I;
  I.Arch = A;
  I.Format = Format;
  I.Bits = A == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
  I.Base = I.Entry = Entry;
  Segment Text;
  Text.VA = Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = std::move(Bytes);
  Text.Size = Text.FileSz = Text.Data.size();
  auto FunctionSymbol = Symbol::makeFunc(Entry, Text.Size);
  FunctionSymbol.Name = "virtualization_test";
  I.Symbols.push_back(std::move(FunctionSymbol));
  I.Segments.push_back(std::move(Text));
  return I;
}

bool anchored(const CSourceMap &Map, va_t Address, llvm::StringRef Source,
              llvm::StringRef Mnemonic) {
  const bool Found =
      std::any_of(Map.Anchors.begin(), Map.Anchors.end(), [&](const auto &A) {
        return A.Function == Entry && A.Span.End <= Source.size() &&
               Source.slice(A.Span.Begin, A.Span.End).contains(Mnemonic) &&
               std::any_of(A.Occurrences.begin(), A.Occurrences.end(),
                           [&](const auto &O) { return O.Address == Address; });
      });
  if (!Found) {
    llvm::errs() << "Missing source anchor for " << Mnemonic << " at "
                 << llvm::format_hex(Address, 0) << "\n";
    for (const auto &A : Map.Anchors) {
      llvm::errs() << "anchor " << A.Span.Begin << ':' << A.Span.End;
      for (const auto &O : A.Occurrences)
        llvm::errs() << ' ' << llvm::format_hex(O.Address, 0);
      llvm::errs() << '\n';
    }
    if (Map.HighSources)
      for (const auto &S : *Map.HighSources)
        if (S.Occurrence.Address == Address)
          llvm::errs() << "origin kind=" << unsigned(S.Kind)
                       << " expired=" << S.Expression.expired() << '\n';
  }
  return Found;
}

void sourceRoutes(BinaryImage &Image, bool NoOpt, va_t Address,
                  llvm::StringRef Mnemonic, std::string *HighOutput = nullptr,
                  std::string *LLVMOutput = nullptr,
                  llvm::StringRef HighMnemonic = {},
                  llvm::StringRef LLVMMnemonic = {},
                  std::string *NativeOutput = nullptr,
                  std::vector<uint8_t> *NativeObject = nullptr,
                  uint16_t RequiredReturnBytes = 0,
                  bool *UsesForkNative = nullptr,
                  bool OriginalStorage = false) {
  if (HighMnemonic.empty())
    HighMnemonic = Mnemonic;
  if (LLVMMnemonic.empty())
    LLVMMnemonic = Mnemonic;
  PipelineOptions O;
  O.EmitDumpOutput = false;
  O.NoOpt = NoOpt;
  O.OnlyFunctionEntries = {Entry};
  llvm::LLVMContext Context;
  auto R = Pipeline().run(Image, Context, O);
  ASSERT_TRUE(R.Success) << R.Error;
  ASSERT_EQ(R.HighFuncs.size(), 1u);
  ASSERT_EQ(R.MedFuncs.size(), 1u);
  if (RequiredReturnBytes) {
    ASSERT_FALSE(R.MedFuncs.front().ReturnsNoValue);
    ASSERT_FALSE(R.HighFuncs.front().ReturnsNoValue);
    ASSERT_TRUE(R.HighFuncs.front().ReturnType);
    EXPECT_EQ(R.HighFuncs.front().ReturnType->Size, RequiredReturnBytes);
  }
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  CSourceMap HighMap;
  HighMap.HighSources = &R.HighSources;
  Options.SourceMap = &HighMap;
  std::string High;
  llvm::raw_string_ostream HighOS(High);
  ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, HighOS, Options));
  if (!Mnemonic.empty())
    EXPECT_TRUE(anchored(HighMap, Address, High, HighMnemonic)) << High;
  if (Image.Format == BinaryFormat::COFF && Mnemonic == "cpuid") {
    EXPECT_NE(High.find("__cpuidex("), std::string::npos) << High;
    EXPECT_NE(High.find("_ReadWriteBarrier();"), std::string::npos) << High;
  }

  MedLLVMEmitter Emitter;
  LLVMSourceMap Sources;
  Emitter.setSourceMap(&Sources);
  Emitter.setOriginalImageStorageForSource(OriginalStorage);
  auto Module = Emitter.emit(R.MedFuncs, Context, "virtualization", Image.Arch,
                             {}, &Image, Image.Format);
  ASSERT_NE(Module, nullptr);
  if (RequiredReturnBytes) {
    const auto *Function = Module->getFunction("virtualization_test");
    ASSERT_NE(Function, nullptr);
    EXPECT_TRUE(
        Function->getReturnType()->isIntegerTy(8 * RequiredReturnBytes));
  }
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  if (NoOpt)
    Pipeline::promoteScaffoldingAllocas(*Module);
  else
    (void)Pipeline::optimizeOrPromoteModule(*Module, &Sources);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  CSourceMap LLVMMap;
  Options.LLVMSources = &Sources;
  Options.SourceMap = &LLVMMap;
  std::string LLVM;
  llvm::raw_string_ostream LLVMOS(LLVM);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, LLVMOS, Options));
  if (!Mnemonic.empty())
    EXPECT_TRUE(anchored(LLVMMap, Address, LLVM, LLVMMnemonic)) << LLVM;
  if (NativeOutput) {
    llvm::raw_string_ostream OS(*NativeOutput);
    Module->print(OS, nullptr);
  }
  if (UsesForkNative)
    for (const auto &F : *Module)
      *UsesForkNative |= x86FlagsNative(F.getName()).has_value() ||
                         isX86VirtualizationNativeName(F.getName()) ||
                         (isX86SystemStateNativeName(F.getName()) &&
                          F.getName() != "llvm.x86.xabort") ||
                         isX86ScalarSystemNativeName(F.getName()) ||
                         isX86SegmentMoveNativeName(F.getName()) ||
                         isX86DescriptorStateNativeName(F.getName()) ||
                         isX86SystemRegisterNativeName(F.getName()) ||
                         isX86SgxNativeName(F.getName().str()) ||
                         x86AmxNativeDescriptor(F.getName().str()).has_value();
  if (NativeObject) {
    auto Copy = llvm::CloneModule(*Module);
    auto Object = Codegen().compile(*Copy, Image.Arch, Image.Format);
    ASSERT_TRUE(Object.Success);
    ASSERT_FALSE(Object.ObjectData.empty());
    *NativeObject = std::move(Object.ObjectData);
  }
  if (HighOutput)
    *HighOutput = High;
  if (LLVMOutput)
    *LLVMOutput = LLVM;
}

std::vector<uint8_t> function(Arch A, const std::vector<uint8_t> &Instruction,
                              size_t &InstructionOffset) {
  // Own enough initialized frame storage even for the 16-byte invalidation
  // descriptors. Distinct constants keep field/value operand ordering visible.
  std::vector<uint8_t> Bytes;
  if (A == Arch::X64)
    Bytes.push_back(0x48);
  Bytes.insert(Bytes.end(), {0x83, 0xec, 0x20});
  if (A == Arch::X64)
    Bytes.push_back(0x48);
  Bytes.insert(Bytes.end(), {0xc7, 0x04, 0x24, 0x55, 0, 0, 0});
  Bytes.insert(Bytes.end(), {0xb8, 0x56, 0x34, 0, 0, 0xb9, 0x34, 0x12, 0, 0,
                             0xba, 0x98, 0x76, 0, 0});
  InstructionOffset = Bytes.size();
  Bytes.insert(Bytes.end(), Instruction.begin(), Instruction.end());
  // Consume both flags before any arithmetic changes them.
  Bytes.insert(Bytes.end(),
               {0x0f, 0x92, 0xc0, 0x0f, 0x94, 0xc1, 0x0f, 0xb6, 0xc0, 0x0f,
                0xb6, 0xc9, 0xc1, 0xe1, 0x08, 0x09, 0xc8});
  if (A == Arch::X64)
    Bytes.push_back(0x48);
  Bytes.insert(Bytes.end(), {0x83, 0xc4, 0x20, 0xc3});
  return Bytes;
}

std::vector<Encoding> nativeVirtualizationEncodings() {
  std::vector<Encoding> Result(std::begin(Encodings), std::end(Encodings));
  for (const auto &E : Encodings)
    if (x86VirtualizationContract(E.Id).PhysicalAddress) {
      auto Narrow = E;
      Narrow.Bytes.insert(Narrow.Bytes.begin(), 0x67);
      Result.push_back(std::move(Narrow));
    }
  return Result;
}

uint16_t physicalAddressBytes(const Encoding &E, Arch A) {
  if (!x86VirtualizationContract(E.Id).PhysicalAddress)
    return 0;
  const uint16_t Word = A == Arch::X86 ? 4 : 8;
  return E.Bytes.front() == 0x67 ? Word / 2 : Word;
}
} // namespace

TEST(X86VirtualizationSource, EveryOwnedInstructionSurvivesBothSourceRoutes) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (const auto &Encoding : nativeVirtualizationEncodings()) {
          const auto C = x86VirtualizationContract(Encoding.Id);
          SCOPED_TRACE(C.Mnemonic);
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          size_t Offset;
          auto Bytes = function(A, Encoding.Bytes, Offset);
          auto Image = image(A, Format, std::move(Bytes));
          sourceRoutes(Image, NoOpt, Entry + Offset, C.Mnemonic);
          if (::testing::Test::HasFailure())
            return;
        }
}

TEST(X86SystemRegisterSource, NativeMovesClobberUndefinedArithmeticFlags) {
  // CR/DR MOVs leave OF/SF/ZF/AF/PF/CF undefined. The compiler must not carry
  // its own condition-code values across the native instruction.
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (const std::vector<uint8_t> &Instruction :
             {std::vector<uint8_t>{0x0f, 0x20, 0xd8},    // MOV RAX/EAX, CR3
              std::vector<uint8_t>{0x0f, 0x22, 0xd8},    // MOV CR3, RAX/EAX
              std::vector<uint8_t>{0x0f, 0x21, 0xf8},    // MOV RAX/EAX, DR7
              std::vector<uint8_t>{0x0f, 0x23, 0xf8}}) { // MOV DR7, RAX/EAX
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          std::vector<uint8_t> Bytes = Instruction;
          Bytes.push_back(0xc3);
          auto Image = image(A, Format, std::move(Bytes));
          std::string Native;
          std::vector<uint8_t> Object;
          sourceRoutes(Image, NoOpt, Entry, {}, nullptr, nullptr, {}, {},
                       &Native, &Object);
          ASSERT_FALSE(Object.empty());
          const std::string Name =
              "llvm.x86." + std::string(Instruction[1] & 2 ? "write" : "read") +
              (Instruction[1] & 1 ? "dr" : "cr") + (A == Arch::X86 ? "32" : "");
          if (llvm::Intrinsic::lookupIntrinsicID(Name)) {
            EXPECT_NE(Native.find("@" + Name + "(i32 " +
                                  (Instruction[1] & 1 ? "7" : "3")),
                      std::string::npos)
                << Native;
            EXPECT_EQ(Native.find(" asm "), std::string::npos) << Native;
          } else
            EXPECT_NE(Native.find("~{flags}"), std::string::npos) << Native;
        }
}

TEST(X86UnsupportedSource, LegacyPlaceholdersCannotBecomeNoOps) {
  for (auto A : {Arch::X86, Arch::X64})
    for (auto Id : {Intrinsic::BndMk, Intrinsic::BndMov, Intrinsic::BndCl,
                    Intrinsic::BndCu, Intrinsic::BndCn, Intrinsic::BndLdx,
                    Intrinsic::BndStx, Intrinsic::Xacquire, Intrinsic::Xrelease,
                    Intrinsic::ShaGeneric}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Id));
      MedFunc Function;
      Function.Entry = Entry;
      Function.Name = "unsupported_instruction";
      Function.CC =
          A == Arch::X64 ? CallingConv::SysV_AMD64 : CallingConv::CDECL;
      Function.ReturnType = NdType::makeVoid();
      Function.ReturnsNoValue = true;
      Function.Blocks.resize(1);
      auto &Block = Function.Blocks.front();
      Block.Id = 0;
      Block.StartAddr = Entry;
      Block.EndAddr = Entry + 2;
      MedOp Op;
      Op.Opcode = NdOp::INTRINSIC;
      Op.Addr = Entry;
      Op.addInput(MedVar::makeConst(static_cast<unsigned>(Id), 2));
      Block.Ops.push_back(Op);
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Entry + 1;
      Block.Ops.push_back(Return);
      EXPECT_DEATH(
          {
            llvm::LLVMContext Context;
            (void)MedLLVMEmitter().emit({Function}, Context, Function.Name, A);
          },
          "unimplemented x86 intrinsic requires an owned semantic contract");
      for (bool Gnu : {false, true})
        EXPECT_DEATH(
            {
              bool HasIntrinsics = false;
              (void)renderX86IntrinsicCall(Id, {}, HasIntrinsics, Gnu);
            },
            "unimplemented x86 intrinsic requires an owned semantic contract");
    }
}

TEST(X86SystemRegisterSource, MalformedCallsCannotBecomeIntrinsicWritesOfZero) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Write : {false, true})
        for (bool Debug : {false, true})
          for (unsigned Mutation = 0; Mutation < 23; ++Mutation) {
            SCOPED_TRACE(static_cast<unsigned>(A));
            SCOPED_TRACE(static_cast<unsigned>(Format));
            SCOPED_TRACE(Write);
            SCOPED_TRACE(Debug);
            SCOPED_TRACE(Mutation);
            llvm::LLVMContext Context;
            llvm::Module Module("sysreg-contract", Context);
            Module.setDataLayout(A == Arch::X64 ? "e-p:64:64" : "e-p:32:32");
            llvm::IRBuilder<> B(Context);
            auto *Native = B.getIntNTy(A == Arch::X64 ? 64 : 32);
            auto *Value = Mutation == 4 ? B.getInt16Ty() : Native;
            llvm::Type *Return = Write ? B.getVoidTy() : Value;
            const unsigned Arity = Mutation == 12 ? !Write : Write;
            std::vector<llvm::Type *> Types(Arity, Value);
            if (Mutation == 17 && Write)
              Types[0] = B.getPtrTy();
            auto *Signature = llvm::FunctionType::get(Return, Types, false);
            auto *Function = llvm::Function::Create(
                Signature, llvm::GlobalValue::ExternalLinkage, "effect",
                Module);
            B.SetInsertPoint(
                llvm::BasicBlock::Create(Context, "entry", Function));
            std::vector<llvm::Value *> Values;
            for (auto &Arg : Function->args())
              Values.push_back(&Arg);
            const std::string Reg = Debug ? "%dr7" : "%cr3";
            std::string AsmText =
                Write ? "mov $0, " + Reg : "mov " + Reg + ", $0";
            std::string Constraints = Write ? "" : "=r,";
            if (Arity)
              Constraints += "r,";
            if (Mutation != 2)
              Constraints += "~{flags},";
            Constraints += "~{memory}";
            if (Mutation == 1)
              Constraints.erase(Constraints.find(",~{memory}"));
            if (Mutation == 5)
              AsmText += "\n\tnop";
            if (Mutation == 6)
              AsmText.replace(AsmText.find(Reg), Reg.size(),
                              Debug ? "%dr8" : "%cr1");
            if (Mutation == 18)
              AsmText.replace(0, 3, "movq");
            auto *Asm = llvm::InlineAsm::get(
                Signature, AsmText, Constraints, Mutation != 3, Mutation == 13,
                Mutation == 7 ? llvm::InlineAsm::AD_Intel
                              : llvm::InlineAsm::AD_ATT,
                Mutation == 14);
            llvm::SmallVector<llvm::OperandBundleDef> Bundles;
            if (Mutation == 15)
              Bundles.emplace_back("deopt", std::vector<llvm::Value *>{});
            auto *Call = B.CreateCall(Signature, Asm, Values, Bundles);
            if (Mutation == 8)
              Call->setOnlyReadsMemory();
            if (Mutation == 9)
              Call->setOnlyWritesMemory();
            if (Mutation == 10)
              Call->setDoesNotReturn();
            if (Mutation == 19)
              Call->setMemoryEffects(llvm::MemoryEffects::argMemOnly());
            if (Mutation == 20)
              Call->setMemoryEffects(
                  llvm::MemoryEffects::inaccessibleMemOnly());
            if (Mutation == 21)
              Call->setMemoryEffects(
                  llvm::MemoryEffects::inaccessibleOrArgMemOnly());
            if (Mutation == 22)
              Call->setMemoryEffects(llvm::MemoryEffects::none());
            if (Write)
              B.CreateRetVoid();
            else if (Mutation == 16)
              B.CreateRet(llvm::ConstantInt::get(Return, 0));
            else
              B.CreateRet(Call);
            ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
            CEmitterOptions Options;
            Options.TheArch = Mutation == 11 ? Arch::AArch64 : A;
            Options.Format = Format;
            std::string Text;
            llvm::raw_string_ostream OS(Text);
            if (Mutation == 0 || Mutation == 16 || (Mutation == 17 && !Write)) {
              EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Text;
              if (Format == BinaryFormat::COFF) {
                EXPECT_NE(Text.find("#include <intrin.h>"), std::string::npos)
                    << Text;
                EXPECT_NE(Text.find(Write ? "__write" : "__read"),
                          std::string::npos)
                    << Text;
              } else {
                EXPECT_NE(Text.find("__asm__ volatile"), std::string::npos)
                    << Text;
                EXPECT_NE(Text.find("\"cc\", \"memory\""), std::string::npos)
                    << Text;
                EXPECT_EQ(Text.find("#include <intrin.h>"), std::string::npos)
                    << Text;
              }
            } else {
              EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                           std::invalid_argument);
            }
          }
}

TEST(X86SystemRegisterSource, TextAloneCannotAuthorizeASystemRegisterAccess) {
  for (const auto &Text : {"mov $0, %cr3", "mov %dr7, $0", "mov $0, %dr8"})
    EXPECT_THROW(renderInlineAsm(Arch::X64, Text, false, "result", true, {}),
                 std::invalid_argument);
}

TEST(X86VirtualizationSource,
     CpuidAndSiblingIntrinsicsRetainTheirEffectAnchors) {
  struct Encoding {
    std::vector<uint8_t> Bytes;
    const char *Mnemonic;
    const char *CName = nullptr;
  };
  for (const auto &E : std::vector<Encoding>{{{0x0f, 0xa2}, "cpuid"},
                                             {{0x0f, 0x01, 0xd0}, "xgetbv"},
                                             {{0x0f, 0x31}, "rdtsc"},
                                             {{0x0f, 0x01, 0xf9}, "rdtscp"},
                                             {{0x0f, 0xae, 0xe8}, "lfence"},
                                             {{0x0f, 0xae, 0xf0}, "mfence"},
                                             {{0x0f, 0xae, 0xf8}, "sfence"},
                                             {{0xfa}, "cli", "_disable"},
                                             {{0xfb}, "sti", "_enable"}}) {
    SCOPED_TRACE(E.Mnemonic);
    for (const auto A : {Arch::X86, Arch::X64})
      for (const auto Format :
           {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
        for (bool NoOpt : {false, true}) {
          // All query outputs are dead. The call/fence remains an ordered
          // effect.
          std::vector<uint8_t> Bytes = {0x53, 0xb8, 0x07, 0, 0, 0,
                                        0xb9, 0x01, 0,    0, 0};
          const auto Offset = Bytes.size();
          Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
          Bytes.insert(Bytes.end(), {0x31, 0xc0, 0x5b, 0xc3});
          auto Image = image(A, Format, std::move(Bytes));
          const auto *Spelling =
              E.CName && Format == BinaryFormat::COFF ? E.CName : E.Mnemonic;
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, nullptr,
                       nullptr, Spelling, Spelling);
          if (::testing::Test::HasFailure())
            return;
        }
  }
}

TEST(X86VirtualizationSource, VmreadMemoryInvalidatesThePriorStackValue) {
  for (bool NoOpt : {false, true}) {
    auto Image =
        image(Arch::X64, BinaryFormat::ELF,
              {0x48, 0x83, 0xec, 0x08, 0x48, 0xc7, 0x04, 0x24, 0x55, 0,
               0,    0,    0xb9, 0x34, 0x12, 0,    0,    0x0f, 0x78, 0x0c,
               0x24, 0x48, 0x8b, 0x04, 0x24, 0x48, 0x83, 0xc4, 0x08, 0xc3});
    PipelineOptions O;
    O.NoOpt = NoOpt;
    O.EmitDumpOutput = false;
    O.OnlyFunctionEntries = {Entry};
    llvm::LLVMContext Context;
    auto R = Pipeline().run(Image, Context, O);
    ASSERT_TRUE(R.Success) << R.Error;
    MedLLVMEmitter Emitter;
    auto Module = Emitter.emit(R.MedFuncs, Context, "vmread_memory", Image.Arch,
                               {}, &Image, Image.Format);
    ASSERT_NE(Module, nullptr);
    if (NoOpt)
      Pipeline::promoteScaffoldingAllocas(*Module);
    else
      (void)Pipeline::optimizeOrPromoteModule(*Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    bool LoadedAfterRead = false;
    for (const auto &F : *Module)
      for (const auto &B : F) {
        bool Read = false;
        for (const auto &I : B) {
          if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I)) {
            if (const auto *Callee = Call->getCalledFunction())
              Read |= Callee->getName() == "llvm.x86.vmread";
            if (const auto *Asm =
                    llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand()))
              Read |=
                  llvm::StringRef(Asm->getAsmString()).starts_with("vmread");
          }
          LoadedAfterRead |= Read && llvm::isa<llvm::LoadInst>(I) &&
                             I.getType()->isIntegerTy(64);
        }
      }
    std::string IR;
    llvm::raw_string_ostream OS(IR);
    Module->print(OS, nullptr);
    EXPECT_TRUE(LoadedAfterRead) << IR;
  }
}

TEST(X86VirtualizationSource, PhysicalRegistersKeepTheirArchitecture) {
  MedOp Op;
  Op.NumInputs = 1;
  Op.Inputs[0].Kind = MedVar::Const;
  Op.Inputs[0].ConstVal = static_cast<uint16_t>(Intrinsic::VmxOff);
  Op.Inputs[0].Size = 2;
  Op.Output.Kind = MedVar::Reg;
  Op.Output.Id = 0;
  Op.Output.Size = 2;
  Op.Output.TheArch = Arch::X64;
  EXPECT_FALSE(x86VirtualizationShapeIsValid(
      Intrinsic::VmxOff, x86VirtualizationMedShape(Op, Arch::X86)));
  Op.Output.TheArch = Arch::X86;
  EXPECT_TRUE(x86VirtualizationShapeIsValid(
      Intrinsic::VmxOff, x86VirtualizationMedShape(Op, Arch::X86)));
  // A temporary's default TheArch does not establish physical ownership.
  Op.Output.Kind = MedVar::Temp;
  Op.Output.TheArch = Arch::X64;
  EXPECT_TRUE(x86VirtualizationShapeIsValid(
      Intrinsic::VmxOff, x86VirtualizationMedShape(Op, Arch::X86)));
}

TEST(X86VirtualizationSource, CpuidCExecutesOnceWithSubleafAndUnsignedOutputs) {
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-cpuid-source", Directory));
  auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool NoOpt : {false, true}) {
      // Store every architectural result into a 64-bit cell. High-bit words
      // expose accidental sign extension of MSVC's signed int output array.
      std::vector<uint8_t> Bytes = {
          0x53, 0x49,
          0x89, Format == BinaryFormat::COFF ? uint8_t{0xc9} : uint8_t{0xf9},
          0xb8, 7,
          0,    0,
          0,    0xb9,
          1,    0,
          0,    0,
          0x0f, 0xa2,
          0x49, 0x89,
          0x01, 0x49,
          0x89, 0x59,
          0x08, 0x49,
          0x89, 0x49,
          0x10, 0x49,
          0x89, 0x51,
          0x18, 0x31,
          0xc0, 0x5b,
          0xc3};
      auto Image = image(Arch::X64, Format, std::move(Bytes));
      std::string High;
      sourceRoutes(Image, NoOpt, Entry + 14, "cpuid", &High);
      if (::testing::Test::HasFailure())
        return;
      std::string Program = R"C(
#include <stdint.h>
static unsigned calls, leaf_seen, subleaf_seen;
static const uint32_t words[4] = {0x80000000u, 0xfedcba98u, 0x87654321u, 0xffffffffu};
static void query(unsigned leaf, unsigned subleaf, unsigned *a, unsigned *b,
                  unsigned *c, unsigned *d) {
  ++calls; leaf_seen = leaf; subleaf_seen = subleaf;
  *a = words[0]; *b = words[1]; *c = words[2]; *d = words[3];
}
#define __cpuid(l,a,b,c,d) query(l,0,&(a),&(b),&(c),&(d))
#define __cpuid_count(l,s,a,b,c,d) query(l,s,&(a),&(b),&(c),&(d))
#define __cpuidex(o,l,s) query(l,s,(unsigned *)&o[0],(unsigned *)&o[1],(unsigned *)&o[2],(unsigned *)&o[3])
#define _ReadWriteBarrier() __atomic_signal_fence(__ATOMIC_SEQ_CST)
)C";
      // Only the intrinsic/header environment is replaced. Keep the emitted
      // declaration and body unchanged, including all four output transports.
      llvm::SmallVector<llvm::StringRef> Lines;
      llvm::StringRef(High).split(Lines, '\n');
      for (const auto Line : Lines)
        if (!Line.starts_with("#include"))
          Program += Line.str() + '\n';
      Program += R"C(
int main(void) {
  uint64_t out[4] = {0, 0, 0, 0};
  (void)virtualization_test(out);
  if (calls != 1 || leaf_seen != 7 || subleaf_seen != 1) return 1;
  for (unsigned i = 0; i < 4; ++i) if (out[i] != words[i]) return 2 + i;
  return 0;
}
)C";
      llvm::SmallString<128> Input(Directory), Executable(Directory),
          ErrorFile(Directory);
      llvm::sys::path::append(Input, "cpuid.c");
      llvm::sys::path::append(Executable, "cpuid.exe");
      llvm::sys::path::append(ErrorFile, "clang.err");
      std::error_code Error;
      llvm::raw_fd_ostream OS(Input, Error);
      ASSERT_FALSE(Error);
      OS << Program;
      OS.close();
      ASSERT_FALSE(OS.has_error());
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(Optimization);
        const std::vector<llvm::StringRef> Arguments = {
            Compiler, "-std=gnu11", "-fno-strict-aliasing", Optimization, Input,
            "-o",     Executable};
        const std::optional<llvm::StringRef> Redirects[] = {
            std::nullopt, std::nullopt, ErrorFile.str()};
        const int Status = llvm::sys::ExecuteAndWait(Compiler, Arguments,
                                                     std::nullopt, Redirects);
        const auto Diagnostics = llvm::MemoryBuffer::getFile(ErrorFile);
        ASSERT_EQ(Status, 0)
            << (Diagnostics ? (*Diagnostics)->getBuffer().str() : "")
            << Program;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(Executable, {Executable}), 0)
            << High;
      }
    }
}

TEST(X86VirtualizationSource, WindowsIntrinsicsCompileWithRealMingwHeaders) {
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-intrinsic-headers",
                                                    Directory));
  auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  llvm::SmallString<128> Input(Directory), Object(Directory), Errors(Directory);
  llvm::sys::path::append(Input, "intrinsics.c");
  llvm::sys::path::append(Object, "intrinsics.obj");
  llvm::sys::path::append(Errors, "clang.err");
  auto Write = [&](llvm::StringRef Text) {
    std::error_code Error;
    llvm::raw_fd_ostream OS(Input, Error);
    EXPECT_FALSE(Error);
    OS << Text;
    OS.close();
    EXPECT_FALSE(OS.has_error());
  };
  auto Compile = [&](llvm::StringRef Optimization) {
    const std::vector<llvm::StringRef> Arguments = {
        Compiler,
        "--target=x86_64-w64-windows-gnu",
        "-std=gnu11",
        "-fms-extensions",
        "-fno-strict-aliasing",
        Optimization,
        "-c",
        Input,
        "-o",
        Object};
    const std::optional<llvm::StringRef> Redirects[] = {
        std::nullopt, std::nullopt, Errors.str()};
    return llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt,
                                     Redirects);
  };
  Write("#include <stdint.h>\n#include <string.h>\n#include <intrin.h>\n");
  if (Compile("-O0") != 0)
    GTEST_SKIP() << "MinGW target headers are unavailable";
  const std::vector<std::vector<uint8_t>> Cases = {
      {0x53, 0xb8, 7, 0, 0, 0, 0xb9, 1, 0, 0, 0, 0x0f, 0xa2, 0x5b, 0xc3},
      {0xcd, 0x2c, 0xc3}};
  for (const auto &Bytes : Cases) {
    auto Image = image(Arch::X64, BinaryFormat::COFF, Bytes);
    std::string High, LLVM;
    sourceRoutes(Image, false, Entry, {}, &High, &LLVM);
    ASSERT_FALSE(::testing::Test::HasFailure());
    for (const auto &Source : {High, LLVM}) {
      Write(Source);
      for (const char *Optimization : {"-O0", "-O2"}) {
        const int Status = Compile(Optimization);
        const auto Diagnostics = llvm::MemoryBuffer::getFile(Errors);
        EXPECT_EQ(Status, 0)
            << (Diagnostics ? (*Diagnostics)->getBuffer().str() : "") << Source;
      }
    }
  }
}

namespace {
std::string freestandingC(std::string Source) {
  // Cross-target checks use the real compiler intrinsic headers without
  // requiring a target CRT installation. Only the standard memory prototypes
  // are supplied; generated declarations, bodies and assembly stay intact.
  const std::string Include = "#include <string.h>";
  if (const auto At = Source.find(Include); At != std::string::npos)
    Source.replace(At, Include.size(),
                   "extern void *memcpy(void *, const void *, __SIZE_TYPE__);\n"
                   "extern void *memset(void *, int, __SIZE_TYPE__);");
  return Source;
}

std::string faultDriver(const BinaryImage &Image) {
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  OS << R"C(
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
extern void virtualization_test(void);
extern void neverd_original(void);
static int result_fd;
static void fault(int signal, siginfo_t *info, void *context) {
  int result[2] = {signal, info->si_code};
  (void)context;
  _exit(write(result_fd, result, sizeof(result)) != sizeof(result));
}
static int observe(void (*fn)(void), int result[2]) {
  int descriptors[2];
  if (pipe(descriptors)) return 1;
  pid_t pid = fork();
  if (pid < 0) return 2;
  if (!pid) {
    close(descriptors[0]);
    result_fd = descriptors[1];
    struct sigaction action = {0};
    action.sa_sigaction = fault;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGILL, &action, 0) || sigaction(SIGSEGV, &action, 0) ||
        sigaction(SIGBUS, &action, 0)) _exit(3);
    fn();
    _exit(4); // Fixtures deliberately require an architectural fault.
  }
  close(descriptors[1]);
  ssize_t bytes = read(descriptors[0], result, 2 * sizeof(int));
  close(descriptors[0]);
  int status;
  if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) || bytes != 2 * sizeof(int)) return 5;
  return 0;
}
int main(void) {
  int expected[2], actual[2];
  if (observe(neverd_original, expected) ||
      observe(virtualization_test, actual)) return 1;
  return expected[0] != actual[0] || expected[1] != actual[1];
}
__asm__(".text\n.globl neverd_original\nneverd_original:\n"
)C";
  for (const auto Byte : Image.Segments.front().Data)
    OS << "\".byte " << unsigned(Byte) << "\\n\"\n";
  OS << ");\n";
  return Source;
}

// Compile the actual LLVM assembly and both emitted C routes, including all
// output constraints. Success fixtures execute against an independent expected
// value; selected system-memory fixtures instead compare faults with raw bytes.
void compileRoutes(BinaryImage &Image, bool NoOpt, va_t Address,
                   llvm::StringRef Mnemonic,
                   std::optional<uint64_t> Expected = std::nullopt,
                   bool OriginalBytes = false, bool CompareFaults = false,
                   llvm::StringRef CustomDriver = {},
                   llvm::ArrayRef<uint8_t> ExpectedInstruction = {},
                   uint16_t RequiredReturnBytes = 0,
                   bool CompileForImageFormat = false,
                   llvm::StringRef NativeCCompiler = {}) {
  const bool Execute = Expected || CompareFaults || !CustomDriver.empty();
#if !defined(__linux__) || !defined(__x86_64__)
  if (Execute)
    GTEST_SKIP() << "Native execution fixture requires Linux x86-64";
#endif
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  auto LinkArguments = [&](llvm::StringRef Driver, llvm::StringRef Object,
                           llvm::StringRef Executable) {
    std::vector<llvm::StringRef> Args = {Compiler, Driver, Object, "-o",
                                         Executable};
    if (Image.Arch == Arch::X86)
      Args.insert(Args.end(), {"--target=i386-unknown-linux-gnu", "-nostdlib",
                               "-no-pie", "-fno-builtin", "-Wl,-e,_start"});
    return Args;
  };
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-x86-source", Directory));
  auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  std::string High, LLVM, Native;
  std::vector<uint8_t> NativeObject;
  bool UsesForkNative = false;
  sourceRoutes(Image, NoOpt, Address, Mnemonic, &High, &LLVM, {}, {}, &Native,
               &NativeObject, RequiredReturnBytes, &UsesForkNative);
  if (::testing::Test::HasFailure())
    return;
  if (!ExpectedInstruction.empty())
    EXPECT_NE(std::search(NativeObject.begin(), NativeObject.end(),
                          ExpectedInstruction.begin(),
                          ExpectedInstruction.end()),
              NativeObject.end());
  const llvm::StringRef CCompiler =
      NativeCCompiler.empty() ? llvm::StringRef(Compiler) : NativeCCompiler;
  unsigned Route = 0;
  for (auto Source : {High, LLVM, Native}) {
    SCOPED_TRACE(Route);
    const bool IR = Route++ == 2;
    // A stock Clang cannot consume the fork's new native intrinsic IDs.
    // sourceRoutes already compiles these with the linked SDK, and the native
    // object execution below uses that result. Both C routes still compile at
    // O0/O2 with stock Clang to check their assembly fallback.
    const llvm::StringRef SourceCompiler =
        IR ? NEVERD_TEST_IR_CLANG : CCompiler;
    if (IR && (UsesForkNative ||
               !neverd::test::compilerReadsCurrentIR(SourceCompiler)))
      continue;
    if (!IR)
      Source = freestandingC(std::move(Source));
    llvm::SmallString<128> Input(Directory), Output(Directory),
        ErrorFile(Directory), Driver(Directory), Executable(Directory);
    llvm::sys::path::append(Input, IR ? "source.ll" : "source.c");
    llvm::sys::path::append(Output, "source.o");
    llvm::sys::path::append(ErrorFile, "clang.err");
    llvm::sys::path::append(Driver, "driver.c");
    llvm::sys::path::append(Executable, "check");
    std::error_code Error;
    llvm::raw_fd_ostream OS(Input, Error);
    ASSERT_FALSE(Error);
    OS << Source;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    if (Execute) {
      llvm::raw_fd_ostream DriverOS(Driver, Error);
      ASSERT_FALSE(Error);
      if (!CustomDriver.empty())
        DriverOS << CustomDriver;
      else if (CompareFaults) {
        ASSERT_EQ(Image.Arch, Arch::X64);
        DriverOS << faultDriver(Image);
      } else if (Image.Arch == Arch::X86) {
        DriverOS << R"C(
void *memcpy(void *d, const void *s, unsigned n) {
  for (unsigned i = 0; i < n; ++i) ((unsigned char *)d)[i] = ((const unsigned char *)s)[i];
  return d;
}
void *memset(void *d, int c, unsigned n) {
  for (unsigned i = 0; i < n; ++i) ((unsigned char *)d)[i] = c;
  return d;
}
extern unsigned virtualization_test(void);
void _start(void) {
  unsigned status = virtualization_test() != )C"
                 << *Expected << R"C(U;
  __asm__ volatile("int $0x80" : : "a"(1), "b"(status) : "memory");
  __builtin_unreachable();
}
)C";
      } else
        DriverOS << "extern unsigned long long virtualization_test(void);\n"
                    "int main(void) { return virtualization_test() != "
                 << *Expected << "ULL; }\n";
      DriverOS.close();
      ASSERT_FALSE(DriverOS.has_error());
    }
    for (const char *Optimization : {"-O0", "-O2"}) {
      SCOPED_TRACE(Optimization);
      const char *Target = Image.Arch == Arch::X86
                               ? "--target=i386-unknown-linux-gnu"
                               : "--target=x86_64-unknown-linux-gnu";
      if (CompileForImageFormat && !Execute) {
        if (Image.Format == BinaryFormat::COFF)
          Target = Image.Arch == Arch::X86 ? "--target=i686-pc-windows-msvc"
                                           : "--target=x86_64-pc-windows-msvc";
        else if (Image.Format == BinaryFormat::MachO)
          Target = Image.Arch == Arch::X86 ? "--target=i386-apple-darwin"
                                           : "--target=x86_64-apple-darwin";
      }
      SCOPED_TRACE(SourceCompiler.str());
      std::vector<llvm::StringRef> Arguments = {
          SourceCompiler, Target, Optimization, "-c", Input, "-o", Output};
      if (!IR && !NativeCCompiler.empty())
        Arguments.insert(Arguments.end(),
                         {"-fno-lto", "-fno-builtin-mimalloc"});
      // Match Codegen's x86 SSE2 baseline. Clang's plain i386 target has no
      // XMM register class for the emitted floating-point assembly operands.
      if (Image.Arch == Arch::X86)
        Arguments.push_back("-msse2");
      if (!IR)
        Arguments.insert(Arguments.end(),
                         {"-std=gnu11", "-ffreestanding",
                          "-fno-strict-aliasing",
                          "-Werror=implicit-function-declaration"});
      if (!IR && Expected)
        Arguments.push_back("-Werror=return-type");
      const std::optional<llvm::StringRef> Redirects[] = {
          std::nullopt, std::nullopt, ErrorFile.str()};
      const int Status = llvm::sys::ExecuteAndWait(SourceCompiler, Arguments,
                                                   std::nullopt, Redirects);
      const auto Diagnostics = llvm::MemoryBuffer::getFile(ErrorFile);
      ASSERT_EQ(Status, 0) << (Diagnostics ? (*Diagnostics)->getBuffer().str()
                                           : "")
                           << Source;
      if (!ExpectedInstruction.empty()) {
        const auto Object = llvm::MemoryBuffer::getFile(Output);
        ASSERT_TRUE(Object);
        const auto Bytes = (*Object)->getBuffer();
        const llvm::StringRef Instruction(
            reinterpret_cast<const char *>(ExpectedInstruction.data()),
            ExpectedInstruction.size());
        EXPECT_TRUE(Bytes.contains(Instruction)) << Source;
      }
      if (Execute) {
        const int Linked = llvm::sys::ExecuteAndWait(
            Compiler, LinkArguments(Driver, Output, Executable), std::nullopt,
            Redirects);
        const auto LinkDiagnostics = llvm::MemoryBuffer::getFile(ErrorFile);
        ASSERT_EQ(Linked, 0)
            << (LinkDiagnostics ? (*LinkDiagnostics)->getBuffer().str() : "");
        EXPECT_EQ(llvm::sys::ExecuteAndWait(Executable, {Executable}), 0)
            << Source;
      }
    }
  }
  if (Execute) {
    // The repository's LLVM fork is the native oracle. The system Clang above
    // independently checks emitted IR compatibility and compiles generated C.
    llvm::SmallString<128> Object(Directory), Driver(Directory),
        Executable(Directory);
    llvm::sys::path::append(Object, "neverd.o");
    llvm::sys::path::append(Driver, "driver.c");
    llvm::sys::path::append(Executable, "neverd-check");
    std::error_code Error;
    llvm::raw_fd_ostream OS(Object, Error);
    ASSERT_FALSE(Error);
    OS.write(reinterpret_cast<const char *>(NativeObject.data()),
             NativeObject.size());
    OS.close();
    ASSERT_FALSE(OS.has_error());
    ASSERT_EQ(llvm::sys::ExecuteAndWait(
                  Compiler, LinkArguments(Driver, Object, Executable)),
              0);
    EXPECT_EQ(llvm::sys::ExecuteAndWait(Executable, {Executable}), 0);
    if (OriginalBytes) {
      llvm::SmallString<128> Assembly(Directory);
      llvm::sys::path::append(Assembly, "original.s");
      llvm::raw_fd_ostream Original(Assembly, Error);
      ASSERT_FALSE(Error);
      Original << ".text\n.globl virtualization_test\nvirtualization_test:\n";
      for (const auto Byte : Image.Segments.front().Data)
        Original << ".byte " << unsigned(Byte) << '\n';
      Original << ".section .note.GNU-stack,\"\",@progbits\n";
      Original.close();
      ASSERT_FALSE(Original.has_error());
      ASSERT_EQ(llvm::sys::ExecuteAndWait(
                    Compiler, LinkArguments(Driver, Assembly, Executable)),
                0);
      EXPECT_EQ(llvm::sys::ExecuteAndWait(Executable, {Executable}), 0);
    }
  }
}

std::vector<uint8_t> fpEncodingFunction(Arch A) {
  if (A == Arch::X86)
    return {0xb8, 3, 0, 0, 0, 0xf2, 0x0f, 0x2a, 0xc8, 0xb8, 7, 0, 0, 0, 0xf2,
            0x0f, 0x2a, 0xd0, 0xc4, 0xc1, 0x33, 0x58, 0xc2, // VADDSD;
                                                            // ignored
                                                            // B/vvvv[3].
            0xc4, 0xc1, 0x7b, 0x2c, 0xc0, // VCVTTSD2SI; ignored B.
            0xc3};
  return {0x48, 0x83, 0xec, 0x28, // SUB rsp,40.
          0x48, 0xb8, 0,    0,    0,    0,    0,    0,
          0xf0, 0x3f, 0x48, 0x89, 0x04, 0x24, // [rsp] = 1.0.
          0x48, 0xb8, 0,    0,    0,    0,    0,    0,
          0,    0x40, 0x48, 0x89, 0x44, 0x24, 0x08, // [rsp+8] = 2.0.
          0x66, 0x0f, 0x10, 0x04, 0x24,             // MOVUPD xmm0,[rsp].
          0xd5, 0x48, 0x8d, 0x04, 0x24,             // LEA r16,[rsp].
          0x66, 0xd5, 0xd0, 0x58, 0x00,             // ADDPD xmm0,[r16].
          0xf2, 0xd5, 0xc8, 0x2c, 0xc8,             // CVTTSD2SI r17,xmm0.
          0xd5, 0x48, 0x89, 0xc8,                   // MOV rax,r17.
          0x48, 0x83, 0xc4, 0x28, 0xc3};
}
} // namespace

namespace {
struct SystemRegisterEncoding {
  bool Debug;
  unsigned Index;
  bool Write;
  bool Dead;
  size_t Offset;
  std::vector<uint8_t> Bytes;

  std::string nativeName(Arch A) const {
    return "llvm.x86." + std::string(Write ? "write" : "read") +
           (Debug ? "dr" : "cr") + (A == Arch::X86 ? "32" : "");
  }
};

std::vector<SystemRegisterEncoding> systemRegisterEncodings(Arch A) {
  std::vector<SystemRegisterEncoding> Result;
  for (bool Debug : {false, true})
    for (unsigned Index = 0; Index <= 8; ++Index) {
      if (Debug ? Index == 8
                : (Index != 0 && Index != 2 && Index != 3 && Index != 4 &&
                   (Index != 8 || A != Arch::X64)))
        continue;
      for (bool Write : {false, true})
        for (bool Dead : {false, true}) {
          if (Dead && Write)
            continue;
          std::vector<uint8_t> Bytes;
          if (Write)
            Bytes = A == Arch::X64
                        ? std::vector<uint8_t>{0x48, 0xb8, 0x55, 0xaa, 0x23,
                                               0x81, 0x67, 0x45, 0xfe, 0xab}
                        : std::vector<uint8_t>{0xb8, 0x55, 0xaa, 0x23, 0x81};
          const auto Offset = Bytes.size();
          if (Index == 8)
            Bytes.push_back(0x44);
          Bytes.insert(Bytes.end(), {0x0f, uint8_t(0x20 + Debug + 2 * Write),
                                     uint8_t(0xc0 + 8 * (Index & 7))});
          if (Dead)
            Bytes.insert(Bytes.end(), {0x31, 0xc0});
          Bytes.push_back(0xc3);
          Result.push_back(
              {Debug, Index, Write, Dead, Offset, std::move(Bytes)});
        }
    }
  return Result;
}

struct SystemRegisterTarget {
  Arch TheArch;
  BinaryFormat Format;
  const char *Name;
};

void PrintTo(const SystemRegisterTarget &Target, std::ostream *OS) {
  *OS << Target.Name;
}

class X86SystemRegisterAccess
    : public testing::TestWithParam<SystemRegisterTarget> {};
} // namespace

TEST_P(X86SystemRegisterAccess,
       EveryLegalAccessCompilesAndRetainsNativeFaults) {
  const auto A = GetParam().TheArch;
  const auto Format = GetParam().Format;
  unsigned Fixtures = 0;
  for (const auto &E : systemRegisterEncodings(A)) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    SCOPED_TRACE(static_cast<unsigned>(Format));
    SCOPED_TRACE(E.Debug);
    SCOPED_TRACE(E.Index);
    SCOPED_TRACE(E.Write);
    SCOPED_TRACE(E.Dead);
    auto Image = image(A, Format, E.Bytes);
    // Allocation may change the GPR in ModRM. The opcode still
    // distinguishes CR/DR reads/writes, including dead reads.
    const std::vector<uint8_t> Opcode = {0x0f,
                                         uint8_t(0x20 + E.Debug + 2 * E.Write)};
    // Every CPL3 access must match the original instruction's
    // fault, including DR4/5. Other targets are compiled only.
    compileRoutes(Image, false, Entry + E.Offset, {}, std::nullopt, false,
                  A == Arch::X64 && Format == BinaryFormat::ELF, {}, Opcode, 0,
                  true);
    if (::testing::Test::HasFailure() || ::testing::Test::IsSkipped())
      return;
    ++Fixtures;
  }
  EXPECT_EQ(Fixtures, A == Arch::X64 ? 39U : 36U);
  RecordProperty("source_fixtures", Fixtures);
}

// Each architecture/format keeps every CR/DR input and source route within its
// own ordinary CTest deadline. The six cells retain all 225 native inputs.
INSTANTIATE_TEST_SUITE_P(
    NativeFormats, X86SystemRegisterAccess,
    testing::Values(
        SystemRegisterTarget{Arch::X86, BinaryFormat::ELF, "X86ELF"},
        SystemRegisterTarget{Arch::X86, BinaryFormat::COFF, "X86COFF"},
        SystemRegisterTarget{Arch::X86, BinaryFormat::MachO, "X86MachO"},
        SystemRegisterTarget{Arch::X64, BinaryFormat::ELF, "X64ELF"},
        SystemRegisterTarget{Arch::X64, BinaryFormat::COFF, "X64COFF"},
        SystemRegisterTarget{Arch::X64, BinaryFormat::MachO, "X64MachO"}),
    [](const testing::TestParamInfo<SystemRegisterTarget> &Info) {
      return Info.param.Name;
    });

TEST(X86FPEncodingSource, BothModesSurviveEveryFormatAndSourceRoute) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const bool NoOpt : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        auto Image = image(A, Format, fpEncodingFunction(A));
        ASSERT_NO_FATAL_FAILURE(sourceRoutes(Image, NoOpt, Entry, {}));
      }
}

TEST(X86FPEncodingSource, Rex2ExecutesThroughEveryRouteWithoutAPXHardware) {
  for (const bool NoOpt : {false, true}) {
    SCOPED_TRACE(NoOpt);
    auto Image =
        image(Arch::X64, BinaryFormat::ELF, fpEncodingFunction(Arch::X64));
    ASSERT_NO_FATAL_FAILURE(compileRoutes(Image, NoOpt, Entry, {}, 2));
  }
}

TEST(X86FPEncodingSource, Mode32IgnoredFieldsAgreeWithOriginalNativeBytes) {
  if (!llvm::sys::getHostCPUFeatures().lookup("avx"))
    GTEST_SKIP() << "Original VEX instruction oracle requires AVX";
  for (const bool NoOpt : {false, true}) {
    SCOPED_TRACE(NoOpt);
    auto Image =
        image(Arch::X86, BinaryFormat::ELF, fpEncodingFunction(Arch::X86));
    ASSERT_NO_FATAL_FAILURE(compileRoutes(Image, NoOpt, Entry, {}, 10, true));
  }
}

TEST(X86VectorEncodingSource, Mode32IgnoredExtensionsExecuteThroughEveryRoute) {
  for (const bool NoOpt : {false, true}) {
    SCOPED_TRACE(NoOpt);
    auto Image =
        image(Arch::X86, BinaryFormat::ELF,
              {0xb8, 7,    0,    0,    0,    0x66, 0x0f, 0x6e, 0xc8, 0xb8,
               11,   0,    0,    0,    0x66, 0x0f, 0x6e, 0xd0, 0x62, 0xc1,
               0x35, 0x08, 0xfe, 0xc2, 0x66, 0x0f, 0x7e, 0xc0, 0xc3});
    // vpaddd xmm0, xmm1, xmm2: R', B and vvvv[3] are ignored in this mode.
    // No host AVX-512 feature is needed for the lifted integer arithmetic.
    compileRoutes(Image, NoOpt, Entry + 18, {}, 18);
    if (::testing::Test::HasFailure())
      return;
  }
}

TEST(X86VirtualizationSource,
     GeneratedAssemblyCompilesForBothWordSizesAtO0AndO2) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto &E : nativeVirtualizationEncodings()) {
      const auto C = x86VirtualizationContract(E.Id);
      SCOPED_TRACE(C.Mnemonic);
      size_t Offset;
      auto Image = image(A, BinaryFormat::ELF, function(A, E.Bytes, Offset));
      compileRoutes(Image, false, Entry + Offset, C.Mnemonic);
      if (::testing::Test::HasFailure())
        return;
    }
}

TEST(X86VirtualizationSource, QualifiedSdkUsesNativeVirtualizationCalls) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.vmread.address"))
    GTEST_SKIP() << "requires the qualified native virtualization SDK";
  unsigned Cases = 0;
  unsigned AssemblyCases = 0;
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (const auto &E : nativeVirtualizationEncodings()) {
          const auto C = x86VirtualizationContract(E.Id);
          for (const auto Space :
               {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
                NdMemoryAddressSpace::X86GS}) {
            const auto Plan = x86VirtualizationNative(
                E.Id, A, Space, physicalAddressBytes(E, A));
            if (!Plan)
              continue;
            SCOPED_TRACE(Plan->LLVMName);
            SCOPED_TRACE(static_cast<unsigned>(Format));
            SCOPED_TRACE(NoOpt);
            auto Bytes = E.Bytes;
            if (Space != NdMemoryAddressSpace::Default)
              Bytes.insert(Bytes.begin(), Plan->SegmentPrefix);
            size_t Offset;
            auto Image = image(A, Format, function(A, Bytes, Offset));
            std::string IR;
            std::vector<uint8_t> Object;
            sourceRoutes(Image, NoOpt, Entry + Offset, C.Mnemonic, nullptr,
                         nullptr, {}, {}, &IR, &Object);
            if (::testing::Test::HasFailure())
              return;
            if (llvm::Intrinsic::lookupIntrinsicID(Plan->LLVMName)) {
              EXPECT_NE(IR.find("@" + Plan->LLVMName + "("), std::string::npos)
                  << IR;
              EXPECT_EQ(IR.find("asm sideeffect \"" + std::string(C.Mnemonic)),
                        std::string::npos)
                  << IR;
              ++Cases;
            } else {
              EXPECT_EQ(E.Id, Intrinsic::VmxOff);
              EXPECT_NE(IR.find("asm sideeffect \"vmxoff"), std::string::npos)
                  << IR;
              EXPECT_EQ(IR.find("@llvm.x86.vmxoff("), std::string::npos) << IR;
              ++AssemblyCases;
            }
          }
        }
  RecordProperty("native_modules", Cases);
  RecordProperty("assembly_modules", AssemblyCases);
}

namespace {
void compileNativeC(const std::string &Compiler, llvm::StringRef Directory,
                    BinaryFormat Format, const std::string &Source,
                    const std::string &LLVMName, unsigned &Cases,
                    std::optional<uint16_t> RequiredPort = std::nullopt,
                    bool CompileObject = false, bool NeverC = true) {
  llvm::SmallString<128> Input(Directory), Output(Directory), Errors(Directory);
  llvm::sys::path::append(Input, "source.c");
  llvm::sys::path::append(Output, "source.ll");
  llvm::sys::path::append(Errors, "compiler.err");
  std::error_code Error;
  llvm::raw_fd_ostream OS(Input, Error);
  ASSERT_FALSE(Error);
  OS << freestandingC(Source);
  OS.close();
  for (const char *Opt : {"-O0", "-O2"}) {
    SCOPED_TRACE(Opt);
    const char *Target =
        Format == BinaryFormat::COFF    ? "--target=x86_64-pc-windows-msvc"
        : Format == BinaryFormat::MachO ? "--target=x86_64-apple-darwin"
                                        : "--target=x86_64-linux-gnu";
    std::vector<llvm::StringRef> Arguments = {
        Compiler,     Target,
        "-std=gnu23", "-ffreestanding",
        "-fno-lto",   "-Werror=implicit-function-declaration",
        "-S",         "-emit-llvm",
        Opt,          Input,
        "-o",         Output};
    if (NeverC)
      Arguments.push_back("-fno-builtin-mimalloc");
    const std::optional<llvm::StringRef> Redirects[] = {
        std::nullopt, std::nullopt, Errors.str()};
    const int Status = llvm::sys::ExecuteAndWait(Compiler, Arguments,
                                                 std::nullopt, Redirects, 30);
    const auto Diagnostics = llvm::MemoryBuffer::getFile(Errors);
    ASSERT_EQ(Status, 0) << (Diagnostics ? (*Diagnostics)->getBuffer().str()
                                         : "")
                         << Source;
    const auto IR = llvm::MemoryBuffer::getFile(Output);
    ASSERT_TRUE(IR);
    EXPECT_TRUE((*IR)->getBuffer().contains("@" + LLVMName + "("))
        << (*IR)->getBuffer().str() << '\n'
        << Source;
    EXPECT_FALSE((*IR)->getBuffer().contains(" asm "))
        << (*IR)->getBuffer().str();
    if (RequiredPort && llvm::StringRef(Opt) == "-O2")
      EXPECT_TRUE((*IR)->getBuffer().contains("@" + LLVMName + "(i16 " +
                                              std::to_string(*RequiredPort)))
          << (*IR)->getBuffer().str();
    if (CompileObject) {
      auto ObjectArguments = Arguments;
      ObjectArguments.erase(std::find(ObjectArguments.begin(),
                                      ObjectArguments.end(), "-emit-llvm"));
      *std::find(ObjectArguments.begin(), ObjectArguments.end(), "-S") = "-c";
      ObjectArguments.emplace_back("-mllvm");
      ObjectArguments.emplace_back("-verify-machineinstrs");
      const int ObjectStatus = llvm::sys::ExecuteAndWait(
          Compiler, ObjectArguments, std::nullopt, Redirects, 30);
      const auto ObjectDiagnostics = llvm::MemoryBuffer::getFile(Errors);
      ASSERT_EQ(ObjectStatus, 0)
          << (ObjectDiagnostics ? (*ObjectDiagnostics)->getBuffer().str() : "")
          << Source;
      const auto Object = llvm::MemoryBuffer::getFile(Output);
      ASSERT_TRUE(Object);
      EXPECT_FALSE((*Object)->getBuffer().empty());
    }
    ++Cases;
  }
}
} // namespace

TEST_P(X86SystemRegisterAccess, NeverCCompilesBothRoutesToNativeIntrinsics) {
  if (GetParam().TheArch != Arch::X64)
    GTEST_SKIP() << "NeverC targets x64";
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-native-sysreg-c",
                                                    Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (bool NoOpt : {false, true})
    for (const auto &E : systemRegisterEncodings(Arch::X64)) {
      SCOPED_TRACE(E.nativeName(Arch::X64));
      SCOPED_TRACE(E.Index);
      SCOPED_TRACE(E.Dead);
      SCOPED_TRACE(NoOpt);
      auto Image = image(Arch::X64, GetParam().Format, E.Bytes);
      std::string High, LLVM, Native;
      sourceRoutes(Image, NoOpt, Entry + E.Offset, {}, &High, &LLVM, {}, {},
                   &Native);
      if (::testing::Test::HasFailure())
        return;
      const auto Name = E.nativeName(Arch::X64);
      if (llvm::Intrinsic::lookupIntrinsicID(Name)) {
        EXPECT_NE(Native.find("@" + Name + "(i32 " + std::to_string(E.Index)),
                  std::string::npos)
            << Native;
        EXPECT_EQ(Native.find(" asm "), std::string::npos) << Native;
      }
      for (const auto &Source : {High, LLVM}) {
        EXPECT_NE(Source.find("__builtin_ia32_" + Name.substr(9) + "(" +
                              std::to_string(E.Index)),
                  std::string::npos)
            << Source;
        compileNativeC(Compiler, Directory, GetParam().Format, Source, Name,
                       Cases);
        if (::testing::Test::HasFailure())
          return;
      }
    }
  EXPECT_EQ(Cases, 312u);
  RecordProperty("native_system_register_c_compilations", Cases);
}

namespace {
struct DescriptorStateEncoding {
  X86DescriptorStateNative Plan;
  size_t Offset;
  std::vector<uint8_t> Bytes;
};

std::vector<DescriptorStateEncoding> descriptorStateEncodings(Arch A) {
  struct Encoding {
    Intrinsic Id;
    uint8_t Opcode;
    uint8_t Extension;
  };
  const Encoding Opcodes[] = {
      {Intrinsic::Lgdt, 1, 2},      {Intrinsic::Lidt, 1, 3},
      {Intrinsic::Sgdt, 1, 0},      {Intrinsic::Sidt, 1, 1},
      {Intrinsic::Invlpg, 1, 7},    {Intrinsic::Lldt, 0, 2},
      {Intrinsic::Ltr, 0, 3},       {Intrinsic::Lmsw, 1, 6},
      {Intrinsic::Sldt, 0, 0},      {Intrinsic::Str, 0, 1},
      {Intrinsic::Smsw, 1, 4},      {Intrinsic::Verr, 0, 4},
      {Intrinsic::Verw, 0, 5},      {Intrinsic::X86Lgdt16, 1, 2},
      {Intrinsic::X86Lidt16, 1, 3}, {Intrinsic::X86Sgdt16, 1, 0},
      {Intrinsic::X86Sidt16, 1, 1}};
  std::vector<DescriptorStateEncoding> Result;
  for (const auto &E : Opcodes)
    for (bool Memory : {false, true})
      for (unsigned Size : {0u, 1u, 2u, 4u, 8u})
        for (auto Space :
             {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
              NdMemoryAddressSpace::X86GS}) {
          // Verify's dead result is covered by the independent raw-call tests;
          // here return native ZF, rather than the pre-instruction EAX seed.
          if (isX86DescriptorVerify(E.Id) && Size != 1)
            continue;
          const auto Plan =
              x86DescriptorStateNative(E.Id, A, Memory, Size, Space);
          if (!Plan)
            continue;
          std::vector<uint8_t> Bytes = {0x31, 0xc0};
          const size_t Offset = Bytes.size();
          if (Space != NdMemoryAddressSpace::Default)
            Bytes.push_back(Space == NdMemoryAddressSpace::X86FS ? 0x64 : 0x65);
          if (isX86DescriptorTable16(E.Id) || (!Memory && Size == 2))
            Bytes.push_back(0x66);
          if (!Memory && Size == 8)
            Bytes.push_back(0x48);
          Bytes.insert(Bytes.end(),
                       {0x0f, E.Opcode,
                        uint8_t((Memory ? 0 : 0xc0) | (E.Extension << 3))});
          if (Plan->Verify)
            Bytes.insert(Bytes.end(), {0x0f, 0x94, 0xc0});
          Bytes.push_back(0xc3);
          Result.push_back({*Plan, Offset, std::move(Bytes)});
        }
  const auto Live = Result;
  for (const auto &E : Live) {
    if (!E.Plan.ResultBytes)
      continue;
    auto Dead = E;
    Dead.Bytes.insert(Dead.Bytes.end() - 1, {0x31, 0xc0});
    Result.push_back(std::move(Dead));
  }

  return Result;
}
} // namespace

TEST_P(X86SystemRegisterAccess, DescriptorStateFormsSurviveBothSourceRoutes) {
  const auto A = GetParam().TheArch;
  unsigned Cases = 0;
  for (const auto &E : descriptorStateEncodings(A)) {
    SCOPED_TRACE(E.Plan.LLVMName);
    SCOPED_TRACE(E.Plan.Segment);
    auto Image = image(A, GetParam().Format, E.Bytes);
    const bool Fault = A == Arch::X64 &&
                       GetParam().Format == BinaryFormat::ELF &&
                       E.Plan.Memory && !E.Plan.Address;
    compileRoutes(Image, false, Entry + E.Offset, {}, std::nullopt, false,
                  Fault, {}, {}, 0, true);
    if (::testing::Test::HasFailure() || ::testing::Test::IsSkipped())
      return;
    ++Cases;
  }
  RecordProperty("descriptor_state_source_fixtures", Cases);
  EXPECT_GT(Cases, 40u);
}

TEST_P(X86SystemRegisterAccess, DescriptorStateUsesNeverCNativeBuiltins) {
  if (GetParam().TheArch != Arch::X64)
    GTEST_SKIP() << "NeverC targets x64";
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-descriptor-state-c",
                                                    Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (const auto &E : descriptorStateEncodings(Arch::X64)) {
    SCOPED_TRACE(E.Plan.LLVMName);
    SCOPED_TRACE(E.Plan.Segment);
    for (bool NoOpt : {false, true}) {
      auto Image = image(Arch::X64, GetParam().Format, E.Bytes);
      std::string High, LLVM, Native;
      sourceRoutes(Image, NoOpt, Entry + E.Offset, {}, &High, &LLVM, {}, {},
                   &Native);
      if (::testing::Test::HasFailure())
        return;
      if (llvm::Intrinsic::lookupIntrinsicID(E.Plan.LLVMName)) {
        EXPECT_NE(Native.find("@" + E.Plan.LLVMName + "("), std::string::npos)
            << Native;
        EXPECT_EQ(Native.find(" asm "), std::string::npos) << Native;
      }
      const auto NativeName =
          E.Plan.LLVMName +
          (E.Plan.Memory && !E.Plan.Address ? ".address" : "");
      for (const auto &Source : {High, LLVM}) {
        compileNativeC(Compiler, Directory, GetParam().Format, Source,
                       NativeName, Cases);
        if (::testing::Test::HasFailure())
          return;
      }
    }
  }
  EXPECT_EQ(Cases, descriptorStateEncodings(Arch::X64).size() * 8);
  RecordProperty("native_descriptor_state_c_compilations", Cases);
}

TEST(X86DescriptorStateSource,
     SharedShapesRejectLostWidthsAndForeignRegisters) {
  for (auto A : {Arch::X86, Arch::X64})
    for (const auto &E : descriptorStateEncodings(A)) {
      MedOp Op;
      Op.Opcode = NdOp::INTRINSIC;
      Op.NumInputs = E.Plan.OperandBytes ? 2 : 1;
      Op.Inputs[0].Kind = MedVar::Const;
      Op.Inputs[0].ConstVal = unsigned(E.Plan.Id);
      Op.Inputs[0].Size = 2;
      Op.Inputs[1].Kind = MedVar::Temp;
      Op.Inputs[1].Size = E.Plan.Memory ? 8 : E.Plan.OperandBytes;
      Op.Output.Kind = MedVar::Temp;
      Op.Output.Size = E.Plan.ResultBytes;
      Op.MemoryAddressSpace =
          E.Plan.Segment == "fs"   ? NdMemoryAddressSpace::X86FS
          : E.Plan.Segment == "gs" ? NdMemoryAddressSpace::X86GS
                                   : NdMemoryAddressSpace::Default;
      ASSERT_TRUE(x86DescriptorStateMedShapeIsValid(Op, A));
      if (Op.NumInputs == 2) {
        auto Invalid = Op;
        Invalid.Inputs[1].Size = 1;
        EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
        Invalid = Op;
        Invalid.Inputs[1].Kind = MedVar::Reg;
        Invalid.Inputs[1].TheArch = Arch::AArch64;
        EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
      } else {
        auto Invalid = Op;
        Invalid.Output.Size = 0;
        EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
      }
      if (Op.Output.Size) {
        auto Invalid = Op;
        Invalid.Output.Kind = MedVar::Reg;
        Invalid.Output.TheArch = Arch::AArch64;
        EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
        auto Flag = Op;
        Flag.Output.Kind = MedVar::Flag;
        Flag.Output.TheArch = A;
        EXPECT_EQ(x86DescriptorStateMedShapeIsValid(Flag, A), E.Plan.Verify);
        Flag.Output.TheArch = Arch::AArch64;
        EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Flag, A));
      }
      auto Invalid = Op;
      ++Invalid.NumInputs;
      EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
      Invalid = Op;
      Invalid.Inputs[0].Size = 8;
      EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
      Invalid = Op;
      Invalid.Inputs[0].ConstVal += UINT64_C(1) << 16;
      EXPECT_FALSE(x86DescriptorStateMedShapeIsValid(Invalid, A));
    }
}

TEST(X86DescriptorStateSource, VerifyResultsAgreeWithOriginalInstructions) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires native Linux x86-64 descriptor checks";
#endif
  const char *NeverC = std::getenv("NEVERD_TEST_NEVERC");
  for (bool Write : {false, true})
    for (bool Memory : {false, true})
      for (bool ValidSelector : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(Write);
          SCOPED_TRACE(Memory);
          SCOPED_TRACE(ValidSelector);
          SCOPED_TRACE(NoOpt);
          std::vector<uint8_t> Bytes = {0x31, 0xc0};
          // Linux's user CS is readable but not writable. A null selector
          // fails both checks. No privileged operation is executed here.
          if (ValidSelector)
            Bytes.insert(Bytes.end(), {0x8c, 0xc8}); // mov ax, cs
          if (Memory)
            Bytes.push_back(0x50); // push rax: independent m16 selector cell
          const auto Offset = Bytes.size();
          Bytes.insert(
              Bytes.end(),
              {0x0f, 0x00, uint8_t((Memory ? 0x24 : 0xe0) + (Write ? 8 : 0))});
          if (Memory)
            Bytes.push_back(0x24);                       // SIB [rsp]
          Bytes.insert(Bytes.end(), {0x0f, 0x94, 0xc0}); // setz al
          if (Memory)
            Bytes.insert(Bytes.end(), {0x48, 0x83, 0xc4, 8});
          Bytes.insert(Bytes.end(), {0x0f, 0xb6, 0xc0, 0xc3});
          auto Image = image(Arch::X64, BinaryFormat::ELF, Bytes);
          const uint64_t Expected = ValidSelector && !Write;
          compileRoutes(Image, NoOpt, Entry + Offset, {}, Expected, true);
          if (::testing::Test::HasFailure())
            return;
          if (NeverC && llvm::sys::fs::exists(NeverC)) {
            compileRoutes(Image, NoOpt, Entry + Offset, {}, Expected, true,
                          false, {}, {}, 0, false, NeverC);
            if (::testing::Test::HasFailure())
              return;
          }
        }
}

TEST(X86DescriptorStateSource, LegacyVerifyCallsKeepDeadResultsAndSegments) {
  unsigned Checks = 0;
  for (auto A : {Arch::X86, Arch::X64})
    for (bool Memory : {false, true})
      for (bool Dead : {false, true})
        for (auto Space :
             {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
              NdMemoryAddressSpace::X86GS}) {
          const auto P = x86DescriptorStateNative(Intrinsic::Verw, A, Memory,
                                                  Dead ? 0 : 1, Space);
          if (!P)
            continue;
          for (const auto *InputConstraint : {"r", "{bx}"}) {
            if (!P->Address && llvm::StringRef(InputConstraint) != "r")
              continue;
            SCOPED_TRACE(testing::Message()
                         << unsigned(A) << " " << Memory << " " << Dead << " "
                         << unsigned(Space) << " " << InputConstraint);
            llvm::LLVMContext Context;
            llvm::Module Module("legacy_descriptor", Context);
            llvm::IRBuilder<> B(Context);
            // Construct the historical spellings independently of the current
            // address carrier, including the old fixed-BX and generic forms.
            std::string Operand = Dead ? "$0" : "$1";
            if (Memory)
              Operand = "(" + Operand + ")";
            if (Space == NdMemoryAddressSpace::X86FS)
              Operand = "%fs:" + Operand;
            else if (Space == NdMemoryAddressSpace::X86GS)
              Operand = "%gs:" + Operand;
            std::string Text = "verw " + Operand;
            if (!Dead)
              Text += "\n\tsetz $0";
            const std::string Constraints = std::string(Dead ? "" : "=q,") +
                                            InputConstraint +
                                            ",~{flags},~{memory}";
            auto *OperandTy = B.getIntNTy(8 * P->OperandBytes);
            auto *FnTy = llvm::FunctionType::get(
                Dead ? B.getVoidTy() : B.getInt8Ty(), {OperandTy}, false);
            auto *Function = llvm::Function::Create(
                FnTy, llvm::Function::ExternalLinkage, "probe", Module);
            B.SetInsertPoint(
                llvm::BasicBlock::Create(Context, "entry", Function));
            auto *Call = B.CreateCall(
                llvm::InlineAsm::get(FnTy, Text, Constraints, true),
                {Function->getArg(0)});
            if (Dead)
              B.CreateRetVoid();
            else
              B.CreateRet(Call);
            ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
            const auto Code = renderX86DescriptorStateCall(
                A, BinaryFormat::ELF, *Call, Dead ? "" : "result", !Dead,
                {"input"});
            ASSERT_TRUE(Code);
            if (A == Arch::X64)
              EXPECT_NE(Code->Code.find(P->Builtin), std::string::npos)
                  << Code->Code;
            if (P->Address) {
              EXPECT_NE(Code->Code.find(Space == NdMemoryAddressSpace::X86FS
                                            ? "%%fs:"
                                            : "%%gs:"),
                        std::string::npos)
                  << Code->Code;
              if (A == Arch::X64)
                EXPECT_NE(Code->Code.find(", 64, " +
                                          std::to_string(P->Address->Prefix) +
                                          ")"),
                          std::string::npos)
                    << Code->Code;
            }
            if (Dead)
              EXPECT_TRUE(llvm::StringRef(Code->Code).starts_with("(void)"))
                  << Code->Code;
            ++Checks;
          }
        }
  EXPECT_EQ(Checks, 24u);
  RecordProperty("legacy_generic_and_fixed_bx_contracts", Checks);
}

TEST(X86DescriptorStateSource, NativeCallsRequireExactControlsTypesAndEffects) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.verr.mem.address"))
    GTEST_SKIP() << "requires the explicit descriptor-state address SDK";
  for (auto A : {Arch::X86, Arch::X64})
    for (const auto &E : descriptorStateEncodings(A)) {
      auto P = E.Plan;
      const auto ID = llvm::Intrinsic::lookupIntrinsicID(P.LLVMName);
      ASSERT_NE(ID, llvm::Intrinsic::not_intrinsic);
      SCOPED_TRACE(P.LLVMName);
      llvm::LLVMContext Context;
      llvm::Module Module("descriptor_state", Context);
      auto *Callee = llvm::Intrinsic::getOrInsertDeclaration(&Module, ID);
      auto *Function = llvm::Function::Create(Callee->getFunctionType(),
                                              llvm::Function::ExternalLinkage,
                                              "probe", Module);
      llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Function));
      std::vector<llvm::Value *> Inputs;
      for (auto &Arg : Function->args())
        Inputs.push_back(&Arg);
      if (P.Address) {
        Inputs[1] = B.getInt32(P.Address->Bits);
        Inputs[2] = B.getInt32(P.Address->Prefix);
      }
      auto *Call = B.CreateCall(Callee, Inputs);
      if (P.ResultBytes)
        B.CreateRet(Call);
      else
        B.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      const std::vector<std::string> Args(Inputs.size(), "input");
      auto Render = [&] {
        return renderX86DescriptorStateCall(A, BinaryFormat::ELF, *Call,
                                            "result", P.ResultBytes != 0, Args);
      };
      EXPECT_TRUE(Render());
      EXPECT_TRUE(renderX86DescriptorStateCall(A, BinaryFormat::ELF, *Call, "",
                                               false, Args));
      for (const auto Effects :
           {llvm::MemoryEffects::none(), llvm::MemoryEffects::readOnly(),
            llvm::MemoryEffects::writeOnly(),
            llvm::MemoryEffects::argMemOnly()}) {
        Call->setMemoryEffects(Effects);
        EXPECT_THROW((void)Render(), std::invalid_argument);
      }
      Call->setMemoryEffects(llvm::MemoryEffects::unknown());
      if (P.Address) {
        for (unsigned Bits : {0u, 8u, 128u}) {
          Call->setArgOperand(1, B.getInt32(Bits));
          EXPECT_THROW((void)Render(), std::invalid_argument);
        }
        Call->setArgOperand(1, Inputs[1]);
        Call->setArgOperand(2, B.getInt32(1));
        EXPECT_THROW((void)Render(), std::invalid_argument);
        Call->setArgOperand(2, &*Function->arg_begin());
        EXPECT_THROW((void)Render(), std::invalid_argument);
        Call->setArgOperand(2, Inputs[2]);
      }
      if (!Inputs.empty()) {
        Call->setArgOperand(0, B.getInt8(0));
        EXPECT_THROW((void)Render(), std::invalid_argument);
      }
    }
}

TEST(X86VirtualizationSource, SgxOriginalSiteCannotLoseItsTerminalContract) {
  for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
    llvm::LLVMContext Context;
    llvm::Module Module("sgx_original_site", Context);
    llvm::IRBuilder<> Builder(Context);
    auto *Pointer = llvm::PointerType::get(Context, Mutation == 8 ? 1 : 0);
    auto *Type = llvm::FunctionType::get(
        Builder.getVoidTy(), {Pointer, Builder.getInt64Ty()}, false);
    auto *Callee =
        llvm::Function::Create(Type, llvm::Function::ExternalLinkage,
                               "llvm.x86.enclu.transfer.at.context", Module);
    Callee->addFnAttr(llvm::Attribute::NoReturn);
    Callee->addFnAttr(llvm::Attribute::NoUnwind);
    Callee->addFnAttr(llvm::Attribute::Convergent);
    Callee->addFnAttr(llvm::Attribute::NoDuplicate);
    if (Mutation == 1)
      Callee->removeFnAttr(llvm::Attribute::NoReturn);
    if (Mutation == 2)
      Callee->removeFnAttr(llvm::Attribute::NoUnwind);
    if (Mutation == 3)
      Callee->removeFnAttr(llvm::Attribute::Convergent);
    if (Mutation == 4)
      Callee->removeFnAttr(llvm::Attribute::NoDuplicate);
    if (Mutation == 5)
      Callee->setMemoryEffects(llvm::MemoryEffects::readOnly());
    auto *Function = llvm::Function::Create(
        Type, llvm::Function::ExternalLinkage, "caller", Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    llvm::Value *Site = Mutation == 6
                            ? static_cast<llvm::Value *>(Function->getArg(1))
                            : Builder.getInt64(0xffff800012345678ULL);
    auto *Call = Builder.CreateCall(Callee, {Function->getArg(0), Site});
    Builder.CreateUnreachable();
    const auto Render = [&] {
      return renderX86VirtualizationNativeCall(
          Mutation == 7 ? Arch::X86 : Arch::X64, *Call, "", false,
          {"context", "0xffff800012345678ULL"});
    };
    if (Mutation) {
      EXPECT_THROW((void)Render(), std::invalid_argument) << Mutation;
    } else {
      auto Text = Render();
      ASSERT_TRUE(Text);
      EXPECT_NE(Text->find("__builtin_ia32_enclu_transfer_at_context"),
                std::string::npos);
      EXPECT_NE(Text->find("0xffff800012345678ULL"), std::string::npos);
    }
  }
}

TEST(X86SystemRegisterSource, NativeCallsRequireExactRegisterModeAndEffects) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.readcr"))
    GTEST_SKIP() << "requires the native control/debug register SDK";
  for (const auto A : {Arch::X86, Arch::X64})
    for (const bool Debug : {false, true})
      for (const bool Write : {false, true}) {
        const std::string Name =
            "llvm.x86." + std::string(Write ? "write" : "read") +
            (Debug ? "dr" : "cr") + (A == Arch::X86 ? "32" : "");
        SCOPED_TRACE(Name);
        llvm::LLVMContext Context;
        llvm::Module Module("system_register_contract", Context);
        auto *Callee = llvm::Intrinsic::getOrInsertDeclaration(
            &Module, llvm::Intrinsic::lookupIntrinsicID(Name));
        auto *Function = llvm::Function::Create(Callee->getFunctionType(),
                                                llvm::Function::ExternalLinkage,
                                                "system_register", Module);
        llvm::IRBuilder<> Builder(
            llvm::BasicBlock::Create(Context, "entry", Function));
        std::vector<llvm::Value *> Inputs = {Builder.getInt32(3)};
        if (Write)
          Inputs.push_back(Function->getArg(1));
        auto *Call = Builder.CreateCall(Callee, Inputs);
        if (Write)
          Builder.CreateRetVoid();
        else
          Builder.CreateRet(Call);
        ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
        const std::vector<std::string> Arguments(Inputs.size(), "input");
        auto Render = [&](Arch Target, bool Live = true,
                          const std::string &Result = "result") {
          return renderX86SystemRegisterCall(Target, BinaryFormat::ELF, *Call,
                                             Result, Live && !Write, Arguments);
        };
        for (unsigned Index = 0; Index <= 9; ++Index) {
          SCOPED_TRACE(Index);
          Call->setArgOperand(0, Builder.getInt32(Index));
          const bool Valid = Debug ? Index < 8
                                   : Index == 0 || Index == 2 || Index == 3 ||
                                         Index == 4 ||
                                         (Index == 8 && A == Arch::X64);
          if (Valid) {
            EXPECT_TRUE(Render(A));
            EXPECT_TRUE(Render(A, false, ""));
          } else
            EXPECT_THROW((void)Render(A), std::invalid_argument);
        }
        Call->setArgOperand(0, Builder.getInt32(UINT32_MAX));
        EXPECT_THROW((void)Render(A), std::invalid_argument);
        Call->setArgOperand(0, Function->getArg(0));
        EXPECT_THROW((void)Render(A), std::invalid_argument);
        Call->setArgOperand(0, Inputs[0]);
        EXPECT_THROW((void)Render(A == Arch::X86 ? Arch::X64 : Arch::X86),
                     std::invalid_argument);
        EXPECT_THROW((void)Render(Arch::AArch64), std::invalid_argument);
        for (const auto Effects :
             {llvm::MemoryEffects::none(), llvm::MemoryEffects::readOnly(),
              llvm::MemoryEffects::writeOnly(),
              llvm::MemoryEffects::argMemOnly(),
              llvm::MemoryEffects::inaccessibleMemOnly(),
              llvm::MemoryEffects::inaccessibleOrArgMemOnly()}) {
          Call->setMemoryEffects(Effects);
          EXPECT_THROW((void)Render(A), std::invalid_argument);
        }
        Call->setMemoryEffects(llvm::MemoryEffects::unknown());
        Call->setDoesNotReturn();
        EXPECT_THROW((void)Render(A), std::invalid_argument);
        Call->removeFnAttr(llvm::Attribute::NoReturn);
        Call->setCallingConv(llvm::CallingConv::Fast);
        EXPECT_THROW((void)Render(A), std::invalid_argument);
        Call->setCallingConv(llvm::CallingConv::C);
        if (!Write)
          EXPECT_THROW((void)Render(A, true, ""), std::invalid_argument);
        EXPECT_THROW((void)renderX86SystemRegisterCall(
                         A, BinaryFormat::ELF, *Call, "result", !Write, {}),
                     std::invalid_argument);
      }
}

TEST(X86VirtualizationSource, NeverCCompilesBothRoutesToNativeIntrinsics) {
  const char *Configured = std::getenv("NEVERD_TEST_NEVERC");
  if (!Configured || !llvm::sys::fs::exists(Configured))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  const std::string Compiler = Configured;
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-native-vmx-c", Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool NoOpt : {false, true})
      for (const auto &E : nativeVirtualizationEncodings()) {
        const auto C = x86VirtualizationContract(E.Id);
        for (const auto Space :
             {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
              NdMemoryAddressSpace::X86GS}) {
          const auto Plan = x86VirtualizationNative(
              E.Id, Arch::X64, Space, physicalAddressBytes(E, Arch::X64));
          if (!Plan)
            continue;
          SCOPED_TRACE(Plan->LLVMName);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(static_cast<unsigned>(Format));
          auto Bytes = E.Bytes;
          if (Space != NdMemoryAddressSpace::Default)
            Bytes.insert(Bytes.begin(), Plan->SegmentPrefix);
          size_t Offset;
          auto Image =
              image(Arch::X64, Format, function(Arch::X64, Bytes, Offset));
          std::string High, LLVM;
          sourceRoutes(Image, NoOpt, Entry + Offset, C.Mnemonic, &High, &LLVM);
          if (::testing::Test::HasFailure())
            return;
          for (const auto &Source : {High, LLVM}) {
            compileNativeC(Compiler, Directory, Format, Source, Plan->LLVMName,
                           Cases);
            if (::testing::Test::HasFailure())
              return;
          }
        }
      }
  RecordProperty("native_c_compilations", Cases);
}

namespace {
// Intel SDM 093 and APX revision 9: RAX is the data operand and RCX the
// register selector. In particular, URDMSR writes ModRM.r/m, not ModRM.reg.
const std::vector<SystemEncoding> MsrEncodings = {
    {{0xc4, 0xe7, 0x7b, 0xf6, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "rdmsr"},
    {{0xc4, 0xe7, 0x7a, 0xf6, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "wrmsrns"},
    {{0x62, 0xf7, 0x7f, 0x08, 0xf6, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "rdmsr"},
    {{0x62, 0xf7, 0x7e, 0x08, 0xf6, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "wrmsrns"},
    {{0xf2, 0x0f, 0x38, 0xf8, 0xc8}, Intrinsic::X86MsrAccess, "urdmsr"},
    {{0xf3, 0x0f, 0x38, 0xf8, 0xc8}, Intrinsic::X86MsrAccess, "uwrmsr"},
    {{0xc4, 0xe7, 0x7b, 0xf8, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "urdmsr"},
    {{0xc4, 0xe7, 0x7a, 0xf8, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "uwrmsr"},
    {{0x62, 0xf4, 0x7f, 0x08, 0xf8, 0xc8}, Intrinsic::X86MsrAccess, "urdmsr"},
    {{0x62, 0xf4, 0x7e, 0x08, 0xf8, 0xc8}, Intrinsic::X86MsrAccess, "uwrmsr"},
    {{0x62, 0xf7, 0x7f, 0x08, 0xf8, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "urdmsr"},
    {{0x62, 0xf7, 0x7e, 0x08, 0xf8, 0xc0, 0xff, 0xff, 0xff, 0xff},
     Intrinsic::X86MsrAccess,
     "uwrmsr"},
};

std::vector<uint8_t> msrFunction(const SystemEncoding &E, bool DeadResult,
                                 size_t &Offset) {
  std::vector<uint8_t> Bytes = {0x48, 0xb8, 0x88, 0x77, 0x66, 0x55,
                                0x44, 0x33, 0x22, 0x11, 0x48, 0xc7,
                                0xc1, 0xff, 0xff, 0xff, 0xff};
  Offset = Bytes.size();
  Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
  if (DeadResult)
    Bytes.insert(Bytes.end(), {0x31, 0xc0});
  Bytes.push_back(0xc3);
  return Bytes;
}
std::string msrFaultDriver(const BinaryImage &Image, const SystemEncoding &E,
                           bool Dead) {
  std::string Driver = faultDriver(Image);
  for (const auto Name : {"virtualization_test", "neverd_original"}) {
    const auto Declaration = "extern void " + std::string(Name);
    Driver.replace(Driver.find(Declaration), Declaration.size(),
                   "extern unsigned long long " + std::string(Name));
  }
  const std::string FunctionPointer = "void (*fn)(void)";
  Driver.replace(Driver.find(FunctionPointer), FunctionPointer.size(),
                 "unsigned long long (*fn)(void)");
  const std::string Main = "int main(void)";
  Driver.replace(Driver.find(Main), Main.size(),
                 "static int compare_faults(void)");
  Driver = "#define _GNU_SOURCE\n#include <stdint.h>\n#include <ucontext.h>\n" +
           Driver;
  llvm::raw_string_ostream OS(Driver);
  OS << "\nstatic const unsigned char instruction[] = {";
  for (auto Byte : E.Bytes)
    OS << unsigned(Byte) << ',';
  const bool Write = llvm::StringRef(E.Mnemonic).contains("wrmsr");
  OS << "};\nstatic const int writes_msr = " << Write << ";\n"
     << "static const int register_selector = " << (E.Bytes.size() <= 6)
     << ";\nstatic const uint64_t expected = "
     << (Dead    ? "0"
         : Write ? "UINT64_C(0x1122334455667788)"
                 : "UINT64_C(0xfedcba9876543210)")
     << ";\n";
  // The second observer supplies a controlled register completion after the
  // real fault comparison. It verifies data transport, not MSR accessibility.
  OS << R"C(
static volatile sig_atomic_t events;
static void complete(int signal, siginfo_t *info, void *context) {
  ucontext_t *uc = context;
  greg_t *g = uc->uc_mcontext.gregs;
  const unsigned char *ip = (const unsigned char *)(uintptr_t)g[REG_RIP];
  (void)signal; (void)info;
  for (unsigned i = 0; i < sizeof(instruction); ++i)
    if (ip[i] != instruction[i]) _exit(21);
  if (register_selector && (uint64_t)g[REG_RCX] != UINT64_MAX) _exit(22);
  if (writes_msr) {
    if ((uint64_t)g[REG_RAX] != UINT64_C(0x1122334455667788)) _exit(23);
  } else {
    g[REG_RAX] = (greg_t)UINT64_C(0xfedcba9876543210);
  }
  g[REG_RIP] += sizeof(instruction);
  ++events;
}
int main(void) {
  if (compare_faults()) return 10;
  struct sigaction action = {0};
  action.sa_sigaction = complete;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGILL, &action, 0) || sigaction(SIGSEGV, &action, 0)) return 11;
  events = 0;
  if (neverd_original() != expected || events != 1) return 12;
  events = 0;
  if (virtualization_test() != expected || events != 1) return 13;
  return 0;
}
)C";
  return Driver;
}
} // namespace

TEST(X86MsrAccessSource, EveryEncodingRetainsItsNativeOperandsAndEffects) {
  for (const auto &E : MsrEncodings)
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (bool Dead : {false, true}) {
          SCOPED_TRACE(E.Mnemonic);
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(Dead);
          size_t Offset;
          auto Image = image(Arch::X64, Format, msrFunction(E, Dead, Offset));
          std::string High, LLVM;
          std::vector<uint8_t> Object;
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, &High, &LLVM,
                       {}, {}, nullptr, &Object, Dead ? 0 : 8);
          for (const auto *Source : {&High, &LLVM}) {
            EXPECT_NE(Source->find("__asm__ volatile"), std::string::npos);
            EXPECT_NE(Source->find("\"memory\""), std::string::npos);
          }
          EXPECT_NE(std::search(Object.begin(), Object.end(), E.Bytes.begin(),
                                E.Bytes.end()),
                    Object.end());
          if (::testing::Test::HasFailure())
            return;
        }
}

TEST(X86MsrAccessSource, FaultsAndRegisterTransportMatchAcrossEveryRoute) {
  // CPL3 forbids the privileged forms. USER_MSR selectors exceed 0x3fff, so
  // these probes also fail on hosts that enable USER_MSR. No MSR is changed.
  for (const auto &E : MsrEncodings)
    for (bool NoOpt : {false, true})
      for (bool Dead : {false, true}) {
        SCOPED_TRACE(E.Mnemonic);
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(Dead);
        size_t Offset;
        auto Image =
            image(Arch::X64, BinaryFormat::ELF, msrFunction(E, Dead, Offset));
        compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                      false, false, msrFaultDriver(Image, E, Dead), E.Bytes,
                      Dead ? 0 : 8);
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86MsrAccessSource, MalformedLLVMAssemblyCannotBypassTheContract) {
  for (unsigned K = 0; K < static_cast<unsigned>(X86MsrAccessKind::Count); ++K)
    for (unsigned Mutation = 0; Mutation < 12; ++Mutation) {
      SCOPED_TRACE(K);
      SCOPED_TRACE(Mutation);
      const auto Kind = static_cast<X86MsrAccessKind>(K);
      const bool Write = x86MsrAccessIsWrite(Kind);
      const bool Immediate = x86MsrAccessHasImmediateSelector(Kind);
      if ((Mutation == 8 && !Immediate) || (Mutation == 10 && Write))
        continue;
      const auto P = x86MsrAccessAsm(Kind, Arch::X64);
      ASSERT_TRUE(P);
      llvm::LLVMContext Context;
      llvm::Module Module("msr-contract", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(Context);
      std::vector<llvm::Type *> Types;
      for (const auto Width : P->InputBytes)
        Types.push_back(B.getIntNTy(8 * Width));
      if (Mutation == 4)
        Types[0] = B.getInt16Ty();
      llvm::Type *Return = Write ? B.getVoidTy() : B.getInt64Ty();
      if (Mutation == 10)
        Return = B.getInt32Ty();
      auto *Signature = llvm::FunctionType::get(Return, Types, false);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, "effect", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
      std::vector<llvm::Value *> Values;
      for (unsigned I = 0; I < Types.size(); ++I)
        Values.push_back(I == 0 && Immediate && Mutation != 8
                             ? llvm::ConstantInt::getAllOnesValue(Types[I])
                             : static_cast<llvm::Value *>(Function->getArg(I)));
      std::string Constraints = P->Constraints;
      if (Mutation == 1)
        Constraints.erase(Constraints.find(",~{memory}"));
      if (Mutation == 11)
        Constraints.replace(Constraints.find("{ax}"), 4, "{dx}");
      auto *Asm = llvm::InlineAsm::get(
          Signature, P->Text + (Mutation == 3 ? "\n\tnop" : ""), Constraints,
          Mutation != 2, false,
          Mutation == 6 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
      auto *Call = B.CreateCall(Asm, Values);
      if (Mutation == 5)
        Call->setOnlyReadsMemory();
      if (Mutation == 7)
        Call->setOnlyWritesMemory();
      if (Write)
        B.CreateRetVoid();
      else
        B.CreateRet(Call);
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Mutation == 9 ? Arch::X86 : Arch::X64;
      Options.EmitIncludes = false;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      if (Mutation == 0)
        EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Text;
      else
        EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                     std::invalid_argument);
    }
}

TEST(X86MsrAccessSource, RegisterFormsAcceptRecoveredFunctionArguments) {
  for (const auto &E : MsrEncodings) {
    if (E.Bytes.size() > 6)
      continue;
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(E.Mnemonic);
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        // (selector, data): System V uses RDI/RSI, Win64 uses RCX/RDX.
        std::vector<uint8_t> Bytes =
            Format == BinaryFormat::COFF
                ? std::vector<uint8_t>{0x48, 0x89, 0xd0}
                : std::vector<uint8_t>{0x48, 0x89, 0xf0, 0x48, 0x89, 0xf9};
        const auto Offset = Bytes.size();
        Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
        Bytes.push_back(0xc3);
        auto Image = image(Arch::X64, Format, std::move(Bytes));
        if (Format == BinaryFormat::ELF)
          compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                        false, false, {}, E.Bytes);
        else
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic);
        if (::testing::Test::HasFailure())
          return;
      }
  }
}

namespace {
std::vector<uint8_t> nativeSystemFunction(Arch A, const SystemEncoding &E,
                                          size_t &Offset) {
  auto Bytes = function(A, E.Bytes, Offset);
  if (A == Arch::X64) {
    // RSI/RDI are implicit inputs to LKGS/MSRLIST. They are not Win64
    // parameters, so initialize them rather than qualifying an unknown-state
    // trap that an optimizer can remove together with the tested instruction.
    const std::vector<uint8_t> Inputs = {
        0x48, 0xbe, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
        0x48, 0xbf, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    Bytes.insert(Bytes.begin() + Offset, Inputs.begin(), Inputs.end());
    Offset += Inputs.size();
  }
  return Bytes;
}

std::string nativeSystemName(const SystemEncoding &E, Arch A) {
  switch (E.Id) {
  case Intrinsic::Clac:
    return "llvm.x86.clac";
  case Intrinsic::Stac:
    return "llvm.x86.stac";
  case Intrinsic::Xend:
    return "llvm.x86.xend";
  case Intrinsic::Clzero:
    return E.Bytes.front() == 0x64 || E.Bytes.front() == 0x65
               ? ""
               : "llvm.x86.clzero";
  case Intrinsic::X86LoadAccessRights:
  case Intrinsic::X86LoadAccessRightsMemory:
  case Intrinsic::X86LoadSegmentLimit:
  case Intrinsic::X86LoadSegmentLimitMemory: {
    const bool Segmented = E.Bytes.front() == 0x64 || E.Bytes.front() == 0x65;
    const bool Memory = E.Id == Intrinsic::X86LoadAccessRightsMemory ||
                        E.Id == Intrinsic::X86LoadSegmentLimitMemory;
    const auto Prefix = E.Bytes[Segmented ? 1 : 0];
    const unsigned Width = Prefix == 0x66 ? 16 : Prefix == 0x48 ? 64 : 32;
    return "llvm.x86." + std::string(E.Mnemonic) + (Memory ? ".mem" : ".reg") +
           std::to_string(Width) +
           (Segmented ? A == Arch::X86 ? ".address32" : ".address" : "");
  }
  case Intrinsic::X86ClearTaskSwitched:
    return "llvm.x86.clts";
  case Intrinsic::X86WriteMsrNonSerializing:
    return "llvm.x86.wrmsrns";
  case Intrinsic::X86ReadMsrList:
    return "llvm.x86.rdmsrlist";
  case Intrinsic::X86WriteMsrList:
    return "llvm.x86.wrmsrlist";
  case Intrinsic::X86LoadKernelGs:
    return "llvm.x86.lkgs.reg";
  case Intrinsic::X86LoadKernelGsMemory:
    if (E.Bytes.front() == 0x64 || E.Bytes.front() == 0x65)
      return "llvm.x86.lkgs.address";
    return "llvm.x86.lkgs.mem";
  case Intrinsic::X86InvalidateBroadcast:
    return A == Arch::X86            ? "llvm.x86.invlpgb32"
           : E.Bytes.front() == 0x67 ? "llvm.x86.invlpgb.addr32"
                                     : "llvm.x86.invlpgb";
  case Intrinsic::X86TlbSync:
    return A == Arch::X86 ? "llvm.x86.tlbsync.control32"
                          : "llvm.x86.tlbsync.control64";
  default:
    return {};
  }
}
} // namespace

TEST(X86SystemStateSource, X64ShadowStackOperandsAndFlagsSurviveBothCRoutes) {
  for (const SystemEncoding &E : std::vector<SystemEncoding>{
           {{0xf3, 0x49, 0x0f, 0xae, 0xe9}, Intrinsic::CetIncSsp, "incsspq"},
           {{0xf3, 0x41, 0x0f, 0xae, 0xe9}, Intrinsic::CetIncSsp, "incsspd"},
           {{0xf3, 0x0f, 0xae, 0x37}, Intrinsic::CetClrssbsy, "clrssbsy"},
           {{0x65, 0xf3, 0x0f, 0xae, 0x37}, Intrinsic::CetClrssbsy, "clrssbsy"},
           {{0xf3, 0x0f, 0x01, 0xe8}, Intrinsic::CetSetssbsy, "setssbsy"},
           {{0xf3, 0x0f, 0x01, 0x2f}, Intrinsic::CetRstorssp, "rstorssp"},
           {{0x65, 0xf3, 0x0f, 0x01, 0x2f}, Intrinsic::CetRstorssp, "rstorssp"},
           {{0xf3, 0x0f, 0x01, 0xea},
            Intrinsic::CetSaveprevssp,
            "saveprevssp"}}) {
    SCOPED_TRACE(testing::PrintToString(E.Bytes));
    size_t Offset;
    auto Image = image(Arch::X64, BinaryFormat::ELF,
                       function(Arch::X64, E.Bytes, Offset));
    ASSERT_NO_FATAL_FAILURE(
        compileRoutes(Image, false, Entry + Offset, E.Mnemonic));
  }
}

TEST(X86SystemStateSource,
     GenericX64CUsesFunctionTargetForNativeShadowBuiltins) {
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified x64 compiler";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-cet-native-c", Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  struct Form {
    std::vector<uint8_t> Bytes;
    const char *Mnemonic, *Intrinsic;
  };
  unsigned Cases = 0;
  for (const auto &F : std::vector<Form>{
           {{0xf3, 0x48, 0x0f, 0xae, 0xe8}, "incsspq", "llvm.x86.incsspq"},
           {{0xf3, 0x0f, 1, 0x2f}, "rstorssp", "llvm.x86.rstorssp.cf"},
           {{0xf3, 0x0f, 1, 0xea}, "saveprevssp", "llvm.x86.saveprevssp.cf"},
           {{0xf3, 0x0f, 1, 0xe8}, "setssbsy", "llvm.x86.setssbsy"},
           {{0xf3, 0x0f, 0xae, 0x37}, "clrssbsy", "llvm.x86.clrssbsy.cf"}}) {
    SCOPED_TRACE(F.Mnemonic);
    size_t Offset;
    auto Image = image(Arch::X64, BinaryFormat::ELF,
                       function(Arch::X64, F.Bytes, Offset));
    std::string High, LLVM;
    ASSERT_NO_FATAL_FAILURE(
        sourceRoutes(Image, false, Entry + Offset, F.Mnemonic, &High, &LLVM));
    for (const auto &Source : {High, LLVM})
      ASSERT_NO_FATAL_FAILURE(
          compileNativeC(Compiler, Directory, BinaryFormat::ELF, Source,
                         F.Intrinsic, Cases, std::nullopt, true));
  }
  EXPECT_EQ(Cases, 20u);
  RecordProperty("native_c_modules", Cases);
}

TEST(X86SystemStateSource, QualifiedSdkUsesNativeSystemCalls) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.invlpgb.addr32"))
    GTEST_SKIP() << "requires the qualified native system SDK";
  unsigned Cases = 0;
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const bool NoOpt : {false, true})
        for (const auto &E : systemEncodings(A)) {
          const auto Name = nativeSystemName(E, A);
          if (Name.empty())
            continue;
          SCOPED_TRACE(Name);
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          size_t Offset;
          auto Image = image(A, Format, nativeSystemFunction(A, E, Offset));
          std::string IR;
          std::vector<uint8_t> Object;
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, nullptr,
                       nullptr, {}, {}, &IR, &Object);
          if (::testing::Test::HasFailure())
            return;
          EXPECT_NE(IR.find("@" + Name + "("), std::string::npos) << IR;
          EXPECT_EQ(IR.find(" asm "), std::string::npos) << IR;
          ++Cases;
        }
  EXPECT_EQ(Cases, 312u);
  RecordProperty("native_system_modules", Cases);
}

TEST(X86SystemStateSource, SmapPreservesMemoryAccessOrderAcrossBothControls) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.invlpgb.addr32"))
    GTEST_SKIP() << "requires the qualified native system SDK";
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const bool NoOpt : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        std::vector<uint8_t> Bytes;
        if (A == Arch::X86)
          Bytes = {0x8b, 0x4c, 0x24, 0x04}; // mov ecx, [esp+4]
        else if (Format != BinaryFormat::COFF)
          Bytes = {0x48, 0x89, 0xf9};            // mov rcx, rdi
        Bytes.insert(Bytes.end(), {0x8b, 0x11}); // mov edx, [rcx/ecx]
        const auto Offset = Bytes.size();
        Bytes.insert(Bytes.end(), {0x0f, 0x01, 0xcb, // stac
                                   0x8b, 0x01,       // mov eax, [rcx/ecx]
                                   0x89, 0x11,       // mov [rcx/ecx], edx
                                   0x0f, 0x01, 0xca, // clac
                                   0x33, 0x01,       // xor eax, [rcx/ecx]
                                   0xc3});
        auto Image = image(A, Format, std::move(Bytes));
        std::string High, LLVM, IR;
        std::vector<uint8_t> Object;
        sourceRoutes(Image, NoOpt, Entry + Offset, "stac", &High, &LLVM, {}, {},
                     &IR, &Object);
        if (::testing::Test::HasFailure())
          return;
        const auto Before = IR.find("load i32");
        const auto Open = IR.find("call void @llvm.x86.stac()");
        const auto During = IR.find("load i32", Before + 1);
        // The store writes back the word the first load read.  In a Windows
        // image that probes the page, and stays a write no compiler removes.
        const auto Store = IR.find(
            Format == BinaryFormat::COFF ? "store volatile i32" : "store i32");
        const auto Close = IR.find("call void @llvm.x86.clac()");
        const auto After = IR.find("load i32", During + 1);
        ASSERT_NE(After, std::string::npos) << IR;
        ASSERT_NE(Store, std::string::npos) << IR;
        EXPECT_LT(Before, Open) << IR;
        EXPECT_LT(Open, During) << IR;
        EXPECT_LT(During, Store) << IR;
        EXPECT_LT(Store, Close) << IR;
        EXPECT_LT(Close, After) << IR;
        for (const auto &Source : {High, LLVM}) {
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          EXPECT_NE(Source.find("clac"), std::string::npos) << Source;
        }
        for (const uint8_t Last : {0xcau, 0xcbu}) {
          const std::vector<uint8_t> Instruction = {0x0f, 0x01, Last};
          EXPECT_NE(std::search(Object.begin(), Object.end(),
                                Instruction.begin(), Instruction.end()),
                    Object.end());
        }
        // Compile both emitted routes at O0/O2 without executing privileged
        // controls on the host. The native SDK object is checked above.
        if (Format == BinaryFormat::ELF)
          compileRoutes(Image, NoOpt, Entry + Offset, "stac");
        if (::testing::Test::HasFailure())
          return;
      }
}

void checkTransactionMemory(bool Abort) {
  const char *Mnemonic = Abort ? "xabort" : "xend";
  const char *Native =
      Abort ? "call void @llvm.x86.xabort(i8" : "call void @llvm.x86.xend()";
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const bool NoOpt : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        std::vector<uint8_t> Bytes;
        if (A == Arch::X86)
          Bytes = {0x8b, 0x4c, 0x24, 0x04}; // mov ecx, [esp+4]
        else if (Format != BinaryFormat::COFF)
          Bytes = {0x48, 0x89, 0xf9}; // mov rcx, rdi
        Bytes.insert(Bytes.end(), {0xc7, 0x01, 7, 0, 0, 0});
        const auto Offset = Bytes.size();
        const std::vector<uint8_t> Instruction =
            Abort ? std::vector<uint8_t>{0xc6, 0xf8, 0x80}
                  : std::vector<uint8_t>{0x0f, 0x01, 0xd5};
        Bytes.insert(Bytes.end(), Instruction.begin(), Instruction.end());
        Bytes.insert(Bytes.end(), {0x8b, 0x01, 0xc3}); // mov eax, [rcx]; ret
        auto Image = image(A, Format, std::move(Bytes));
        std::string IR;
        sourceRoutes(Image, NoOpt, Entry + Offset, Mnemonic, nullptr, nullptr,
                     {}, {}, &IR);
        if (::testing::Test::HasFailure())
          return;
        const auto Store = IR.find("store i32 7,");
        const auto Boundary = IR.find(Native);
        ASSERT_NE(Boundary, std::string::npos) << IR;
        const auto Load = IR.find("load i32", Boundary);
        ASSERT_NE(Load, std::string::npos) << IR;
        EXPECT_LT(Store, Boundary) << IR;
        EXPECT_LT(Boundary, Load) << IR;
        if (Abort || Format == BinaryFormat::ELF)
          compileRoutes(Image, NoOpt, Entry + Offset, Mnemonic, std::nullopt,
                        false, false, {}, Instruction, 4, Abort);
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86SystemStateSource, TransactionCommitRetainsSurroundingMemory) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.invlpgb.addr32"))
    GTEST_SKIP() << "requires the qualified native system SDK";
  checkTransactionMemory(false);
}

TEST(X86SystemStateSource, TransactionAbortRetainsSurroundingMemory) {
  checkTransactionMemory(true);
}

TEST(X86SystemStateSource, TransactionAbortUsesNativeByteAcrossEveryRoute) {
  const char *NeverC = std::getenv("NEVERD_TEST_NEVERC");
  unsigned Cases = 0, NeverCCases = 0;
  for (Arch A : {Arch::X86, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (uint8_t Code : {0, 127, 128, 255}) {
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(Code);
          std::vector<uint8_t> Bytes{0xc6, 0xf8, Code};
          // A dword memory result fixes the observable return width. A bare
          // constant can legitimately be inferred as a full-register value.
          if (A == Arch::X86)
            Bytes.insert(Bytes.end(), {0x8b, 0x44, 0x24, 0x04, 0x8b, 0x00});
          else
            Bytes.insert(
                Bytes.end(),
                {0x8b, static_cast<uint8_t>(
                           Format == BinaryFormat::COFF ? 0x01 : 0x07)});
          Bytes.push_back(0xc3);
          auto Image = image(A, Format, std::move(Bytes));
          std::string High, C, IR;
          sourceRoutes(Image, NoOpt, Entry, "xabort", &High, &C, {}, {}, &IR);
          if (::testing::Test::HasFailure())
            return;
          EXPECT_NE(IR.find("call void @llvm.x86.xabort(i8"), std::string::npos)
              << IR;
          EXPECT_EQ(IR.find("asm sideeffect"), std::string::npos) << IR;
          for (const auto &Source : {High, C}) {
            EXPECT_NE(Source.find("_xabort("), std::string::npos) << Source;
            EXPECT_EQ(Source.find("__asm__"), std::string::npos) << Source;
          }
          const std::vector<uint8_t> Instruction{0xc6, 0xf8, Code};
          compileRoutes(Image, NoOpt, Entry, "xabort", std::nullopt, false,
                        false, {}, Instruction, 4, true);
          if (::testing::Test::HasFailure())
            return;
          ++Cases;
          if (A == Arch::X64 && NeverC && llvm::sys::fs::exists(NeverC)) {
            compileRoutes(Image, NoOpt, Entry, "xabort", std::nullopt, false,
                          false, {}, Instruction, 4, true, NeverC);
            if (::testing::Test::HasFailure())
              return;
            ++NeverCCases;
          }
        }
  EXPECT_EQ(Cases, 48u);
  RecordProperty("transaction_abort_fixtures", Cases);
  RecordProperty("transaction_abort_neverc_fixtures", NeverCCases);
}

TEST(X86SystemStateSource, TransactionAbortRequiresConstantTypedEffects) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
      SCOPED_TRACE(Mutation);
      MedOp Op;
      Op.Opcode = NdOp::INTRINSIC;
      Op.NumInputs = 2;
      Op.Inputs[0] =
          MedVar::makeConst(static_cast<uint16_t>(Intrinsic::Xabort), 2);
      Op.Inputs[1] = MedVar::makeConst(128, 1);
      auto Call =
          HighExpr::makeCall("xabort", 0, {HighExpr::makeConst(128, 1)});
      Call->IntrinsicId = Intrinsic::Xabort;
      Call->Type = NdType::makeVoid();
      switch (Mutation) {
      case 1:
        Op.NumInputs = 1;
        Call->Operands.clear();
        break;
      case 2:
        Op.Inputs[1] = MedVar::makeUnspecified(1, A);
        Call->Operands[0]->Kind = ExprKind::Var;
        break;
      case 3:
        Op.Inputs[1].Size = 4;
        Call->Operands[0]->Type = NdType::makeInt(4, false);
        break;
      case 4:
        Op.Inputs[1].ConstVal = 256;
        Call->Operands[0]->ConstVal = 256;
        break;
      case 5:
        Op.Output.Size = 1;
        Call->Type = NdType::makeInt(1, false);
        break;
      case 6:
        Op.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
        Call->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
        break;
      case 7:
        Op.MemoryOrdering = NdMemoryOrdering::Acquire;
        Call->MemoryOrdering = NdMemoryOrdering::Acquire;
        break;
      }
      EXPECT_EQ(x86SystemStateShapeIsValid(Intrinsic::Xabort,
                                           x86SystemStateMedShape(Op, A)),
                Mutation == 0);
      bool HasIntrinsics = false;
      const std::vector<std::string> Arguments(Call->Operands.size(), "128");
      if (Mutation)
        EXPECT_THROW(renderX86SystemStateExpression(A, *Call, Arguments, false,
                                                    HasIntrinsics),
                     std::invalid_argument);
      else {
        EXPECT_EQ(renderX86SystemStateExpression(A, *Call, Arguments, false,
                                                 HasIntrinsics),
                  "_xabort(128)");
        EXPECT_TRUE(HasIntrinsics);
      }
    }
    for (bool LegacyAssembly : {false, true}) {
      SCOPED_TRACE(LegacyAssembly);
      llvm::LLVMContext Context;
      llvm::Module Module("transaction-abort", Context);
      llvm::IRBuilder<> Builder(Context);
      auto *Signature = llvm::FunctionType::get(Builder.getVoidTy(),
                                                {Builder.getInt8Ty()}, false);
      auto *Function =
          llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage,
                                 "transaction_abort", Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Function));
      llvm::CallInst *Call;
      if (LegacyAssembly) {
        auto *Assembly =
            llvm::InlineAsm::get(Signature, "xabort $0", "i,~{memory}", true);
        Call = Builder.CreateCall(Assembly, {Builder.getInt8(128)});
      } else {
        auto *Callee = llvm::Intrinsic::getOrInsertDeclaration(
            &Module, llvm::Intrinsic::lookupIntrinsicID("llvm.x86.xabort"));
        Call = Builder.CreateCall(Callee, {Builder.getInt8(128)});
      }
      Builder.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      const std::vector<std::string> Arguments{"128"};
      auto Render = [&]() {
        return LegacyAssembly
                   ? renderX86SystemStateCall(A, *Call, "", false, Arguments)
                   : renderX86SystemStateNativeCall(A, *Call, "", false,
                                                    Arguments);
      };
      EXPECT_EQ(Render(), "_xabort(128);\n");
      CEmitterOptions Options;
      Options.TheArch = A;
      Options.Format = BinaryFormat::ELF;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options));
      EXPECT_NE(Source.find("#include <immintrin.h>"), std::string::npos)
          << Source;
      EXPECT_NE(Source.find("_xabort(128)"), std::string::npos) << Source;
      EXPECT_NE(Source.find("target(\"rtm\")"), std::string::npos) << Source;
      Call->setArgOperand(0, Function->getArg(0));
      EXPECT_THROW(Render(), std::invalid_argument);
      Call->setArgOperand(0, Builder.getInt8(128));
      for (const auto Effects :
           {llvm::MemoryEffects::none(), llvm::MemoryEffects::readOnly(),
            llvm::MemoryEffects::writeOnly(), llvm::MemoryEffects::argMemOnly(),
            llvm::MemoryEffects::inaccessibleMemOnly(),
            llvm::MemoryEffects::inaccessibleOrArgMemOnly()}) {
        Call->setMemoryEffects(Effects);
        EXPECT_THROW(Render(), std::invalid_argument);
      }
      Call->setMemoryEffects(llvm::MemoryEffects::unknown());
      Call->addFnAttr(llvm::Attribute::Speculatable);
      EXPECT_THROW(Render(), std::invalid_argument);
      Call->removeFnAttr(llvm::Attribute::Speculatable);
      Call->setDoesNotReturn();
      EXPECT_THROW(Render(), std::invalid_argument);
    }
  }
}

TEST(X86SystemStateSource, TransactionQueryRetainsFlagsAcrossNativeAndCRoutes) {
  const char *NeverC = std::getenv("NEVERD_TEST_NEVERC");
  for (Arch A : {Arch::X86, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        // Seed OF/SF/PF/AF with signed overflow and CF with STC. Capture
        // XTEST's six arithmetic flags through LAHF/SETO, then return them.
        auto Image =
            image(A, Format,
                  {0xb8, 0xff, 0xff, 0xff, 0x7f, 0x83, 0xc0, 1,    0xf9, 0x0f,
                   0x01, 0xd6, 0x9f, 0x0f, 0x90, 0xc2, 0x0f, 0xb6, 0xc4, 0x0f,
                   0xb6, 0xd2, 0xc1, 0xe2, 8,    0x09, 0xd0, 0xc3});
        const std::vector<uint8_t> Instruction{0x0f, 0x01, 0xd6};
        compileRoutes(Image, NoOpt, Entry + 9, "xtest", std::nullopt, false,
                      false, {}, Instruction, 4, true);
        if (::testing::Test::HasFailure())
          return;
        if (A == Arch::X64 && NeverC && llvm::sys::fs::exists(NeverC)) {
          compileRoutes(Image, NoOpt, Entry + 9, "xtest", std::nullopt, false,
                        false, {}, Instruction, 4, true, NeverC);
          if (::testing::Test::HasFailure())
            return;
        }
      }
}

TEST(X86SystemStateSource, CacheZeroKeepsMemoryEffectsAndTheImplicitAddress) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const bool NoOpt : {false, true}) {
        std::vector<uint8_t> Bytes;
        if (A == Arch::X86)
          Bytes = {0x8b, 0x4c, 0x24, 0x04}; // mov ecx, [esp+4]
        else if (Format != BinaryFormat::COFF)
          Bytes = {0x48, 0x89, 0xf9}; // mov rcx, rdi
        if (A == Arch::X64)
          Bytes.push_back(0x48);
        Bytes.insert(Bytes.end(), {0x89, 0xc8, // mov rax/eax, rcx/ecx
                                   0xc7, 0x01, 7, 0, 0, 0});
        const auto Offset = Bytes.size();
        Bytes.insert(Bytes.end(), {0x0f, 0x01, 0xfc, // clzero
                                   0x8b, 0x01, 0xc3});
        auto Image = image(A, Format, std::move(Bytes));
        std::string High, LLVM, IR;
        sourceRoutes(Image, NoOpt, Entry + Offset, "clzero", &High, &LLVM, {},
                     {}, &IR);
        if (::testing::Test::HasFailure())
          return;
        const auto Store = IR.find("store i32 7,");
        // Older SDKs may know the stock intrinsic without the native system
        // contract capability. Either checked representation must stay ordered.
        auto Clear = IR.find("call void @llvm.x86.clzero(ptr ");
        if (Clear == std::string::npos)
          Clear = IR.find("call void asm sideeffect \"clzero\", "
                          "\"{ax},~{memory}\"(ptr ");
        const auto Load = IR.find("load i32");
        ASSERT_NE(Clear, std::string::npos) << IR;
        ASSERT_NE(Load, std::string::npos) << IR;
        EXPECT_LT(Store, Clear) << IR;
        EXPECT_LT(Clear, Load) << IR;
        for (const auto &Source : {High, LLVM}) {
          EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
          EXPECT_EQ(Source.find("memset("), std::string::npos) << Source;
        }
        if (Format == BinaryFormat::ELF)
          compileRoutes(Image, NoOpt, Entry + Offset, "clzero");
        if (::testing::Test::HasFailure())
          return;
      }
}

namespace {
std::string cacheZeroDriver(const BinaryImage &Image, bool Address32,
                            bool Dead) {
  auto Driver = faultDriver(Image);
  for (const auto Name : {"virtualization_test", "neverd_original"}) {
    const auto Declaration = "extern void " + std::string(Name);
    Driver.replace(Driver.find(Declaration), Declaration.size(),
                   "extern unsigned long long " + std::string(Name));
  }
  const std::string Pointer = "void (*fn)(void)";
  Driver.replace(Driver.find(Pointer), Pointer.size(),
                 "unsigned long long (*fn)(void)");
  const std::string Main = "int main(void)";
  Driver.replace(Driver.find(Main), Main.size(),
                 "static int compare_faults(void)");
  Driver = "#define _GNU_SOURCE\n#include <stdint.h>\n#include <ucontext.h>\n" +
           Driver;
  llvm::raw_string_ostream OS(Driver);
  OS << "\nstatic const uint64_t mask = "
     << (Address32 ? "UINT64_C(0xffffffff)" : "UINT64_MAX") << ";\n"
     << "static const uint64_t expected = "
     << (Dead ? "0" : "UINT64_C(0x11223344ffffedab)") << ";\n";
  // First compare real faults. The controlled completion below checks the
  // instruction's actual RAX input and preserved return value; it does not
  // stand in for native cache-line writes on a host without CLZERO support.
  OS << R"C(
static volatile sig_atomic_t events;
static void complete(int signal, siginfo_t *info, void *context) {
  ucontext_t *uc = context;
  greg_t *g = uc->uc_mcontext.gregs;
  const unsigned char *ip = (const unsigned char *)(uintptr_t)g[REG_RIP];
  unsigned prefix = 0;
  (void)signal; (void)info;
  while (prefix < 2 && (ip[prefix] == 0x64 || ip[prefix] == 0x65 ||
                        ip[prefix] == 0x67)) ++prefix;
  if (ip[prefix] != 0x0f || ip[prefix + 1] != 0x01 ||
      ip[prefix + 2] != 0xfc) _exit(21);
  if (((uint64_t)g[REG_RAX] & mask) != (UINT64_C(0x11223344ffffedab) & mask))
    _exit(22);
  g[REG_RIP] += prefix + 3;
  ++events;
}
int main(void) {
  if (compare_faults()) return 10;
  struct sigaction action = {0};
  action.sa_sigaction = complete;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGILL, &action, 0) || sigaction(SIGSEGV, &action, 0) ||
      sigaction(SIGBUS, &action, 0)) return 11;
  events = 0;
  if (neverd_original() != expected || events != 1) return 12;
  events = 0;
  if (virtualization_test() != expected || events != 1) return 13;
  return 0;
}
)C";
  return Driver;
}
} // namespace

TEST(X86SystemStateSource, CacheZeroFaultsAndAddressTransportMatchRawBytes) {
  for (const auto &E : cacheZeroEncodings())
    for (const bool NoOpt : {false, true})
      for (const bool Dead : {false, true}) {
        std::vector<uint8_t> Bytes = {0x48, 0xb8, 0xab, 0xed, 0xff,
                                      0xff, 0x44, 0x33, 0x22, 0x11};
        const auto Offset = Bytes.size();
        Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
        if (Dead)
          Bytes.insert(Bytes.end(), {0x31, 0xc0});
        Bytes.push_back(0xc3);
        auto Image = image(Arch::X64, BinaryFormat::ELF, std::move(Bytes));
        const bool Address32 =
            std::find(E.Bytes.begin(), E.Bytes.end(), 0x67) != E.Bytes.end();
        compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                      false, false, cacheZeroDriver(Image, Address32, Dead),
                      {0x0f, 0x01, 0xfc}, 8);
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86SystemStateSource,
     StockSystemBuiltinsCompileWithoutCallerFeatureFlags) {
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-rtm-native-c", Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (const bool Zero : {false, true})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const bool NoOpt : {false, true}) {
        const std::string Mnemonic = Zero ? "clzero" : "xend";
        auto Image = image(Arch::X64, Format,
                           {0xb8, 0x11, 0, 0, 0, 0x0f, 0x01,
                            static_cast<uint8_t>(Zero ? 0xfc : 0xd5), 0xc3});
        std::string High, LLVM;
        sourceRoutes(Image, NoOpt, Entry + 5, Mnemonic, &High, &LLVM);
        if (::testing::Test::HasFailure())
          return;
        for (const auto &Source : {High, LLVM}) {
          // Stock Clang owns these builtins too. Select the native branch,
          // without claiming support for the fork's other system builtins.
          ASSERT_NE(
              Source.find(Zero ? "target(\"clzero\")" : "target(\"rtm\")"),
              std::string::npos)
              << Source;
          const auto Native =
              "#define NEVERD_X86_SYSTEM_STATE(native, ...) native\n" + Source;
          compileNativeC(Compiler, Directory, Format, Native,
                         "llvm.x86." + Mnemonic, Cases, std::nullopt, true,
                         false);
          if (::testing::Test::HasFailure())
            return;
        }
      }
  EXPECT_EQ(Cases, 48u);
  RecordProperty("stock_system_native_c_compilations", Cases);
}

TEST(X86SystemStateSource, NeverCCompilesBothRoutesToNativeSystemCalls) {
  const char *Configured = std::getenv("NEVERD_TEST_NEVERC");
  if (!Configured || !llvm::sys::fs::exists(Configured))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  const std::string Compiler = Configured;
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-native-system-c",
                                                    Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (const bool NoOpt : {false, true})
      for (const auto &E : systemEncodings(Arch::X64)) {
        const auto Name = nativeSystemName(E, Arch::X64);
        if (Name.empty())
          continue;
        SCOPED_TRACE(Name);
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(NoOpt);
        size_t Offset;
        auto Image = image(Arch::X64, Format,
                           nativeSystemFunction(Arch::X64, E, Offset));
        std::string High, LLVM;
        sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, &High, &LLVM);
        if (::testing::Test::HasFailure())
          return;
        for (const auto &Source : {High, LLVM}) {
          compileNativeC(Compiler, Directory, Format, Source, Name, Cases);
          if (::testing::Test::HasFailure())
            return;
        }
      }
  EXPECT_EQ(Cases, 792u);
  RecordProperty("native_system_c_compilations", Cases);
}

TEST(X86SystemStateSource, NativeCallsCannotLoseModeResultsOrEffects) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.invlpgb.addr32"))
    GTEST_SKIP() << "requires the qualified native system SDK";
  for (const char *Name : {"llvm.x86.clac",
                           "llvm.x86.stac",
                           "llvm.x86.xend",
                           "llvm.x86.clzero",
                           "llvm.x86.clts",
                           "llvm.x86.wrmsrns",
                           "llvm.x86.rdmsrlist",
                           "llvm.x86.wrmsrlist",
                           "llvm.x86.lkgs.reg",
                           "llvm.x86.lkgs.mem",
                           "llvm.x86.invlpgb",
                           "llvm.x86.invlpgb32",
                           "llvm.x86.invlpgb.addr32",
                           "llvm.x86.tlbsync",
                           "llvm.x86.tlbsync.control32",
                           "llvm.x86.tlbsync.control64",
                           "llvm.x86.lar.reg16",
                           "llvm.x86.lar.reg32",
                           "llvm.x86.lar.reg64",
                           "llvm.x86.lar.mem16",
                           "llvm.x86.lar.mem32",
                           "llvm.x86.lar.mem64",
                           "llvm.x86.lsl.reg16",
                           "llvm.x86.lsl.reg32",
                           "llvm.x86.lsl.reg64",
                           "llvm.x86.lsl.mem16",
                           "llvm.x86.lsl.mem32",
                           "llvm.x86.lsl.mem64",
                           "llvm.x86.lkgs.address",
                           "llvm.x86.lar.mem16.address",
                           "llvm.x86.lar.mem32.address",
                           "llvm.x86.lar.mem64.address",
                           "llvm.x86.lsl.mem16.address",
                           "llvm.x86.lsl.mem32.address",
                           "llvm.x86.lsl.mem64.address",
                           "llvm.x86.lar.mem16.address32",
                           "llvm.x86.lar.mem32.address32",
                           "llvm.x86.lsl.mem16.address32",
                           "llvm.x86.lsl.mem32.address32"}) {
    SCOPED_TRACE(Name);
    llvm::LLVMContext Context;
    llvm::Module Module("native-system-contract", Context);
    const auto IID = llvm::Intrinsic::lookupIntrinsicID(Name);
    ASSERT_NE(IID, llvm::Intrinsic::not_intrinsic);
    auto *Callee = llvm::Intrinsic::getOrInsertDeclaration(&Module, IID);
    auto *Function = llvm::Function::Create(Callee->getFunctionType(),
                                            llvm::GlobalValue::ExternalLinkage,
                                            "native_system", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    std::vector<llvm::Value *> Inputs;
    for (auto &Argument : Function->args())
      Inputs.push_back(&Argument);
    const bool Address = llvm::StringRef(Name).contains(".address");
    const Arch A =
        llvm::StringRef(Name) == "llvm.x86.invlpgb32" ||
                llvm::StringRef(Name) == "llvm.x86.tlbsync.control32" ||
                llvm::StringRef(Name).ends_with(".address32")
            ? Arch::X86
            : Arch::X64;
    if (Address) {
      Inputs[1] = Builder.getInt32(A == Arch::X64 ? 32 : 16);
      Inputs[2] = Builder.getInt32(0x65);
    }
    auto *Call = Builder.CreateCall(Callee, Inputs);
    if (Call->getType()->isVoidTy())
      Builder.CreateRetVoid();
    else
      Builder.CreateRet(Call);
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    const bool Live = !Call->getType()->isVoidTy();
    const std::vector<std::string> Arguments(Inputs.size(), "input");
    EXPECT_TRUE(
        renderX86SystemStateNativeCall(A, *Call, "result", Live, Arguments));
    if (Address) {
      for (const auto Bits : {0u, 8u, 24u, 128u, A == Arch::X64 ? 16u : 64u}) {
        Call->setArgOperand(1, Builder.getInt32(Bits));
        EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                          Live, Arguments),
                     std::invalid_argument);
      }
      Call->setArgOperand(1, Inputs[1]);
      for (const auto Segment : {1u, 0x66u, 0x67u, 0xffffffffu}) {
        Call->setArgOperand(2, Builder.getInt32(Segment));
        EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                          Live, Arguments),
                     std::invalid_argument);
      }
      Call->setArgOperand(2, Inputs[2]);
      for (unsigned Index : {1u, 2u}) {
        Call->setArgOperand(Index, Function->getArg(Index));
        EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                          Live, Arguments),
                     std::invalid_argument);
        Call->setArgOperand(Index, Inputs[Index]);
      }
      for (const auto Bits :
           {A == Arch::X64 ? 32u : 16u, A == Arch::X64 ? 64u : 32u})
        for (const auto Segment :
             {0u, 0x26u, 0x2eu, 0x36u, 0x3eu, 0x64u, 0x65u}) {
          Call->setArgOperand(1, Builder.getInt32(Bits));
          Call->setArgOperand(2, Builder.getInt32(Segment));
          EXPECT_TRUE(renderX86SystemStateNativeCall(A, *Call, "result", Live,
                                                     Arguments));
        }
      Call->setArgOperand(1, Inputs[1]);
      Call->setArgOperand(2, Inputs[2]);
    }
    for (const auto Effects :
         {llvm::MemoryEffects::none(), llvm::MemoryEffects::readOnly(),
          llvm::MemoryEffects::writeOnly()}) {
      Call->setMemoryEffects(Effects);
      EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                        Live, Arguments),
                   std::invalid_argument);
    }
    const bool Translation =
        llvm::StringRef(Name).starts_with("llvm.x86.tlbsync") ||
        llvm::StringRef(Name).starts_with("llvm.x86.invlpgb");
    if (Translation) {
      for (const auto Effects :
           {llvm::MemoryEffects::argMemOnly(),
            llvm::MemoryEffects::inaccessibleMemOnly(),
            llvm::MemoryEffects::inaccessibleOrArgMemOnly()}) {
        Call->setMemoryEffects(Effects);
        EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                          Live, Arguments),
                     std::invalid_argument);
      }
      Call->setMemoryEffects(llvm::MemoryEffects::unknown());
      Call->addFnAttr(llvm::Attribute::Speculatable);
      EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                        Live, Arguments),
                   std::invalid_argument);
      Call->removeFnAttr(llvm::Attribute::Speculatable);
      Call->setCallingConv(llvm::CallingConv::Fast);
      EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result",
                                                        Live, Arguments),
                   std::invalid_argument);
      Call->setCallingConv(llvm::CallingConv::C);
    }
    Call->setMemoryEffects(llvm::MemoryEffects::unknown());
    Call->setDoesNotReturn();
    EXPECT_THROW((void)renderX86SystemStateNativeCall(A, *Call, "result", Live,
                                                      Arguments),
                 std::invalid_argument);
    Call->removeFnAttr(llvm::Attribute::NoReturn);
    if (Live)
      EXPECT_THROW(
          (void)renderX86SystemStateNativeCall(A, *Call, "", true, Arguments),
          std::invalid_argument);
    if (Address || llvm::StringRef(Name).starts_with("llvm.x86.invlpgb") ||
        llvm::StringRef(Name).starts_with("llvm.x86.tlbsync.control"))
      EXPECT_THROW((void)renderX86SystemStateNativeCall(
                       A == Arch::X86 ? Arch::X64 : Arch::X86, *Call, "result",
                       Live, Arguments),
                   std::invalid_argument);
  }
}

namespace {
void checkDescriptorAddressControls(bool State) {
  if (!llvm::Intrinsic::lookupIntrinsicID(State ? "llvm.x86.verr.mem.address"
                                                : "llvm.x86.lar.mem16.address"))
    GTEST_SKIP() << "requires the explicit descriptor-address SDK";
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory(
      "neverd-descriptor-address-c", Directory));
  auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned NativeFunctions = 0, CCompilations = 0, NeverCCompilations = 0;
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      llvm::LLVMContext Context;
      llvm::Module Module("descriptor-address-controls", Context);
      const unsigned Word = A == Arch::X64 ? 64 : 32;
      const std::string Triple =
          std::string(A == Arch::X64 ? "x86_64" : "i386") +
          (Format == BinaryFormat::COFF    ? "-pc-windows-msvc"
           : Format == BinaryFormat::MachO ? "-apple-darwin"
                                           : "-linux-gnu");
      Module.setTargetTriple(llvm::Triple(Triple));
      Module.setDataLayout(A == Arch::X64 ? "e-p:64:64-i64:64-i128:128"
                                          : "e-p:32:32-i64:64");
      std::vector<std::pair<Intrinsic, uint16_t>> Forms;
      if (State) {
        for (const auto Id : X86DescriptorStateInventory)
          Forms.emplace_back(Id, isX86DescriptorVerify(Id) ? 1 : 0);
      } else {
        for (const auto Id : {Intrinsic::X86LoadAccessRightsMemory,
                              Intrinsic::X86LoadSegmentLimitMemory})
          for (uint16_t Width : {2, 4, 8})
            Forms.emplace_back(Id, Width);
        Forms.emplace_back(Intrinsic::X86LoadKernelGsMemory, 0);
      }
      for (const auto &[Id, Width] : Forms)
        for (const unsigned Bits : {Word / 2, Word})
          for (const unsigned Segment :
               {0u, 0x26u, 0x2eu, 0x36u, 0x3eu, 0x64u, 0x65u}) {
            std::optional<std::string> Name;
            if (State) {
              if (const auto P = x86DescriptorStateNative(
                      Id, A, true, Width, NdMemoryAddressSpace::Default,
                      X86DescriptorAddress{Bits, Segment}))
                Name = P->LLVMName;
            } else if (const auto P = x86SystemStateNative(
                           Id, A, Width, NdMemoryAddressSpace::Default,
                           X86SystemStateNativeAddress{Bits, Segment})) {
              Name = P->LLVMName;
            }
            if (!Name)
              continue;
            const auto IID = llvm::Intrinsic::lookupIntrinsicID(*Name);
            ASSERT_NE(IID, llvm::Intrinsic::not_intrinsic);
            auto *Callee =
                llvm::Intrinsic::getOrInsertDeclaration(&Module, IID);
            const auto FunctionName =
                "query_" + std::to_string(NativeFunctions++);
            auto *Function = llvm::Function::Create(
                Callee->getFunctionType(), llvm::GlobalValue::ExternalLinkage,
                FunctionName, Module);
            Function->getArg(0)->setName("neverd_descriptor");
            llvm::IRBuilder<> B(
                llvm::BasicBlock::Create(Context, "entry", Function));
            std::vector<llvm::Value *> Inputs;
            for (auto &Argument : Function->args())
              Inputs.push_back(&Argument);
            Inputs[1] = B.getInt32(Bits);
            Inputs[2] = B.getInt32(Segment);
            auto *Call = B.CreateCall(Callee, Inputs);
            if (Call->getType()->isVoidTy())
              B.CreateRetVoid();
            else
              B.CreateRet(Call);
          }
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      auto Native = llvm::CloneModule(Module);
      const auto Object = Codegen().compile(*Native, A, Format);
      ASSERT_TRUE(Object.Success);
      ASSERT_FALSE(Object.ObjectData.empty());
      CEmitterOptions Options;
      Options.TheArch = A;
      Options.Format = Format;
      Options.PreserveLLVMFunctionTypes = true;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, Options));
      llvm::SmallString<128> Input(Directory), Output(Directory),
          Errors(Directory);
      llvm::sys::path::append(Input, "fallback.c");
      llvm::sys::path::append(Output, "fallback.o");
      llvm::sys::path::append(Errors, "fallback.err");
      std::error_code Error;
      llvm::raw_fd_ostream File(Input, Error);
      ASSERT_FALSE(Error);
      File << "#define NEVERD_X86_SYSTEM_STATE(native, ...) __VA_ARGS__\n"
              "#define NEVERD_X86_DESCRIPTOR_STATE(native, msvc, ...) "
              "__VA_ARGS__\n"
           << freestandingC(Source);
      File.close();
      const std::string Target = "--target=" + Triple;
      for (const char *Opt : {"-O0", "-O2"}) {
        SCOPED_TRACE(Triple);
        SCOPED_TRACE(Opt);
        const std::vector<llvm::StringRef> Arguments = {Compiler,
                                                        Target,
                                                        "-std=gnu23",
                                                        "-ffreestanding",
                                                        "-c",
                                                        Opt,
                                                        "-Werror=uninitialized",
                                                        Input,
                                                        "-o",
                                                        Output};
        const std::optional<llvm::StringRef> Redirects[] = {
            std::nullopt, std::nullopt, Errors.str()};
        const auto Status = llvm::sys::ExecuteAndWait(
            Compiler, Arguments, std::nullopt, Redirects, 30);
        const auto Diagnostics = llvm::MemoryBuffer::getFile(Errors);
        ASSERT_EQ(Status, 0)
            << (Diagnostics ? (*Diagnostics)->getBuffer().str() : "") << Source;
        ++CCompilations;
      }
      const char *NeverC = std::getenv("NEVERD_TEST_NEVERC");
      if (A == Arch::X64 && NeverC && llvm::sys::fs::exists(NeverC))
        compileNativeC(NeverC, Directory, Format, Source,
                       State ? "llvm.x86.verr.mem.address"
                             : "llvm.x86.lar.mem16.address",
                       NeverCCompilations);
      if (::testing::Test::HasFailure())
        return;
    }
  EXPECT_EQ(NativeFunctions, State ? 1260u : 462u);
  EXPECT_EQ(CCompilations, 12u);
  testing::Test::RecordProperty("descriptor_address_native_functions",
                                NativeFunctions);
  testing::Test::RecordProperty("descriptor_address_c_compilations",
                                CCompilations);
  testing::Test::RecordProperty("descriptor_address_neverc_compilations",
                                NeverCCompilations);
}
} // namespace

TEST(X86SystemStateSource,
     NativeDescriptorAddressControlsCompileAcrossFormats) {
  checkDescriptorAddressControls(false);
}

TEST(X86DescriptorStateSource, NativeAddressControlsCompileAcrossFormats) {
  checkDescriptorAddressControls(true);
}

void markLinkedKernel(BinaryImage &I) {
  if (!I.ELFMetadata)
    I.ELFMetadata.emplace();
  for (const char *Name : {".init.text", "__ex_table", "__ksymtab"}) {
    Section S;
    S.Name = Name;
    I.Sections.push_back(S);
  }
}

namespace {
void checkKernelProjection(
    BinaryImage &I,
    llvm::function_ref<void(const MedFunc &, llvm::StringRef)> Check,
    va_t AdditionalEntry = InvalidVA) {
  if (!I.hasSection(".init.text"))
    markLinkedKernel(I);
  for (unsigned Mode : {0u, 1u, 2u}) {
    SCOPED_TRACE(Mode);
    llvm::LLVMContext Ctx;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.SourceProjection = true;
    O.LiftMode = Mode != 0;
    O.RetainLLVMSourceObservations = O.LiftMode;
    O.NoOpt = Mode == 2;
    O.OnlyFunctionEntries.insert(
        I.ELFMetadata->XenPhysical32Entry
            ? I.ELFMetadata->XenPhysical32Entry->VirtualAddress
            : I.Entry);
    if (AdditionalEntry != InvalidVA)
      O.OnlyFunctionEntries.insert(AdditionalEntry);
    auto R = Pipeline().run(I, Ctx, O);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), O.OnlyFunctionEntries.size());
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    CEmitterOptions Options;
    Options.TheArch = I.Arch;
    Options.Format = I.Format;
    Options.Image = &I;
    if (O.LiftMode) {
      ASSERT_TRUE(R.LlvmModule);
      ASSERT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
      Options.LLVMSources = R.LLVMSources.get();
      ASSERT_TRUE(
          LLVMCEmitter().emit(*R.LlvmModule, Out, Options, nullptr, &I));
    } else {
      ASSERT_EQ(R.HighFuncs.size(), R.MedFuncs.size());
      ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, Options));
    }
    ASSERT_FALSE(Text.empty());
    const auto It = llvm::find_if(R.MedFuncs, [&](const MedFunc &F) {
      return F.Entry != AdditionalEntry;
    });
    ASSERT_NE(It, R.MedFuncs.end());
    Check(*It, Text);
  }
}
} // namespace

// A bare return leaves the incoming EAX
// unchanged. The other edge computes a word, which may be a scratch value
// or a genuine return. Only the exact linked C definition distinguishes them.
TEST(X86LinuxKernelSource, EmbeddedDwarfDisambiguatesRegparmReturns) {
  enum class Signature { Void, Word, Pair, Lines, Broken };
  auto Make = [](Signature Kind, bool Loop = false,
                 llvm::StringRef Name = "sample", bool BothWords = false) {
    // test edx,edx; jne compute; ret; compute: mov eax,7; ret
    std::vector<uint8_t> Code = {0x85, 0xd2, 0x75, 1, 0xc3, 0xb8,
                                 7,    0,    0,    0, 0xc3};
    // The same two assignments can return one word and leave scratch in
    // EDX, or return both words. There is no selected caller to tell us.
    if (BothWords)
      Code = {0xb8, 3, 0, 0, 0, 0xba, 9, 0, 0, 0, 0xc3};
    if (Loop)
      // A skipped recursive void call leaves EAX live only in a dead
      // return PHI. Its missing result must not become an input.
      Code = {0x53, 0x89, 0xd3, 0x85, 0xdb, 0x74, 16,   0x8b, 3,
              0x85, 0xc0, 0x74, 7,    0x89, 0xda, 0xe8, 0xec, 0xff,
              0xff, 0xff, 0x4b, 0x75, 0xf0, 0x5b, 0xc3};
    const auto Length = static_cast<uint8_t>(Code.size());
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    markLinkedKernel(I);
    I.Symbols.front().Name = Name.str();
    I.Symbols.front().Origin = NameOrigin::Stated;
    auto Add = [&](const char *Name, std::vector<uint8_t> Bytes) {
      Section S;
      S.Name = Name;
      S.FileOff = I.Raw.size();
      S.FileSz = S.Size = Bytes.size();
      I.Raw.insert(I.Raw.end(), Bytes.begin(), Bytes.end());
      I.Sections.push_back(std::move(S));
    };
    // DWARF 4. One C unit, one subprogram with inline name, low_pc and
    // high_pc, and a base type for the non-void counterexample.
    std::vector<uint8_t> Abbrev = {1,    0x11, 1, 0x13, 5,    0, 0,    2,
                                   0x2e, 0,    3, 8,    0x11, 1, 0x12, 6};
    if (Kind != Signature::Lines)
      Abbrev.insert(Abbrev.end(), {0x27, 0x19}); // prototyped
    if (Kind != Signature::Void && Kind != Signature::Lines)
      Abbrev.insert(Abbrev.end(), {0x49, 0x13}); // type, ref4
    Abbrev.insert(Abbrev.end(),
                  {0, 0, 3, 0x24, 0, 0x0b, 0x0b, 0x3e, 0x0b, 0, 0, 0});
    Add(".debug_abbrev", std::move(Abbrev));
    std::vector<uint8_t> Info = {0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 4, 1, 2, 0, 2};
    Info.insert(Info.end(), Name.begin(), Name.end());
    Info.insert(Info.end(), {0, 0, 0x10, 0, 0, Length, 0, 0, 0});
    if (Kind != Signature::Void && Kind != Signature::Lines)
      Info.insert(
          Info.end(),
          {uint8_t(Kind == Signature::Broken ? 99 : Info.size() + 4), 0, 0, 0});
    Info.insert(Info.end(),
                {3, uint8_t(Kind == Signature::Pair ? 8 : 4), 5, 0});
    Info[0] = uint8_t(Info.size() - 4);
    Add(".debug_info", std::move(Info));
    Add(".debug_aranges",
        {28, 0,    0, 0, 2,      0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0,
         0,  0x10, 0, 0, Length, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    return I;
  };
  for (auto Kind : {Signature::Word, Signature::Pair, Signature::Broken}) {
    auto I = Make(Kind, false, "sample", true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_TRUE(F.ReturnType) << C.str();
      EXPECT_EQ(F.ReturnType->Size, Kind == Signature::Pair ? 8u : 4u)
          << C.str();
      EXPECT_EQ(C.contains("int64_t sample("), Kind == Signature::Pair)
          << C.str();
    });
  }
  auto Check = [](BinaryImage I, bool IsVoid) {
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(F.ReturnsNoValue, IsVoid) << Text.str();
      EXPECT_EQ(Text.contains("void sample("), IsVoid) << Text.str();
      if (IsVoid)
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  };
  Check(Make(Signature::Void), true);
  // A libc spelling is not a prototype for a kernel definition. Neither
  // incomplete debug information nor a real word result overrides it.
  for (auto Kind : {Signature::Void, Signature::Word, Signature::Lines}) {
    auto Collision = Make(Kind, false, "getpid");
    checkKernelProjection(
        Collision, [&](const MedFunc &F, llvm::StringRef Text) {
          EXPECT_EQ(F.ReturnsNoValue, Kind == Signature::Void) << Text.str();
          if (Kind == Signature::Void)
            EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
        });
  }
  auto Loop = Make(Signature::Void, true);
  checkKernelProjection(Loop, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_TRUE(F.ReturnsNoValue) << Text.str();
    EXPECT_GE(Text.count("sample("), 2u) << Text.str();
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
  });
  for (auto Kind : {Signature::Word, Signature::Lines, Signature::Broken})
    Check(Make(Kind), false);
  auto Alias = Make(Signature::Void);
  Alias.addSymbol("other", Entry, 11, true).Origin = NameOrigin::Stated;
  Check(std::move(Alias), false);
  auto Short = Make(Signature::Void);
  Short.Symbols.front().Size--;
  Check(std::move(Short), false);
}

TEST(X86LinuxKernelSource, PkruReadFeedsTheWriteAndClearsEdx) {
  for (auto A : {Arch::X86, Arch::X64}) {
    // xor ecx,ecx; rdpkru; add eax,7; wrpkru; ret
    auto I = image(
        A, BinaryFormat::ELF,
        {0x31, 0xc9, 0x0f, 0x01, 0xee, 0x83, 0xc0, 7, 0x0f, 0x01, 0xef, 0xc3});
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_TRUE(F.Params.empty()) << Text.str();
      EXPECT_TRUE(Text.contains("\"rdpkru\"")) << Text.str();
      EXPECT_TRUE(Text.contains("\"wrpkru\"")) << Text.str();
      EXPECT_TRUE(Text.contains("\"d\"((uint32_t)(0))")) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, CacheWritebackIncludesItsOwnHeader) {
  for (auto A : {Arch::X86, Arch::X64}) {
    auto I = image(A, BinaryFormat::ELF, {0x0f, 0x09, 0xc3});
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
      EXPECT_TRUE(Text.contains("_wbinvd()")) << Text.str();
      EXPECT_TRUE(Text.contains("<x86intrin.h>")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, PerformanceCounterUsesTargetHeaderSpelling) {
  for (auto A : {Arch::X86, Arch::X64}) {
    // mov ecx,7; rdpmc; ret
    auto I = image(A, BinaryFormat::ELF, {0xb9, 7, 0, 0, 0, 0x0f, 0x33, 0xc3});
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
      EXPECT_FALSE(Text.contains("__readpmc(")) << Text.str();
      EXPECT_TRUE(Text.contains("__rdpmc(")) << Text.str();
      EXPECT_TRUE(Text.contains("<x86intrin.h>")) << Text.str();
      EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource,
     IntegerVaListNeedsEverySavedRegisterAndBothPointers) {
  for (unsigned Variant : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u}) {
    SCOPED_TRACE(Variant);
    const bool Terminal = Variant >= 8;
    const bool RuntimeFormat = Variant >= 9;
    const bool BadCursor = Variant == 2 || Variant == 10;
    // Integer-only SysV va_start. Save all unnamed GPRs, write gp_offset,
    // overflow_arg_area (entry+8) and reg_save_area, and call vprintk.
    // The controls shift one spill or the incoming-stack cursor by a word.
    std::vector<uint8_t> Code{0x55,
                              0x48,
                              0x89,
                              0xe5,
                              0x48,
                              0x83,
                              0xec,
                              0x50,
                              0x48,
                              0x89,
                              0x74,
                              0x24,
                              0x28,
                              0x48,
                              0x89,
                              0x54,
                              0x24,
                              0x30,
                              0x48,
                              0x89,
                              0x4c,
                              0x24,
                              0x38,
                              0x4c,
                              0x89,
                              0x44,
                              0x24,
                              0x40,
                              0x4c,
                              0x89,
                              0x4c,
                              0x24,
                              uint8_t(Variant == 1 ? 0x20 : 0x48),
                              0x48,
                              0x89,
                              0xe6,
                              0x48,
                              0x8d,
                              0x45,
                              uint8_t(BadCursor ? 0x18 : 0x10),
                              0xc7,
                              0x04,
                              0x24,
                              8,
                              0,
                              0,
                              0,
                              0x48,
                              0x89,
                              0x44,
                              0x24,
                              8,
                              0x48,
                              0x8d,
                              0x44,
                              0x24,
                              0x20,
                              0x48,
                              0x89,
                              0x44,
                              0x24,
                              0x10,
                              0xe8,
                              2,
                              0,
                              0,
                              0,
                              0xc9,
                              0xc3};
    if (Variant == 3) {
      // GCC can schedule gp_offset after the two pointer stores.
      auto GP = Code.end() - 29;
      ASSERT_EQ(*GP, 0xc7);
      std::rotate(GP, GP + 7, Code.end() - 7);
    }
    if (!Terminal && Variant >= 6) {
      // A second, independent call follows the list consumer. It
      // cannot receive the list as another argument.
      Code[Code.size() - 6] += Variant == 6 ? 7 : 8;
      if (Variant == 6)
        Code.insert(Code.end() - 2, {0x31, 0xff}); // xor edi, edi
      else
        Code.insert(Code.end() - 2, {0x48, 0x89, 0xe7}); // mov rdi, rsp
      Code.insert(Code.end() - 2, {0xe8, 5, 0, 0, 0});
    }
    if (!Terminal && Variant >= 4) {
      // Bypass initialization and the consumer together when a field
      // of the named argument disables logging. Both arms share LEAVE.
      const size_t AfterSpills = 8 + 5 * 5;
      const auto Skip = uint8_t(Code.size() - 2 - AfterSpills);
      Code.insert(Code.begin() + AfterSpills,
                  {0x31, 0xc0, 0x80, 0x3f, 0, 0x74, Skip});
      if (Variant == 5) {
        // A second guard conditionally clobbers the already saved RDX.
        // Both the guard join and the return join are unobserved.
        Code.insert(Code.begin() + AfterSpills,
                    {0x80, 0x7f, 1, 0, 0x74, 5, 0xba, 1, 0, 0, 0});
      }
    }
    if (Terminal) {
      // The final consumer never returns. There is no va_end or
      // synthetic fallthrough after the call.
      if (RuntimeFormat) {
        // Keep the incoming format across a clobbering call. The three
        // stores at SP are the va_list itself, not arguments of panic.
        Code.insert(Code.begin() + 8 + 5 * 5,
                    {0x48, 0x89, 0xfb, 0xe8, 0, 0, 0, 0, 0x48, 0x89, 0xdf});
      } else {
        // Use an actual format literal: no inferred trailing operand
        // may expose the address of the private register save area.
        Code.insert(Code.end() - 7, {0xbf, 0, 0, 0, 0}); // mov edi, fmt
        llvm::support::endian::write32le(Code.data() + Code.size() - 11,
                                         Entry + 0x1000);
      }
      Code[Code.size() - 6] = 0;
      Code.resize(Code.size() - 2);
    }
    const size_t Wrapper = Code.size();
    if (RuntimeFormat) {
      // A full SysV variadic register save area at the destination.
      const std::vector<uint8_t> Spills(Code.begin() + 8,
                                        Code.begin() + 8 + 5 * 5);
      Code.insert(Code.end(), {0x48, 0x89, 0xf8}); // read format in RDI
      Code.insert(Code.end(), Spills.begin(), Spills.end());
      Code.push_back(0xc3);
      llvm::support::endian::write32le(Code.data() + 8 + 5 * 5 + 4,
                                       Code.size() - (8 + 5 * 5 + 8));
      Code.insert(Code.end(), {0x31, 0xd2, 0x31, 0xc9, 0x45, 0x31, 0xc0, 0x45,
                               0x31, 0xc9, 0xc3});
    } else
      Code.insert(Code.end(), {0x8b, 0x06, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = Terminal ? "panic_show_mem" : "_printk";
    I.Symbols.front().Size = Wrapper;
    I.Symbols.push_back(
        Symbol::makeFunc(Entry + Wrapper, RuntimeFormat ? 29 : 3));
    I.Symbols.back().Name = Terminal ? "panic" : "vprintk";
    I.Symbols.back().Origin = NameOrigin::Stated;
    if (RuntimeFormat)
      I.addSymbol("__show_mem", Entry + Wrapper + 29, 11, true).Origin =
          NameOrigin::Stated;
    if (Terminal && !RuntimeFormat) {
      Segment RO;
      RO.VA = Entry + 0x1000;
      RO.Flags = SegmentFlags::Readable;
      RO.Data = {'%', 'p', 0};
      RO.Size = RO.FileSz = RO.Data.size();
      I.Segments.push_back(std::move(RO));
    }
    if (!Terminal && Variant >= 6) {
      auto &Text = I.Segments.front();
      Text.Data.insert(Text.Data.end(), {0x89, 0xf8, 0xc3});
      Text.Size = Text.FileSz = Text.Data.size();
      I.addSymbol("release_input", Entry + Wrapper + 3, 3, true).Origin =
          NameOrigin::Stated;
    }
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      if (RuntimeFormat) {
        if (!F.CallInfos.empty()) {
          ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
          const auto &Call = F.CallInfos.back();
          if (Variant == 10)
            EXPECT_GT(Call.Args.size(), 2u) << C.str();
          else
            EXPECT_EQ(Call.Args.size(), 2u) << C.str();
        }
        if (Variant == 10) {
          EXPECT_FALSE(C.contains("__builtin_va_start(")) << C.str();
          return;
        }
      }
      if (Variant == 1 || Variant == 2 || Variant == 7) {
        EXPECT_FALSE(C.contains("__builtin_va_start(")) << C.str();
        return;
      }
      EXPECT_EQ(F.Params.size(), 1u) << C.str();
      EXPECT_TRUE(F.IsVariadic);
      EXPECT_TRUE(C.contains(", ...)")) << C.str();
      EXPECT_EQ(C.count("__builtin_va_start("), 1u) << C.str();
      EXPECT_EQ(C.count("__builtin_va_end("), Terminal ? 0u : 1u) << C.str();
      if (Variant == 6)
        EXPECT_LT(C.find("__builtin_va_end("), C.rfind("release_input("));
      if (!Terminal && Variant >= 4) {
        EXPECT_LT(C.find("if ("), C.find("__builtin_va_start(")) << C.str();
        EXPECT_LT(C.find("__builtin_va_start("), C.find("__builtin_va_end("));
      }
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

static std::vector<uint8_t> sequenceLogger(bool Escape) {
  // seq_printf(context, fmt, ...). The load from the context is
  // scheduled between reg_save_area and gp_offset. A store through
  // that same argument must not leak the register save area.
  // clang-format off
  return {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x50,
        0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x89, 0x4c, 0x24, 0x38,
        0x4c, 0x89, 0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48,
        0x48, 0x89, 0xe2, 0x48, 0x8d, 0x45, 0x10,
        0x48, 0x89, 0x44, 0x24, 8, 0x48, 0x8d, 0x44, 0x24, 0x20,
        0x48, 0x89, 0x44, 0x24, 0x10, 0x4c, 0x8b, 0x57, 8,
        0xc7, 4, 0x24, 16, 0, 0, 0,
        uint8_t(Escape ? 0x48 : 0x4c), 0x89, uint8_t(Escape ? 0x47 : 0x57), 0x18,
        0xe8, 2, 0, 0, 0, 0xc9, 0xc3};
  // clang-format on
}

static void checkSequenceLogger(
    std::vector<uint8_t> Code,
    llvm::function_ref<void(const MedFunc &, llvm::StringRef)> Check,
    const char *Name = "seq_printf") {
  const size_t Wrapper = Code.size();
  Code.insert(Code.end(), {0x8b, 2, 0x03, 6, 0x03, 7, 0xc3});
  auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = Name;
  I.Symbols.front().Size = Wrapper;
  I.Symbols.push_back(Symbol::makeFunc(Entry + Wrapper, 7));
  I.Symbols.back().Name = "seq_vprintf";
  I.Symbols.back().Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, Check);
}

TEST(X86LinuxKernelSource, InlineIntegerCursorUsesTheActualOverflowArea) {
  // Two named GPRs. Like a sentinel-terminated list, the callee consumes
  // its own cursor rather than passing it to a format helper.
  for (unsigned Variant : {0u, 1u, 2u, 3u, 4u, 5u}) {
    SCOPED_TRACE(Variant);
    // clang-format off
    std::vector<uint8_t> Code = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x50,
        0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x89, 0x4c, 0x24, 0x38,
        0x4c, 0x89, 0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24,
        uint8_t(Variant == 1 ? 0x40 : 0x48), // duplicate spill
        0x48, 0x8d, 0x45, uint8_t(Variant == 2 ? 0x18 : 0x10),
        0x48, 0x89, 0x44, 0x24, 8, // overflow_arg_area
        0x48, 0x8d, 0x44, 0x24, 0x20,
        0xc7, 4, 0x24, 16, 0, 0, 0, // gp_offset
        0x48, 0x89, 0x44, 0x24, 0x10, // reg_save_area
        0x8b, 4, 0x24, 0x83, 0xf8, 0x2f, 0x77, 0x11,
        0x48, 0x8b, 0x54, 0x24, 0x10, // mov rdx,[rsp+16]
        0x8d, 0x48, uint8_t(Variant == 3 ? 4 : 8),
        0x89, 0x0c, 0x24, 0x48, 0x8b, 4, 2, 0xeb, 0x11,
        0x48, 0x8b, 0x54, 0x24, 8, // mov rdx,[rsp+8]
        0x48, 0x8d, 0x4a, 8, 0x48, 0x89, 0x4c, 0x24,
        uint8_t(Variant == 4 ? 16 : 8), // never write the save pointer
        0x48, 0x8b, 2,
        0x48, 0x01, 0xf8, 0x48, 0x01, 0xf0, 0xc9, 0xc3};
    // clang-format on
    if (Variant == 5)
      Code.insert(Code.end() - 2,
                  {0x48, 0x8b, 0x44, 0x24, 16}); // return reg_save_area
    const auto End = Code.size();
    Code.push_back(0xc3);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "read_next";
    I.Symbols.front().Size = End;
    I.addSymbol("_printk", Entry + End, 1, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, Variant == 0) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), Variant == 0);
      EXPECT_EQ(C.contains("__builtin_va_end("), Variant == 0);
      if (!Variant)
        EXPECT_EQ(F.Params.size(), 2u);
    });
  }
}

TEST(X86LinuxKernelSource, OptionalNameFormatStillUsesAContextVaList) {
  // The kobject is a normal context parameter even though fmt can be
  // absent. A selected definition must not turn its spills into formals.
  for (bool Escape : {false, true})
    checkSequenceLogger(
        sequenceLogger(Escape),
        [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_EQ(F.NativeIntegerVaList, !Escape) << C.str();
          if (!Escape) {
            EXPECT_EQ(F.Params.size(), 2u);
            EXPECT_TRUE(C.contains("__builtin_va_start(")) << C.str();
          }
        },
        "kobject_set_name");
}

TEST(X86LinuxKernelSource, VaListFactoryKeepsIndependentAllocationStores) {
  for (bool Known : {false, true}) {
    // cpu_device_create: fixed RDI..RCX, two spills, a call with the
    // incoming arguments, then a field store and a va_list consumer.
    // clang-format off
    auto I = image(Arch::X64, BinaryFormat::ELF, {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x50,
        0x4c, 0x89, 0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48,
        0x48, 0x8d, 0x45, 0x10, 0x48, 0x89, 0x44, 0x24, 8,
        0x48, 0x8d, 0x44, 0x24, 0x20, 0xc7, 4, 0x24, 32, 0, 0, 0,
        0x48, 0x89, 0x44, 0x24, 0x10, 0xe8, 17, 0, 0, 0,
        0x48, 0xc7, 0x00, 0x2a, 0, 0, 0, 0x48, 0x89, 0xe7,
        0xe8, 11, 0, 0, 0, 0xc9, 0xc3,
        0x8b, 1, 0x03, 2, 0x03, 6, 0x03, 7, 0xc3,
        0x8b, 7, 0xc3});
    // clang-format on
    const size_t Size = I.Segments.front().Data.size() - 12;
    I.Symbols.front().Name = "cpu_device_create";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = Size;
    I.addSymbol(Known ? "kmalloc_trace" : "other", Entry + Size, 9, true)
        .Origin = NameOrigin::Stated;
    I.addSymbol("consume", Entry + Size + 9, 3, true).Origin =
        NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, Known) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), Known) << C.str();
      EXPECT_TRUE(C.contains("0x2A") || C.contains("42")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, VaListClockAllocationKeepsTheListUpdate) {
  for (bool Known : {false, true}) {
    SCOPED_TRACE(Known);
    // Save RCX/R8/R9, pass a stack va_list in RCX, then write a word
    // into the allocation. An unknown consumer could return the list.
    // clang-format off
    auto I = image(Arch::X64, BinaryFormat::ELF, {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x50,
        0x48, 0x89, 0x4c, 0x24, 0x38, 0x48, 0x89, 0xe1,
        0x4c, 0x89, 0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48,
        0x48, 0x8d, 0x45, 0x10, 0x48, 0x89, 0x44, 0x24, 8,
        0x48, 0x8d, 0x44, 0x24, 0x20, 0xc7, 4, 0x24, 24, 0, 0, 0,
        0x48, 0x89, 0x44, 0x24, 0x10, 0xe8, 9, 0, 0, 0,
        0x48, 0xc7, 0x00, 0x2a, 0, 0, 0, 0xc9, 0xc3,
        0x8b, 1, 0x03, 2, 0x03, 6, 0x03, 7, 0xc3});
    // clang-format on
    const size_t Size = I.Segments.front().Data.size() - 9;
    I.Symbols.front().Name = "clkdev_hw_create";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = Size;
    I.addSymbol(Known ? "vclkdev_alloc" : "other", Entry + Size, 9, true)
        .Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, Known) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), Known) << C.str();
      EXPECT_TRUE(C.contains("0x2A") || C.contains("42")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, VaListKeepsInterleavedContextAccesses) {
  for (bool Escape : {false, true}) {
    SCOPED_TRACE(Escape);
    checkSequenceLogger(
        sequenceLogger(Escape), [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_EQ(F.NativeIntegerVaList, !Escape) << C.str();
          EXPECT_EQ(C.contains("__builtin_va_start("), !Escape);
          EXPECT_TRUE(C.contains("seq_vprintf(")) << C.str();
          if (!Escape) {
            EXPECT_EQ(F.Params.size(), 2u);
            ASSERT_EQ(F.TypedParams.size(), 2u);
            ASSERT_TRUE(F.TypedParams[1].Type);
            EXPECT_EQ(F.TypedParams[1].Type->Kind, NdTypeKind::Ptr) << C.str();
            EXPECT_TRUE(C.contains("0x18") || C.contains("24")) << C.str();
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          }
        });
  }
}

TEST(X86LinuxKernelSource, VaListRestartsAroundEachConsumer) {
  // A size query consumes the list. The next call must restart at the
  // first anonymous argument, not reuse the cursor left by the first call.
  for (bool WrongOffset : {false, true}) {
    SCOPED_TRACE(WrongOffset);
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x41, 0x54,
        0x48, 0x83, 0xec, 0x50, 0x48, 0x89, 0xfb, 0x49, 0x89, 0xf4,
        0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x89, 0x4c, 0x24, 0x38,
        0x4c, 0x89, 0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48};
    auto Consume = [&](uint8_t Offset) {
      Code.insert(Code.end(),
                  {0x48, 0x89, 0xdf, 0x4c, 0x89, 0xe6, 0x48, 0x89, 0xe2,
                   0x48, 0x8d, 0x45, 0x10, 0xc7, 4, 0x24, Offset, 0, 0, 0,
                   0x48, 0x89, 0x44, 0x24, 8, 0x48, 0x8d, 0x44, 0x24, 0x20,
                   0x48, 0x89, 0x44, 0x24, 0x10, 0xe8, 0, 0, 0, 0});
      return Code.size();
    };
    const auto First = Consume(16);
    const auto Second = Consume(WrongOffset ? 24 : 16);
    Code.insert(Code.end(), {0x48, 0x83, 0xc4, 0x50, 0x41, 0x5c, 0x5b, 0x5d, 0xc3});
    // clang-format on
    for (auto After : {First, Second})
      llvm::support::endian::write32le(Code.data() + After - 4,
                                       Code.size() - After);
    checkSequenceLogger(std::move(Code), [&](const MedFunc &F,
                                             llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, !WrongOffset) << C.str();
      EXPECT_EQ(C.count("__builtin_va_start("), WrongOffset ? 0u : 2u);
      EXPECT_EQ(C.count("__builtin_va_end("), WrongOffset ? 0u : 2u);
      if (!WrongOffset)
        EXPECT_LT(C.find("__builtin_va_end("), C.rfind("__builtin_va_start("));
    });
  }
}

TEST(X86LinuxKernelSource, VaListKeepsDisjointRepStores) {
  // A stack auto-initializer between reg_save_area and gp_offset.
  // The eight-byte gap starts at +24. One word earlier touches the
  // list; +48 is the first unnamed argument spill.
  for (uint8_t Start : {24, 20, 48}) {
    SCOPED_TRACE(unsigned(Start));
    auto Code = sequenceLogger(false);
    Code.insert(Code.end() - 18,
                {0x49, 0x89, 0xfb,                    // mov r11,rdi
                 0x48, 0x8d, 0x7c, 0x24, Start,       // lea rdi,[rsp+start]
                 0x31, 0xc0, 0xb9, 2,    0,     0, 0, // xor eax,eax; mov ecx,2
                 0xf3, 0xab, 0x4c, 0x89, 0xdf});      // rep stosd; mov rdi,r11
    checkSequenceLogger(
        std::move(Code), [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_EQ(F.NativeIntegerVaList, Start == 24) << C.str();
          EXPECT_EQ(C.contains("__builtin_va_start("), Start == 24);
          EXPECT_TRUE(C.contains("stos")) << C.str();
        });
  }
}

TEST(X86LinuxKernelSource, VaListAddressMayBeSavedBeforeInitializationEnds) {
  for (unsigned Variant : {0u, 1u, 2u}) {
    SCOPED_TRACE(Variant);
    auto Code = sequenceLogger(false);
    // Like printk's struct va_format: keep &args in a distinct frame
    // word between the overflow pointer and the register save pointer.
    // The second case overwrites the live overflow pointer instead.
    ASSERT_EQ(Code[40], 0x48);
    Code.insert(Code.begin() + 40,
                {0x48, 0x89, 0x54, 0x24, uint8_t(Variant == 1 ? 8 : 24)});
    // A branch merges the register save base with a clobber. It must
    // not be recovered as a native list if that value escapes the join.
    Code.insert(Code.end() - 7, {0x48, 0x85, 0xff, 0x74, 2, 0x31, 0xc0});
    if (Variant == 2)
      Code.insert(Code.end() - 7, {0x48, 0x89, 0x47, 0x10});
    checkSequenceLogger(
        std::move(Code), [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_EQ(F.NativeIntegerVaList, Variant == 0) << C.str();
          EXPECT_EQ(C.contains("__builtin_va_start("), Variant == 0);
          EXPECT_EQ(C.contains("__builtin_va_end("), Variant == 0);
          EXPECT_TRUE(C.contains("seq_vprintf(")) << C.str();
        });
  }
}

TEST(X86LinuxKernelSource, VaListRequiresBoundedMessageSlot) {
  for (unsigned Mask : {7u, 15u}) {
    SCOPED_TRACE(Mask);
    // logfc(log, prefix, level, fmt, ...). Keep the interleaved zero
    // initialization and store fmt in log->buffer[level & mask].
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x50,
        0x4c, 0x89, 0x44, 0x24, 0x40, 0x4c, 0x89, 0x4c, 0x24, 0x48,
        0x48, 0x8d, 0x45, 0x10, 0x48, 0x89, 0x44, 0x24, 8,
        0x48, 0xc7, 4, 0x24, 0, 0, 0, 0,
        0x48, 0x8d, 0x44, 0x24, 0x20, 0x48, 0x89, 0x44, 0x24, 0x10,
        0xc7, 4, 0x24, 32, 0, 0, 0,
        0x85, 0xd2, 0x74, 5, 0x83, 0xe2, 7, 0xeb, 3,
        0x83, 0xe2, uint8_t(Mask),
        0x48, 0x89, 0x4c, 0xd7, 0x10,
        0x48, 0x89, 0xe2, 0xe8, 2, 0, 0, 0, 0xc9, 0xc3};
    // clang-format on
    const auto Size = Code.size();
    Code.insert(Code.end(), {0x8b, 2, 0x03, 6, 0x03, 7, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "logfc";
    I.Symbols.front().Size = Size;
    I.addSymbol("consume", Entry + Size, 7, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, Mask == 7) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), Mask == 7);
      EXPECT_TRUE(C.contains("consume(")) << C.str();
      if (Mask == 7) {
        EXPECT_EQ(F.Params.size(), 4u);
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, ColdEntrySnapshotsMixedWidthInputsTogether) {
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x41, 0x89, 0xfc,    // mov r12d,edi
                  0x41, 0x89, 0xf6,    // mov r14d,esi
                  0x89, 0xd0,          // mov eax,edx
                  0x48, 0x89, 0xcb,    // mov rbx,rcx
                  0xeb, 0,             // jmp cold
                  0x44, 0x89, 0x23,    // mov [rbx],r12d
                  0x44, 0x89, 0x73, 4, // mov [rbx+4],r14d
                  0x89, 0x43, 8,       // mov [rbx+8],eax
                  0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "owner";
  I.Symbols.front().Size = 13;
  I.Entry = Entry + 13;
  I.addSymbol("owner.cold", I.Entry, 11, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
    // With separate statements, assigning R14D's temporary at -O0
    // clobbers the still-live incoming EAX before its capture.
    EXPECT_EQ(C.count("__asm__ volatile("), 1u) << C.str();
    for (auto Move :
         {"mov{l %%r12d,", "mov{l %%r14d,", "mov{l %%eax,", "mov{q %%rbx,"})
      EXPECT_EQ(C.count(Move), 1u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, ColdBranchInheritsNarrowRegisterValue) {
  for (Arch A : {Arch::X64, Arch::X86})
    for (bool Byte : {false, true}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Byte);
      // The cold fragment reads a byte or word from the parent's R12 or EAX.
      // Neither a positional prefix nor a fresh stack slot carries that word.
      const bool Wide = A == Arch::X64;
      std::vector<uint8_t> Code;
      if (Wide)
        Code = {0x41, 0x89, 0xfc}; // mov r12d,edi
      else
        Code = {0x89, 0xd0}; // mov eax,edx
      Code.insert(Code.end(), {0xeb, 0});
      const size_t Hot = Code.size();
      if (Wide)
        Code.push_back(0x41);
      Code.insert(Code.end(),
                  {0x0f, uint8_t(Byte ? 0xb6 : 0xb7),
                   uint8_t(Wide ? 0xc4 : 0xc0), 0x83, 0xc0, 5, 0xc3});
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.Symbols.front().Name = "split";
      I.Symbols.front().Size = Hot;
      I.Entry = Entry + Hot;
      I.addSymbol("split.cold", I.Entry, Wide ? 8 : 7, true).Origin =
          NameOrigin::Stated;
      markLinkedKernel(I);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        if (Wide) {
          EXPECT_TRUE(F.Params.empty()) << C.str();
          EXPECT_EQ(C.count("mov{l %%r12d,"), 1u) << C.str();
          EXPECT_TRUE(C.contains(": \"r12d\", \"memory\"")) << C.str();
        } else if (F.Params.empty()) {
          EXPECT_EQ(C.count("mov{l %%eax,"), 1u) << C.str();
        } else {
          ASSERT_EQ(F.Params.size(), 1u) << C.str();
          EXPECT_EQ(F.Params.front().RegOff, x86reg::RAX);
          EXPECT_TRUE(C.contains("arg0")) << C.str();
        }
      });
    }
}

TEST(X86LinuxKernelSource, ColdFrameReadsAnInheritedSubslot) {
  // A hot JMP does not push a return address. The byte reloaded in
  // the cold continuation is in the first live word of the parent frame.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x83, 0xec, 0x10, 0xeb, 0,    // sub rsp,16; jmp cold
                  0x0f, 0xb6, 0x44, 0x24, 7, 0x88, 7, // [rsp+7] -> [rdi]
                  0x48, 0x83, 0xc4, 0x10, 0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "sample";
  I.Symbols.front().Size = 6;
  I.Entry = Entry + 6;
  I.addSymbol("sample.cold", I.Entry, 12, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    // The two unoptimized projections may retain a seeded frame home.
    // LLVM can directly extract the high byte from its incoming value.
    const bool Seeded = llvm::any_of(
        F.MutableStackParamHomes, [](auto Home) { return Home.second == 0; });
    EXPECT_TRUE((Seeded && C.contains(" = arg") &&
                 (C.contains("var_0 + 7") || C.contains("frame0 + 15"))) ||
                C.contains(">> 56") || C.contains(">> 0x38"))
        << C.str();
    EXPECT_TRUE(C.contains("*(int8_t *)") || C.contains("*(uint8_t *)"))
        << C.str();
    EXPECT_FALSE(C.contains("var_7") || C.contains("__builtin_trap"))
        << C.str();
  });
}

TEST(X86LinuxKernelSource, CallbackRegisterDoesNotRetypeAnEarlierInput) {
  for (Arch A : {Arch::X64, Arch::X86}) {
    MedFunc F;
    auto &Call = F.Blocks.emplace_back().Ops.emplace_back();
    Call.Opcode = NdOp::INDIR_CALL;
    MedVar Target;
    Target.Kind = MedVar::Reg;
    Target.TheArch = A;
    Target.RegOff = x86reg::RAX;
    Target.Size = getTargetRegInfo(A).PointerSize;
    Target.Id = 1;
    Target.SSAVer = 1;
    Call.addInput(Target);
    EXPECT_TRUE(detectPtrParamRegs(F).empty());
    Call.Inputs[0].SSAVer = 0;
    EXPECT_TRUE(detectPtrParamRegs(F).contains(x86reg::RAX));
  }
}

TEST(X86LinuxKernelSource, ColdInheritedStackPreservesVolatileInputAtEntry) {
  // Loading the stacked formals can itself use RAX before the first
  // inline asm. Both inputs belong to the private continuation.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x83, 0xec, 24,       // sub rsp,24
                  0x89, 0xf0, 0xeb, 0,        // mov eax,esi; jmp cold
                  0x89, 7,                    // mov [rdi],eax
                  0x48, 0x8b, 0x44, 0x24, 16, // mov rax,[rsp+16]
                  0x48, 0x89, 0x47, 8,        // mov [rdi+8],rax
                  0x48, 0x83, 0xc4, 24,   0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "owner";
  I.Symbols.front().Size = 8;
  I.Entry = Entry + 8;
  I.addSymbol("owner.cold", I.Entry, 16, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 9u) << C.str();
    EXPECT_EQ(F.Params[6].RegOff, x86reg::RAX);
    EXPECT_EQ(F.Params[6].Size, 4u);
    EXPECT_FALSE(C.contains("%%eax")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource,
     ColdFrameWordSurvivesConditionalPushesInNestedLoops) {
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x83, 0xec, 24, 0xeb, 0, // sub rsp,24; jmp cold
                  0x85, 0xf6, 0x74, 0x20,        // cold: test esi,esi; je done
                  // Inner loop: independently push and discard a stack word
                  // for each of the low three bits of dl.
                  0xf6, 0xc2, 1, 0x74, 3, 0x6a, 0, 0x58, 0xf6, 0xc2, 2, 0x74, 3,
                  0x6a, 0, 0x58, 0xf6, 0xc2, 4, 0x74, 3, 0x6a, 0, 0x58, 0xff,
                  0xce, 0x75, 0xe4,           // dec esi; jne inner
                  0xff, 0xca, 0x75, 0xdc,     // dec edx; jne cold
                  0x48, 0x8b, 0x44, 0x24, 16, // done: mov rax,[rsp+16]
                  0x48, 0x89, 7,              // mov [rdi],rax
                  0x48, 0x83, 0xc4, 24, 0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "owner";
  I.Symbols.front().Size = 6;
  I.Entry = Entry + 6;
  I.addSymbol("owner.cold", I.Entry, 49, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 8u) << C.str();
    EXPECT_TRUE(C.contains(" = arg") && !C.contains("__builtin_trap"))
        << C.str();
  });
}

TEST(X86LinuxKernelSource, ColdFrameReadsTheWholeInheritedWord) {
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x83, 0xec, 0x10, 0xeb, 0, // sub rsp,16; jmp cold
                  0x48, 0x8b, 4, 0x24,             // mov rax,[rsp]
                  0x48, 0x89, 7,                   // mov [rdi],rax
                  0x48, 0x83, 0xc4, 0x10, 0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "owner";
  I.Symbols.front().Size = 6;
  I.Entry = Entry + 6;
  I.addSymbol("owner.cold", I.Entry, 12, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 7u) << C.str();
    EXPECT_TRUE(C.contains(" = arg") &&
                !C.contains("__builtin_return_address") &&
                !C.contains("__builtin_trap"))
        << C.str();
  });
}

TEST(X86LinuxKernelSource, ColdFrameDistinguishesSiblingAndInternalEdges) {
  // je cold; add rsp,N; jmp sibling. Only an external function entry
  // reached at the parent's entry RSP is an independent tail call.
  for (unsigned N : {8u, 16u})
    for (bool Interior : {false, true}) {
      auto I =
          image(Arch::X64, BinaryFormat::ELF,
                {0x48, 0x83, 0xec, 16, 0x74, 6, 0x48, 0x83, 0xc4, uint8_t(N),
                 0xeb, uint8_t(1 + Interior), 0xc3, 0x90, 0xc3});
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.Symbols.front().Name = "sample";
      I.Symbols.front().Size = 12;
      I.addSymbol("sample.cold", Entry + 12, 1, true).Origin =
          NameOrigin::Stated;
      I.addSymbol("sibling", Entry + 13, 2, true).Origin = NameOrigin::Stated;
      markLinkedKernel(I);
      readX86LinuxPatchSites(I);
      MedFunc F;
      F.Entry = Entry + 12;
      auto D = x86LinuxColdFrame(I, F);
      if (!Interior && N == 16)
        EXPECT_EQ(D, 16);
      else
        EXPECT_FALSE(D);
    }
}

TEST(X86LinuxKernelSource, ColdFrameOnlyForwardsTheRequiredSysVStackWord) {
  for (bool Stacked : {false, true}) {
    SCOPED_TRACE(Stacked);
    std::vector<uint8_t> Code = {
        0x41, 0x57, 0x41, 0x89, 0xff, 0xeb, 0, // save r15; r15d=edi; jmp cold
        0x41, 0x56, 0x41, 0x57,                // push r14 (padding); push r15
        0xbf, 1,    0,    0,    0,    0xbe, 2,    0,    0,  0,       // edi,esi
        0xba, 3,    0,    0,    0,    0xb9, 4,    0,    0,  0,       // edx,ecx
        0x41, 0xb8, 5,    0,    0,    0,    0x41, 0xb9, 6,  0, 0, 0, // r8d,r9d
        0xe8, 8,    0,    0,    0,    0x48, 0x83, 0xc4, 16, // call; add rsp,16
        0x41, 0x5f, 0xc3, 0xcc}; // pop r15; ret; int3
    const unsigned Target = Code.size();
    Code.insert(Code.end(), {0x89, 0xf8, 0x01, 0xf0, 0x01, 0xd0, 0x01, 0xc8,
                             0x44, 0x01, 0xc0, 0x44, 0x01, 0xc8});
    if (Stacked)
      Code.insert(Code.end(), {0x03, 0x44, 0x24, 8}); // add eax,[rsp+8]
    Code.push_back(0xc3);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "owner";
    I.Symbols.front().Size = 7;
    I.Entry = Entry + 7;
    I.addSymbol("owner.cold", I.Entry, Target - 8, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("consume", Entry + Target, I.Segments.front().Size - Target,
                true)
        .Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
          EXPECT_FALSE(C.contains("%%r14")) << C.str();
          EXPECT_EQ(C.contains("%%r15"), Stacked) << C.str();
          EXPECT_TRUE(C.contains("consume(1, 2, 3, 4, 5, 6")) << C.str();
          for (const auto &CI : F.CallInfos) {
            if (CI.TargetAddr != Entry + Target)
              continue;
            ASSERT_EQ(CI.Args.size(), Stacked ? 7u : 6u) << C.str();
            if (Stacked)
              EXPECT_NE(CI.Args.back().Kind, MedVar::Unspecified) << C.str();
          }
        },
        Entry + Target);
  }
}

TEST(X86LinuxKernelSource, ColdFramePushesAnIncomingWordForI386Regparm) {
  for (bool Stacked : {true, false}) {
    // The hot owner saves ESI and transfers a new value in it. Its cold
    // continuation pushes EDI above the argument area, then pushes ESI.
    // Only a callee reading [esp+4] requires that second push as arg3.
    std::vector<uint8_t> Code = {0x55, 0x89, 0xe5, 0x56, 0x89, 0xc6, 0xeb, 0,
                                 0x57, 0x56, 0xb8, 1,    0,    0,    0,    0xba,
                                 2,    0,    0,    0,    0xb9, 3,    0,    0,
                                 0,    0xe8, 7,    0,    0,    0,    0x83, 0xc4,
                                 8,    0x5e, 0xc9, 0xc3, 0xcc};
    const unsigned Target = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0, 0x01, 0xc8});
    if (Stacked)
      Code.insert(Code.end(), {0x03, 0x44, 0x24, 4});
    Code.push_back(0xc3);
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = 8;
    I.Entry = Entry + 8;
    I.addSymbol("sample.cold", I.Entry, Target - 9, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("consumer", Entry + Target, I.Segments.front().Size - Target,
                true)
        .Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites &&
                I.X86LinuxSites->ColdParts.contains(I.Entry));
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
          EXPECT_EQ(C.contains("%%esi"), Stacked) << C.str();
          EXPECT_FALSE(C.contains("%%edi")) << C.str();
          for (const auto &CI : F.CallInfos) {
            if (CI.TargetAddr != Entry + Target)
              continue;
            EXPECT_EQ(CI.Args.size(), Stacked ? 4u : 3u) << C.str();
            for (const auto &Arg : CI.Args)
              EXPECT_NE(Arg.Kind, MedVar::Unspecified) << C.str();
          }
        },
        Entry + Target);
  }
}

TEST(X86LinuxKernelSource, ColdFrameReturnsTheParentsSavedWordOnI386) {
  // The parent keeps its pointer in EBX. After a call in the cold
  // part it hands the pointer back in EAX before restoring EBX.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xe5, 0x53, 0x89, 0xc3, 0xeb, 5,    0x89, 0xd8,
                  0x5b, 0xc9, 0xc3, 0x56, 0x89, 0xd8, 0x89, 0xfa, 0x31, 0xc9,
                  0xe8, 3,    0,    0,    0,    0x58, 0xeb, 0xec, 0x01, 0xd0,
                  0x01, 0xc8, 0x03, 0x44, 0x24, 4,    0xc3});
  I.Symbols.front().Name = "sample";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = 13;
  I.Entry = Entry + 13;
  I.addSymbol("sample.cold", I.Entry, 15, true).Origin = NameOrigin::Stated;
  I.addSymbol("consumer", Entry + 28, 9, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  ASSERT_TRUE(x86LinuxColdPart(I, I.Entry));
  checkKernelProjection(
      I,
      [](const MedFunc &, llvm::StringRef C) {
        EXPECT_TRUE(C.contains("consumer(")) << C.str();
        EXPECT_TRUE(C.contains("return ")) << C.str();
        EXPECT_FALSE(C.contains("void sample_cold(")) << C.str();
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      },
      Entry + 28);
}

TEST(X86LinuxKernelSource, ColdFrameBindsForwardedWordsBeforeInheritedEbp) {
  // A private continuation uses the old frame and forwards ESI only
  // through a stack argument. Its C prologue may reuse ESI for arg3.
  // Exercise both a direct operand and a reload of the second word.
  for (bool Reload : {false, true}) {
    std::vector<uint8_t> Code = {0x55, 0x89, 0xe5, 0x56, 0x89, 0xc6, 0xeb,
                                 0,    0x89, 0x45, 0xf0, 0x56, 0x89, 0xf8,
                                 0x89, 0xda, 0x8b, 0x4d, 0xf0};
    if (Reload)
      Code.push_back(0x53); // push ebx
    Code.insert(Code.end(), {0xe8, 6, 0, 0, 0, 0x83, 0xc4,
                             uint8_t(Reload ? 8 : 4), 0x5e, 0xc9, 0xc3});
    const unsigned Target = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0, 0x01, 0xc8, 0x03, 0x44, 0x24,
                             uint8_t(Reload ? 8 : 4), 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 8;
    I.Entry = Entry + 8;
    I.addSymbol("sample.cold", I.Entry, Target - 8, true).Origin =
        NameOrigin::Stated;
    I.addSymbol(Reload ? "proc_dointvec_minmax" : "consumer", Entry + Target, 9,
                true)
        .Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          ASSERT_EQ(F.CallInfos.front().Args.size(), Reload ? 5u : 4u);
          ASSERT_EQ(F.Params.size(), 5u) << C.str();
          EXPECT_EQ(F.Params[2].RegOff, x86reg::RSI);
          EXPECT_EQ(F.Params.back().RegOff, x86reg::RBP);
          EXPECT_FALSE(C.contains("%%esi")) << C.str();
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
        },
        Entry + Target);
  }
}

TEST(X86LinuxKernelSource, ColdLoopForwardsOnlyTheFirstIterationsEntryWord) {
  // An i386 cold piece loops back with the previous call's return value.
  // Only the first iteration inherits the incoming EAX or EDX. The other
  // argument is always reloaded from the parent's frame.
  for (bool InEax : {false, true}) {
    SCOPED_TRACE(InEax);
    const uint8_t Load = InEax ? 0x55 : 0x45;
    const uint8_t Copy = InEax ? 0xc0 : 0xc2;
    std::vector<uint8_t> Code = {
        0x55, 0x89, 0xe5, 0x83, 0xec, 4, 0xeb, 0, // parent frame; jmp cold
        0x8b, Load, 0xfc,                         // mov edx/eax,[ebp-4]
        0xe8, 8, 0, 0, 0,                         // call consumer
        0x89, Copy,                               // mov eax/edx,eax
        0x85, 0xc0, 0x75, 0xf2, 0xc9, 0xc3, // test eax,eax; jne cold; leave;
                                            // ret
        0x01, 0xd0, 0xc3};                  // add eax,edx; ret
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name = "owner";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 8;
    I.Entry = Entry + 8;
    I.addSymbol("owner.cold", I.Entry, 16, true).Origin = NameOrigin::Stated;
    I.addSymbol("consumer", Entry + 24, 3, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          ASSERT_EQ(F.CallInfos.front().Args.size(), 2u);
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
          ASSERT_EQ(F.Params.size(), 2u) << C.str();
          EXPECT_EQ(F.Params.front().RegOff, InEax ? x86reg::RAX : x86reg::RDX);
          EXPECT_EQ(F.Params.back().RegOff, x86reg::RBP);
          const MedVar &V = F.CallInfos.front().Args[InEax ? 0 : 1];
          EXPECT_EQ(V.Kind, MedVar::Reg);
          EXPECT_TRUE(llvm::any_of(F.Blocks, [&](const MedBlock &B) {
            return llvm::any_of(B.Phis, [&](const PhiNode &P) {
              return P.Output == V && P.Args.size() == 2 &&
                     P.Args.front().second != P.Args.back().second;
            });
          }));
        },
        Entry + 24);
  }
}

TEST(X86LinuxKernelSource, ColdFrameFollowsInternalColdEdgesOnI386) {
  // A second hot exit enters the interior and rejoins the first cold
  // block. The push/pop must balance on that path too.
  for (bool Pop : {false, true}) {
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55, 0x89, 0xe5, 0x83, 0xec, 16, 0x74, 3, 0x50, 0xeb, 1,
                    0xc3, uint8_t(Pop ? 0x5a : 0x90), 0xeb, 0xfc});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = 11;
    I.addSymbol("sample.cold", Entry + 11, 4, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    MedFunc F;
    F.Entry = Entry + 11;
    auto D = x86LinuxColdFrame(I, F);
    if (Pop)
      EXPECT_EQ(D, 16);
    else
      EXPECT_FALSE(D);
  }
}

TEST(X86LinuxKernelSource, ColdFrameRespectsTerminalCallContracts) {
  auto I = image(
      Arch::X64, BinaryFormat::ELF,
      {0x48, 0x83, 0xec, 16, 0x74, 5, 0xe8, 1, 0, 0, 0, 0xc3, 0x0f, 0x0b});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "sample";
  I.Symbols.front().Size = 11;
  I.addSymbol("sample.cold", Entry + 11, 1, true).Origin = NameOrigin::Stated;
  I.addSymbol("fortify_panic", Entry + 12, 2, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  readX86LinuxPatchSites(I);
  MedFunc F;
  F.Entry = Entry + 11;
  EXPECT_EQ(x86LinuxColdFrame(I, F), 16);
  I.UserNoReturn[Entry + 12] = false;
  EXPECT_FALSE(x86LinuxColdFrame(I, F));
}

TEST(X86LinuxKernelSource, ColdFrameRejectsCallsAndDifferentParentDepths) {
  // The two hot arms disagree about RSP. A separate CALL to the cold
  // symbol also cannot qualify: it pushes a real return address.
  for (bool Call : {false, true}) {
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0x48, 0x83, 0xec, 0x10, 0x74, 6, uint8_t(Call ? 0x90 : 0x50),
               uint8_t(Call ? 0xe8 : 0xe9), 0, 0, 0, 0, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = 12;
    I.addSymbol("sample.cold", Entry + 12, 1, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    MedFunc F;
    F.Entry = Entry + 12;
    EXPECT_FALSE(x86LinuxColdFrame(I, F));
  }
}

TEST(X86LinuxKernelSource, ColdFrameRequiresAnAgreedIncomingDepth) {
  // push ebp; mov esp,ebp; sub esp,16; je cold; [push eax | nop];
  // jmp cold. Neither the owner's name nor one predecessor is enough.
  for (bool ExtraPush : {false, true}) {
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55, 0x89, 0xe5, 0x83, 0xec, 0x10, 0x74, 3,
                    uint8_t(ExtraPush ? 0x50 : 0x90), 0xeb, 0, 0xc9, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = 11;
    I.addSymbol("sample.cold", Entry + 11, 2, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    MedFunc F;
    F.Entry = Entry + 11;
    F.Name = "sample.cold";
    const auto Depth = x86LinuxColdFrame(I, F);
    if (ExtraPush)
      EXPECT_FALSE(Depth);
    else
      EXPECT_EQ(Depth, 16);
  }
}

TEST(X86LinuxKernelSource, StackCallbackKeepsTheAlternateCallAndRestore) {
  // regparm(3): EAX is the callback, EDX the alternate top. The saved
  // registers are popped on the original stack, never the callback stack.
  for (unsigned Padding : {0u, 7u, 47u}) {
    std::vector<uint8_t> Body{0x55, 0x89, 0xe5, 0x57, 0x89, 0xc7, 0x53,
                              0x89, 0xd3, 0x87, 0xdc, 0xff, 0xd7};
    Body.insert(Body.end(), Padding, 0x90);
    Body.insert(Body.end(), {0x89, 0xdc, 0x5b, 0x5f, 0x5d, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Body));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "call_on_stack";
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.Params.size(), 2u) << C.str();
      EXPECT_TRUE(C.contains("void call_on_stack(")) << C.str();
      EXPECT_EQ(C.count("xchgl %%ebx, %%esp"), 1u) << C.str();
      EXPECT_EQ(C.count("calll *%%edi"), 1u) << C.str();
      EXPECT_EQ(C.count("movl %%ebx, %%esp"), 1u) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, StackCallbackReadsThePhysicalInterruptedStack) {
  // Compare the interrupted stack base with the per-CPU stack. A nested
  // interrupt must invoke the descriptor on its current stack instead.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xe5, 0x57, 0x53, 0x89, 0xe1, 0x89, 0xcb, 0x81,
                  0xe3, 0x00, 0xc0, 0xff, 0xff, 0x64, 0x8b, 0x15, 0x20, 0,
                  0,    0,    0x39, 0xda, 0x74, 0x15, 0x89, 0x0a, 0x8d, 0x9a,
                  0x00, 0x40, 0,    0,    0x8b, 0x78, 0x18, 0x87, 0xdc, 0xff,
                  0xd7, 0x89, 0xdc, 0x5b, 0x5f, 0x5d, 0xc3, 0x8b, 0x50, 0x18,
                  0xff, 0xd2, 0x5b, 0x5f, 0x5d, 0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "__handle_irq";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_EQ(F.Params.size(), 2u) << C.str();
    EXPECT_TRUE(C.contains("void __handle_irq(")) << C.str();
    EXPECT_EQ(C.count("movl %%esp, %0"), 1u) << C.str();
    EXPECT_EQ(C.count("xchgl %%ebx, %%esp"), 1u) << C.str();
    EXPECT_EQ(C.count("calll *%%edi"), 1u) << C.str();
    EXPECT_TRUE(C.contains("if (")) << C.str();
    EXPECT_TRUE(C.contains("void (*)(uint32_t)")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, StackCallbackPreboundInputsAreNotAResult) {
  auto I = image(Arch::X64, BinaryFormat::ELF, {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
  I.Symbols.front().Size = 6;
  I.addSymbol("__common_interrupt", Entry + 6, 1, true).Origin =
      NameOrigin::Stated;
  markLinkedKernel(I);
  Decoder D;
  ASSERT_TRUE(D.init(I));
  auto Low = CFGBuilder().build(I, D, Entry);
  // The carrier planner may have run before the kernel ABI pass. A
  // conflicting carrier width must not authorize the same declaration.
  for (uint16_t Bytes : {4, 8}) {
    std::map<va_t, FixedIntegerCallArguments> Plans;
    Plans[Entry + 6].Parameters = {
        {SourceABICarrierKind::IntegerRegister, x86reg::RDI, 0, 8},
        {SourceABICarrierKind::IntegerRegister, x86reg::RSI, 0, Bytes}};
    LowToMedConverter Converter;
    Converter.setBinaryImage(&I);
    Converter.setSourceReturnProjectionEnabled(true);
    Converter.setCallEntryIntegerArguments(&Plans);
    const auto F = Converter.convert(Low, I.Arch, I.Format);
    unsigned Calls = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ++Calls;
          ASSERT_TRUE(Op.IntegerCallSignature);
          EXPECT_EQ(*Op.IntegerCallSignature, Plans.at(Entry + 6));
          EXPECT_EQ(Op.Output.Size == 0, Bytes == 4);
        }
    EXPECT_EQ(Calls, 1u);
  }
}

TEST(X86LinuxKernelSource, StackCallbackKeepsTheThreeIRQCallsOnRSP) {
  // The in-place route and the switched route use the same three
  // functions. The ABI arguments survive the first call in BX and BP.
  for (bool Intervening : {false, true}) {
    SCOPED_TRACE(Intervening);
    std::vector<uint8_t> Body{0x55, 0x53, 0x48, 0x89, 0xfb, 0x89, 0xf5, 0x4c,
                              0x8b, 0x1f, 0x4d, 0x85, 0xdb, 0x74, 0};
    const size_t Branch = Body.size();
    const char *Names[] = {"irq_enter_rcu", "__common_interrupt",
                           "irq_exit_rcu"};
    std::vector<size_t> Calls;
    const auto Call = [&] {
      Calls.push_back(Body.size());
      Body.insert(Body.end(), {0xe8, 0, 0, 0, 0});
    };
    for (bool Switch : {true, false}) {
      if (Switch)
        Body.insert(Body.end(), {0x49, 0x89, 0x23, 0x4c, 0x89, 0xdc});
      else
        Body[Branch - 1] = uint8_t(Body.size() - Branch);
      Call();
      Body.insert(Body.end(), {0x48, 0x89, 0xee, 0x48, 0x89, 0xdf});
      Call();
      if (Intervening && Switch)
        Body.insert(Body.end(), {0xc7, 3, 7, 0, 0, 0});
      Call();
      if (Switch)
        Body.push_back(0x5c);
      Body.insert(Body.end(), {0x5b, 0x5d, 0xc3});
    }
    const auto End = Body.size();
    Body.insert(Body.end(), {0xc3, 0xc3, 0xc3});
    for (size_t K = 0; K < Calls.size(); ++K)
      llvm::support::endian::write32le(Body.data() + Calls[K] + 1,
                                       End + K % 3 - Calls[K] - 5);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Body));
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "common_interrupt";
    I.Symbols.front().Size = End;
    for (size_t K = 0; K < 3; ++K)
      I.addSymbol(Names[K], Entry + End + K, 1, true).Origin =
          NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_TRUE(F.ReturnsNoValue) << C.str();
      if (Intervening) {
        EXPECT_FALSE(C.contains("popq %%rsp")) << C.str();
        EXPECT_TRUE(C.contains(" = 7;")) << C.str();
        return;
      }
      EXPECT_TRUE(C.contains("void __common_interrupt(uint64_t, uint32_t)"))
          << C.str();
      EXPECT_EQ(C.count("movq %%rsp, (%%r11)"), 1u) << C.str();
      EXPECT_EQ(C.count("movq %%r11, %%rsp"), 1u) << C.str();
      EXPECT_EQ(C.count("popq %%rsp"), 1u) << C.str();
      for (auto Name : Names) {
        EXPECT_EQ(C.count(std::string("callq ") + Name), 1u) << C.str();
        EXPECT_GE(C.count(std::string(Name) + "("), 2u) << C.str();
      }
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, StackCallbackCallersKeepVoidAndTheUnwindSlot) {
  // The stack top is in EDX. A push followed by a store of ESP is not
  // an address-of expression when the other stack needs the unwind link.
  for (bool Soft : {false, true}) {
    SCOPED_TRACE(Soft);
    std::vector<uint8_t> Body;
    if (Soft) {
      Body = {0x55, 0xb8, 1,    2, 3,    4,    0x64, 0x8b, 0x15,
              0x40, 0,    0,    0, 0x81, 0xc2, 0,    0x10, 0,
              0,    0x89, 0xa2, 0, 0xf0, 0xff, 0xff, 0x89, 0xe5,
              0xe8, 2,    0,    0, 0,    0x5d, 0xc3};
    } else {
      // The second exit leaves a scratch value in EAX; the first leaves
      // the clobber of __handle_irq(desc, regs). Neither is a result.
      Body = {0x85, 0xc0, 0x74, 6, 0xe8, 7, 0, 0,
              0,    0xc3, 0xb8, 7, 0,    0, 0, 0xc3};
    }
    const size_t Offset = Body.size();
    Body.push_back(0xc3);
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Body));
    I.Symbols.front().Size = Offset;
    I.Symbols.front().Name =
        Soft ? "do_softirq_own_stack" : "__common_interrupt";
    I.Symbols.front().Origin = NameOrigin::Stated;
    auto S = Symbol::makeFunc(Entry + Offset, 1);
    S.Name = Soft ? "call_on_stack" : "__handle_irq";
    S.Origin = NameOrigin::Stated;
    I.Symbols.push_back(S);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_TRUE(F.ReturnsNoValue) << C.str();
      EXPECT_TRUE(C.contains(Soft ? "void do_softirq_own_stack("
                                  : "void __common_interrupt("))
          << C.str();
      EXPECT_TRUE(
          C.contains(Soft ? "void call_on_stack(" : "void __handle_irq("))
          << C.str();
      EXPECT_EQ(C.count("movl %%esp, %0"), Soft ? 1u : 0u) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, StackCallbackCannotConsumeAnInterveningStore) {
  // The store to [esp] after CALL is not padding. The name alone cannot
  // authorize folding this sequence into a stack callback.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x55, 0x89, 0xe5, 0x57, 0x89, 0xc7, 0x53, 0x89, 0xd3, 0x87, 0xdc,
             0xff, 0xd7, 0x89, 0x04, 0x24, 0x89, 0xdc, 0x5b, 0x5f, 0x5d, 0xc3});
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Name = "call_on_stack";
  markLinkedKernel(I);
  for (unsigned Mode : {0u, 1u, 2u}) {
    llvm::LLVMContext Ctx;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.SourceProjection = true;
    O.LiftMode = Mode != 0;
    O.RetainLLVMSourceObservations = O.LiftMode;
    O.NoOpt = Mode == 2;
    O.OnlyFunctionEntries.insert(I.Entry);
    auto R = Pipeline().run(I, Ctx, O);
    EXPECT_FALSE(R.Success);
    EXPECT_NE(R.Error.find("no proved stack restoration"), std::string::npos)
        << R.Error;
  }
}

TEST(X86LinuxKernelSource, SegmentedPairKeepsTheUnlockedWriteCycle) {
  for (uint8_t Segment : {0x64, 0x65}) {
    SCOPED_TRACE(unsigned(Segment));
    // Save the two nonvolatile inputs; retry until EDX:EAX matches.
    // The address stays in ESI even if the compare changes EAX.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x56, 0x53, 0x89, 0xc6, 0x89, 0xd3, Segment, 0x0f, 0xc7,
                    0x0e, 0x75, 0xfa, 0x01, 0xd0, 0x5b, 0x5e, 0xc3});
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
      EXPECT_EQ(C.count("cmpxchg8b "), 1u) << C.str();
      EXPECT_TRUE(
          C.contains(Segment == 0x64 ? "cmpxchg8b %%fs:" : "cmpxchg8b %%gs:"))
          << C.str();
      EXPECT_FALSE(C.contains("lock cmpxchg8b")) << C.str();
      EXPECT_FALSE(C.contains("__atomic_compare_exchange")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, SegmentedPairDisplacementIsNotAnImagePointer) {
  // The same ESI-based retry loop, with the displacement inside a low
  // per-CPU section. The segment base must be added by the hardware once.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x56, 0x53, 0x89, 0xc6, 0x89, 0xd3, 0x64, 0x0f, 0xc7, 0x4e,
                  40, 0x75, 0xf9, 0x01, 0xd0, 0x5b, 0x5e, 0xc3});
  Segment Data;
  Data.VA = 0;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.resize(64);
  Data.Size = Data.FileSz = Data.Data.size();
  I.Segments.insert(I.Segments.begin(), std::move(Data));
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
    EXPECT_EQ(C.count("cmpxchg8b %%fs:"), 1u) << C.str();
    EXPECT_TRUE(C.contains("0x28") || C.contains("40")) << C.str();
    EXPECT_FALSE(C.contains("unk_")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, SegmentIndexScaleIsNotAnImagePointer) {
  for (bool Wide : {true, false}) {
    SCOPED_TRACE(Wide);
    // The per-CPU segment begins at zero. Both the scale and displacement
    // overlap ordinary image data: mov eax, gs:[rdi*8+40] or fs:[eax*8+40].
    auto I =
        image(Wide ? Arch::X64 : Arch::X86, BinaryFormat::ELF,
              {static_cast<uint8_t>(Wide ? 0x65 : 0x64), 0x8b, 0x04,
               static_cast<uint8_t>(Wide ? 0xfd : 0xc5), 40, 0, 0, 0, 0xc3});
    Segment Data;
    Data.VA = 0;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(64);
    Data.Size = Data.FileSz = Data.Data.size();
    I.Segments.insert(I.Segments.begin(), std::move(Data));
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
      EXPECT_TRUE(C.contains(Wide ? "gs" : "fs")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
      EXPECT_TRUE(C.contains("0x28") || C.contains("40")) << C.str();
      EXPECT_FALSE(C.contains("unk_")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource,
     ProfileCallThroughReturnThunkKeepsIncomingRegisters) {
  // call probe; mov eax,edi; add eax,1; ret; probe: jmp thunk; thunk: ret
  for (bool PlainReturn : {true, false}) {
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0xe8, 6, 0, 0, 0, 0x89, 0xf8, 0x83, 0xc0, 1, 0xc3, 0xe9, 0,
                    0, 0, 0, 0xc3, 0, 0});
    if (!PlainReturn)
      I.Segments.front().Data[16] = 0xc2;
    I.Symbols.front().Size = 11;
    I.Symbols.push_back(Symbol::makeFunc(Entry + 11, 5));
    I.Symbols.back().Name = "probe";
    I.Symbols.push_back(Symbol::makeFunc(Entry + 16, 3));
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_TRUE(Text.contains("probe")) << Text.str();
      if (!F.CallInfos.empty()) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &CI = F.CallInfos.front();
        EXPECT_EQ(CI.TargetAddr, Entry + 11);
        EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].PreservesCallerSaved,
                  PlainReturn);
      }
      if (PlainReturn) {
        EXPECT_TRUE(Text.contains("arg0")) << Text.str();
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, ForwardedRegparmPairKeepsBothOriginalWords) {
  // Pass an incoming 64-bit value as the second argument: ECX <- EDX,
  // EDX <- EAX. Neither incoming register has another arithmetic use.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xd1, 0x89, 0xc2, 0xb8, 7,    0,
                  0,    0,    0x89, 0xe5, 0xe8, 2,    0,    0,
                  0,    0x5d, 0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 19;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 19, 5));
  I.Symbols.back().Name = "consume_words";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      ASSERT_EQ(F.Params.size(), 2u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 3u);
      EXPECT_EQ(F.Params[0].RegOff, Args[1].RegOff);
      EXPECT_EQ(F.Params[1].RegOff, Args[2].RegOff);
      EXPECT_NE(F.Params[0].RegOff, F.Params[1].RegOff);
    }
    EXPECT_TRUE(Text.contains("consume_words(7, ")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, CallbackSetupStopsAtPredecessorCall) {
  for (bool Setup : {false, true}) {
    SCOPED_TRACE(Setup);
    // The predicate happens to preserve RDI, but the setup for that call
    // is not a setup for the guarded callback. A new write after it is.
    std::vector<uint8_t> Code = {
        0x53, 0x48, 0x89, 0xfb,     // push rbx; mov rbx,rdi
        0x48, 0x8b, 0x3f,           // mov rdi,[rdi]
        0xe8, 0,    0,    0,    0}; // call predicate
    const size_t After = Code.size();
    if (Setup)
      Code.insert(Code.end(), {0xbf, 0x45, 0x23, 0, 0}); // mov edi,0x2345
    Code.insert(Code.end(),
                {0x85, 0xc0, 0x75, 6,      // test eax,eax; jne done
                 0x48, 0x8b, 0x43, 8,      // mov rax,[rbx+8]
                 0xff, 0xd0,               // call rax
                 0x31, 0xc0, 0x5b, 0xc3}); // xor eax,eax; pop rbx; ret
    const size_t End = Code.size();
    llvm::support::endian::write32le(Code.data() + After - 4, End - After);
    Code.insert(Code.end(), {0x8b, 0x07, 0xc3}); // mov eax,[rdi]; ret
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = End;
    I.addSymbol("predicate", Entry + End, 3, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const auto It = llvm::find_if(
          F.CallInfos, [](const auto &CI) { return CI.IsIndirect; });
      ASSERT_NE(It, F.CallInfos.end()) << C.str();
      EXPECT_EQ(It->Args.size(), Setup ? 1u : 0u) << C.str();
      EXPECT_EQ(C.contains("0x2345") || C.contains("9029"), Setup) << C.str();
      EXPECT_EQ(C.contains("))()"), !Setup) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, CallbackLoopDoesNotForwardCallClobbers) {
  for (bool Setup : {false, true}) {
    SCOPED_TRACE(Setup);
    // Walk a null-checked vector of callbacks after a call. On the loop
    // backedge RDI is either unchanged or clobbered by a previous callback.
    std::vector<uint8_t> Code = {
        0x53, 0x48, 0x89, 0xfb,     // push rbx; mov rbx,rdi
        0xe8, 0,    0,    0,    0}; // call prepare
    const size_t Loop = Code.size();
    if (Setup)
      Code.insert(Code.end(), {0xbf, 0x45, 0x23, 0, 0}); // mov edi,0x2345
    Code.insert(Code.end(), {0x48, 0x8b, 0x03,           // mov rax,[rbx]
                             0x48, 0x85, 0xc0,           // test rax,rax
                             0x74, 2,    0xff, 0xd0,     // je skip; call rax
                             0x48, 0x83, 0xc3, 8,        // add rbx,8
                             0x48, 0x83, 0x3b, 0xff,     // cmp [rbx],-1
                             0x75, 0});                  // jne loop
    Code.back() = uint8_t(Loop - Code.size());
    Code.insert(Code.end(), {0x31, 0xc0, 0x5b, 0xc3});
    const size_t Prepare = Code.size();
    llvm::support::endian::write32le(Code.data() + Loop - 4, Prepare - Loop);
    Code.insert(Code.end(), {0x31, 0xc0, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Prepare;
    I.addSymbol("prepare", Entry + Prepare, 3, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const auto It = llvm::find_if(
          F.CallInfos, [](const auto &CI) { return CI.IsIndirect; });
      ASSERT_NE(It, F.CallInfos.end()) << C.str();
      EXPECT_EQ(It->Args.size(), Setup ? 1u : 0u) << C.str();
      EXPECT_EQ(C.contains("0x2345") || C.contains("9029"), Setup) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource,
     I386OmittedForwarderKeepsSecondWordAfterWideSibling) {
  using limits::pipeline::kPipelineCallAbiMaxTransitiveCalleeReads;
  struct Case {
    bool Guard, Overwrite, Wrapper;
    bool Shift = false;
  };
  for (auto [Guard, Overwrite, Wrapper, Shift] :
       {Case{false, false, false}, Case{true, false, false},
        Case{false, true, false}, Case{true, true, false},
        Case{true, false, true}, Case{true, false, false, true}}) {
    SCOPED_TRACE(Shift);
    SCOPED_TRACE(Wrapper);
    SCOPED_TRACE(Guard);
    SCOPED_TRACE(Overwrite);
    std::vector<uint8_t> Code;
    auto Call = [&] {
      Code.insert(Code.end(), {0xe8, 0, 0, 0, 0});
      return Code.size();
    };
    auto Bind = [&](size_t After) {
      llvm::support::endian::write32le(Code.data() + After - 4,
                                       Code.size() - After);
    };
    const auto First = Call();
    const auto Sibling = Shift ? Call() : 0;
    // ECX is scratch. Once the relay's arity is known the recovered
    // register count must describe only the operands that survived.
    if (!Guard && !Overwrite)
      Code.insert(Code.end(), {0xb9, 3, 0, 0, 0});   // mov ecx,3
    Code.insert(Code.end(), {0xba, 0x45, 0x23, 0, 0, // mov edx,0x2345
                             0xb8, 7, 0, 0, 0});     // mov eax,7
    const auto Second = Call();
    Code.push_back(0xc3);
    const auto Wide = Code.size();
    Bind(First);
    std::vector<size_t> Calls;
    for (size_t K = 0; K < kPipelineCallAbiMaxTransitiveCalleeReads; ++K)
      Calls.push_back(Call());
    Code.push_back(0xc3);
    const auto Leaves = Code.size();
    for (size_t After : Calls) {
      Bind(After);
      Code.insert(Code.end(), {0x31, 0xc0, 0xc3}); // xor eax,eax; ret
    }
    const auto MoveToThird = [&] {
      Code.insert(Code.end(), {0x89, 0xd1,         // mov ecx,edx
                               0xba, 1, 0, 0, 0}); // mov edx,1
    };
    const auto Alternate = Code.size();
    if (Shift) {
      Bind(Sibling);
      MoveToThird();
      Call();
      Code.push_back(0xc3);
    }
    const auto Relay = Code.size();
    Bind(Second);
    // The initial local prefix is either empty or just EAX.
    if (Guard)
      Code.insert(Code.end(), {0x85, 0xc0, 0x74, 0}); // test eax,eax; je ret
    const auto Branch = Code.size();
    if (Overwrite)
      Code.insert(Code.end(), {0xba, 9, 0, 0, 0});
    if (Wrapper)
      Code.insert(Code.end(), {0x89, 0xd0}); // mov eax,edx
    if (Shift)
      MoveToThird();
    const auto Last = Call();
    if (Guard)
      Code[Branch - 1] = Code.size() - Branch;
    Code.push_back(0xc3);
    const auto Inner = Code.size();
    Bind(Last);
    if (Shift) {
      // Two callers hand off a third word. Only the first two register
      // words are read locally; the third moves to another consumer.
      Bind(Relay - 1);
      Code.insert(Code.end(), {0x01, 0xd0,   // add eax,edx
                               0x74, 9,      // je ret
                               0x89, 0xc8,   // mov eax,ecx
                               0x31, 0xc9}); // xor ecx,ecx
      const auto Next = Call();
      Code.push_back(0xc3);
      Bind(Next);
    }
    if (Wrapper) {
      // This extra body forwards EAX but never reads it locally. Treating
      // its empty prefix as an arity of zero loses the caller's EDX.
      Code.insert(Code.end(), {0x31, 0xd2}); // xor edx,edx
      const auto Next = Call();
      Code.push_back(0xc3);
      Bind(Next);
    }
    const auto Consumer = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0, 0xc3}); // add eax,edx; ret
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Wide;
    I.addSymbol("wide", Entry + Wide, Leaves - Wide, true);
    for (size_t K = 0; K < Calls.size(); ++K)
      I.addSymbol("leaf_" + std::to_string(K), Entry + Leaves + 3 * K, 3, true);
    I.addSymbol("relay", Entry + Relay, Inner - Relay, true);
    if (Shift)
      I.addSymbol("alternate", Entry + Alternate, Relay - Alternate, true);
    if (Wrapper || Shift)
      I.addSymbol("wrapper", Entry + Inner, Consumer - Inner, true);
    I.addSymbol("inner", Entry + Consumer, 3, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const auto It = llvm::find_if(F.CallInfos, [&](const auto &CI) {
        return CI.TargetAddr == Entry + Relay;
      });
      ASSERT_NE(It, F.CallInfos.end()) << C.str();
      EXPECT_EQ(It->Args.size(), Overwrite ? 1u : 2u) << C.str();
      EXPECT_EQ(It->IntegerRegisterArgCount, Overwrite ? 1 : 2) << C.str();
      EXPECT_EQ(C.contains("0x2345") || C.contains("9029"), !Overwrite)
          << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386ForwardedEcxStaysBeforeOutgoingStackWords) {
  // A wrapper pushes the incoming ECX, then loads new arguments
  // into EDX and ECX. Its consumer forwards two register inputs
  // unchanged. Only the innermost body uses those registers directly.
  std::vector<uint8_t> Code;
  auto Append = [&](std::initializer_list<uint8_t> Bytes) {
    Code.insert(Code.end(), Bytes);
  };
  Append({0x6a, 6,    0x6a, 5, 0x6a, 4, 0xb8, 1,    0,  0,
          0,    0xba, 2,    0, 0,    0, 0xb9, 3,    0,  0,
          0,    0xe8, 4,    0, 0,    0, 0x83, 0xc4, 12, 0xc3});
  auto Wrapper = Code.size();
  Append({0x55, 0x89, 0xe5, 0x01, 0xd0,    // add eax,edx
          0x51, 0xff, 0x75, 16,   0x6a, 7, // push ecx; push [ebp+16]; push 7
          0x8b, 0x4d, 12,   0x8b, 0x55, 8, // mov ecx,[ebp+12]; mov edx,[ebp+8]
          0xe8, 2,    0,    0,    0,    0xc9, 0xc3});
  auto Relay = Code.size();
  Append({0x55, 0x89, 0xe5, 0x03, 0x45, 8, 0x03, 0x45, 12, 0x03, 0x45, 16, 0xe8,
          2, 0, 0, 0, 0xc9, 0xc3});
  auto Leaf = Code.size();
  Append({0x01, 0xd0, 0x01, 0xc8, 0xc3});
  auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
  I.Symbols.front().Size = Wrapper;
  I.addSymbol("wrapper", Entry + Wrapper, Relay - Wrapper, true);
  I.addSymbol("relay", Entry + Relay, Leaf - Relay, true);
  I.addSymbol("leaf", Entry + Leaf, 5, true);
  markLinkedKernel(I);
  for (unsigned Mode : {0u, 1u, 2u}) {
    SCOPED_TRACE(Mode);
    llvm::LLVMContext Ctx;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.SourceProjection = true;
    O.LiftMode = Mode != 0;
    O.NoOpt = Mode == 2;
    for (auto &S : I.Symbols)
      O.OnlyFunctionEntries.insert(S.Addr);
    auto R = Pipeline().run(I, Ctx, O);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 4u);
    const auto F = llvm::find_if(
        R.MedFuncs, [](const auto &F) { return F.Entry == Entry; });
    ASSERT_NE(F, R.MedFuncs.end());
    ASSERT_EQ(F->CallInfos.size(), 1u);
    const auto &Call = F->CallInfos.front();
    EXPECT_EQ(Call.IntegerRegisterArgCount, 3);
    ASSERT_EQ(Call.Args.size(), 6u);
    for (unsigned J = 0; J < 6; ++J) {
      EXPECT_TRUE(Call.Args[J].isConst());
      EXPECT_EQ(Call.Args[J].ConstVal, J + 1);
    }
  }
}

TEST(X86LinuxKernelSource, I386DescriptorStoreKeepsRegisterArguments) {
  // A store of the selector can be scheduled between the writes of
  // two arguments and the load of the third. It is not another call.
  for (uint8_t ModRM : {0x45, 0x4d}) {
    SCOPED_TRACE(unsigned(ModRM));
    std::vector<uint8_t> Code{
        0x55, 0x89, 0xe5,  0x83, 0xec, 8,    0xe8, 0x17, 0, 0, 0, // prior call
        0xba, 0x35, 0x12,  0,    0, // mov edx,0x1235
        0x8d, 0x45, 0xfc,           // lea eax,[ebp-4]
        0x0f, 0,    ModRM, 0xf8,    // sldt/str [ebp-8]
        0x0f, 0xb7, 0x4d,  0xf8,    // movzx ecx,word ptr [ebp-8]
        0xe8, 3,    0,     0,    0,    0xc9, 0xc3,
        0xc3,                           // prior
        0x01, 0xd0, 0x01,  0xc8, 0xc3}; // consume all three
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = 34;
    I.addSymbol("before", Entry + 34, 1, true);
    I.addSymbol("consume", Entry + 35, 5, true);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
          const auto &CI = F.CallInfos.back();
          ASSERT_EQ(CI.Args.size(), 3u) << C.str();
          EXPECT_TRUE(CI.Args[1].isConst()) << C.str();
          EXPECT_EQ(CI.Args[1].ConstVal, 0x1235u);
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
        },
        Entry + 35);
  }
}

TEST(X86LinuxKernelSource, DescriptorStoreIsStillAStackBarrier) {
  for (auto Id : {Intrinsic::Sldt, Intrinsic::Str, Intrinsic::Smsw,
                  Intrinsic::Sgdt, Intrinsic::Sidt, Intrinsic::X86Sgdt16,
                  Intrinsic::X86Sidt16, Intrinsic::Lldt}) {
    SCOPED_TRACE(static_cast<unsigned>(Id));
    MedOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.addInput(MedVar::makeConst(static_cast<uint64_t>(Id), 2));
    Op.addInput(MedVar::makeConst(512, 8));
    EXPECT_TRUE(endsCallArgumentSetup(Op));
    EXPECT_EQ(endsCallArgumentSetup(Op, true), Id == Intrinsic::Lldt);
    Op.DoesNotReturn = true;
    EXPECT_TRUE(endsCallArgumentSetup(Op, true));
    Op.DoesNotReturn = false;
    Op.Inputs[1].Size = 4;
    EXPECT_TRUE(endsCallArgumentSetup(Op, true));
  }
}

TEST(X86LinuxKernelSource, I386FoldedViewKeepsTheWideConstantArgument) {
  // The call consumes EDX and the successor reads DL. Constant
  // propagation must not turn the synchronized byte into the argument.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xba, 0x45, 0x23, 0,    0, // mov edx,0x2345
                  0xb8, 7,    0,    0,    0, // mov eax,7
                  0xe8, 8,    0,    0,    0, // call consumer
                  0x85, 0xc0, 0x74, 3,       // test eax,eax; jz ret
                  0x0f, 0xb6, 0xc2, 0xc3,    // movzx eax,dl; ret
                  0x01, 0xd0, 0xc3});        // add eax,edx; ret
  I.Symbols.front().Size = 23;
  I.addSymbol("consumer", Entry + 23, 3, true);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 2u) << C.str();
    EXPECT_EQ(Args[1].Size, 4u) << C.str();
    EXPECT_EQ(Args[1].ConstVal, 0x2345u);
  });
}

TEST(X86LinuxKernelSource, I386OmittedRestoredWordPrecedesStackArguments) {
  // The wide sibling exhausts the transitive read budget. The relay's
  // consumer reads ECX without modifying it. Its later CL use causes a
  // synthetic byte sync at the restore, not a second argument setup.
  using limits::pipeline::kPipelineCallAbiMaxTransitiveCalleeReads;
  for (bool Restore : {false, true}) {
    SCOPED_TRACE(Restore);
    std::vector<uint8_t> Code = {0xe8, 0,   0, 0, 0, // call wide
                                 0x6a, 17,           // push 17
                                 0xb8, 7,   0, 0, 0, // mov eax,7
                                 0xba, 11,  0, 0, 0, // mov edx,11
                                 0xb9, 13,  0, 0, 0, // mov ecx,13
                                 0xe8, 2,   0, 0, 0,
                                 0x59, 0xc3}; // call relay; pop ecx; ret
    const auto Relay = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0,          // add eax,edx
                             0x03, 0x44, 0x24, 4, // add eax,[esp+4]
                             0x89, 0xca,          // mov edx,ecx
                             0xb9, 3, 0, 0, 0,    // mov ecx,3
                             0x01, 0xc8});        // add eax,ecx
    if (Restore)
      Code.insert(Code.end(), {0x89, 0xd1});      // mov ecx,edx
    Code.insert(Code.end(), {0xba, 5, 0, 0, 0,    // mov edx,5
                             0xe8, 7, 0, 0, 0,    // call consume
                             0x85, 0xc0, 0x74, 2, // test eax,eax; jz ret
                             0xd3, 0xe0, 0xc3});  // shl eax,cl; ret
    const auto Consume = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0, 0x01, 0xc8, 0xc3});
    const auto Wide = Code.size();
    llvm::support::endian::write32le(Code.data() + 1, Wide - 5);
    for (size_t K = 0; K < kPipelineCallAbiMaxTransitiveCalleeReads; ++K)
      Code.insert(Code.end(), {0xe8, 0, 0, 0, 0});
    Code.push_back(0xc3);
    const auto Leaves = Code.size();
    for (size_t P = Wide; P < Leaves - 1; P += 5) {
      llvm::support::endian::write32le(Code.data() + P + 1,
                                       Code.size() - P - 5);
      Code.insert(Code.end(), {0x31, 0xc0, 0xc3});
    }
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Relay;
    I.addSymbol("relay", Entry + Relay, Consume - Relay, true);
    I.addSymbol("consume", Entry + Consume, Wide - Consume, true);
    I.addSymbol("wide", Entry + Wide, Leaves - Wide, true);
    for (size_t K = 0; K < kPipelineCallAbiMaxTransitiveCalleeReads; ++K)
      I.addSymbol("leaf_" + std::to_string(K), Entry + Leaves + K * 3, 3, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const auto It = llvm::find_if(F.CallInfos, [&](const auto &CI) {
        return CI.TargetAddr == Entry + Relay;
      });
      ASSERT_NE(It, F.CallInfos.end()) << C.str();
      ASSERT_EQ(It->Args.size(), Restore ? 4u : 3u) << C.str();
      EXPECT_EQ(It->IntegerRegisterArgCount, Restore ? 3 : 2);
      if (Restore)
        EXPECT_EQ(It->Args[2].ConstVal, 13u);
      EXPECT_EQ(It->Args.back().ConstVal, 17u);
    });
  }
}

TEST(X86LinuxKernelSource, I386ShiftedByteDoesNotConsumeOldUpperLanes) {
  // setne cl preserves ECX[31:8]. Shift it into bit 7, OR into EDX,
  // and store only DL. A full store (or observing the carry) does use
  // the incoming ECX and must keep all three regparm positions.
  for (unsigned K : {0u, 1u, 2u}) {
    SCOPED_TRACE(K);
    std::vector<uint8_t> Code = {0x0f, 0xb6, 0x10,  // movzx edx,byte ptr [eax]
                                 0x80, 0xfa, 1,     // cmp dl,1
                                 0x0f, 0x95, 0xc1,  // setne cl
                                 0xc1, 0xe1, 7,     // shl ecx,7
                                 0x83, 0xe2, 0x7f,  // and edx,127
                                 0x09, 0xca,        // or edx,ecx
                                 0x8b, 0x48, 4,     // mov ecx,[eax+4]
                                 0x88, 0x10,        // mov [eax],dl
                                 0x0f, 0xb7, 0x11,  // movzx edx,word ptr [ecx]
                                 0x01, 0xd0, 0xc3}; // add eax,edx; ret
    if (K == 1)
      Code[20] = 0x89; // mov [eax],edx
    if (K == 2)
      Code.insert(Code.begin() + 12, {0x0f, 0x92, 0x40, 8}); // setc [eax+8]
    auto Body = image(Arch::X86, BinaryFormat::ELF, Code);
    checkKernelProjection(Body, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.Params.size(), K ? 3u : 1u) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
    Code.insert(Code.begin(), {0xe8, 1, 0, 0, 0, 0xc3});
    auto Caller = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    Caller.Symbols.front().Size = 6;
    Caller.addSymbol("pack", Entry + 6, Caller.Segments.front().Size - 6, true);
    checkKernelProjection(Caller, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), K ? 3u : 1u) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, TimeResultKeepsI386HighWord) {
  // The selected caller reads only the high half. There is no selected
  // definition from which to infer a pair, or argument setup for ktime_get.
  for (const char *Name :
       {"ktime_get", "ktime_get_raw", "ktime_get_seconds",
        "ktime_get_real_seconds", "ktime_get_with_offset",
        "ktime_get_coarse_with_offset", "rtc_tm_to_time64"}) {
    SCOPED_TRACE(Name);
    const bool OneArg = llvm::StringRef(Name).ends_with("_offset") ||
                        llvm::StringRef(Name) == "rtc_tm_to_time64";
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xe8, 3, 0, 0, 0, 0x89, 0xd0, 0xc3, 0xb8, 7, 0, 0, 0, 0xba,
                    13, 0, 0, 0, 0xc3});
    if (OneArg)
      I.Segments.front().Data[8] = 0x05; // add eax,7 instead of mov eax,7
    I.Symbols.front().Size = 8;
    I.addSymbol(Name, Entry + 8, 11, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
      EXPECT_EQ(CI.Args.size(), OneArg ? 1u : 0u);
      EXPECT_TRUE(Text.contains(Name)) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
    I.Symbols.back().Name += ".unrelated";
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
  }
}

TEST(X86LinuxKernelSource, I386SinglePointerPairUsesProvenPhysicalWidth) {
  for (const char *Name :
       {"__sock_gen_cookie", "__percpu_counter_sum", "__delayacct_blkio_ticks",
        "netif_skb_features", "resource_alignment"}) {
    SCOPED_TRACE(Name);
    // call helper; mov eax,edx; ret. The low half is dead here.
    auto I = image(
        Arch::X86, BinaryFormat::ELF,
        {0xe8, 3, 0, 0, 0, 0x89, 0xd0, 0xc3, 0x8b, 0x50, 4, 0x8b, 0, 0xc3});
    I.Symbols.front().Size = 8;
    I.addSymbol(Name, Entry + 8, 6, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    if (llvm::StringRef(Name) == "resource_alignment") {
      EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
      auto &Phys = I.addSymbol("phys_initrd_start", Entry + 64, 4, false);
      Phys.Origin = NameOrigin::Stated;
      EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
      Phys.Size = 8;
    }
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
      EXPECT_EQ(CI.Args.size(), 1u);
      EXPECT_TRUE(Text.contains(Name)) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
    I.BytePatchRanges.emplace_back(Entry + 8, 1);
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
  }
}

static void registerReadCallback(BinaryImage &I) {
  I.Symbols.front().Name = "bpf_read_value";
  I.Symbols.front().Origin = NameOrigin::Stated;
  Segment Data;
  Data.VA = Entry + 0x1000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.resize(64);
  Data.Size = Data.FileSz = Data.Data.size();
  llvm::support::endian::write32le(Data.Data.data(), Entry);
  I.addSymbol("bpf_read_value_proto", Data.VA, Data.Size, false).Origin =
      NameOrigin::Stated;
  I.Segments.push_back(std::move(Data));
}

TEST(X86LinuxKernelSource, RegisteredCallbackNeedsBothReturnWords) {
  // The helper is reached through a registration rather than a direct call.
  // A high-word definition alone cannot establish a 64-bit interface.
  for (bool Wide : {false, true}) {
    auto I =
        image(Arch::X86, BinaryFormat::ELF, {0x8b, 0x50, 4, 0x8b, 0, 0xc3});
    if (!Wide) {
      auto &B = I.Segments.front().Data;
      B[0] = B[1] = B[2] = 0x90;
    }
    registerReadCallback(I);
    auto Check = [&](bool ExpectPair) {
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        ASSERT_TRUE(F.ReturnType);
        EXPECT_EQ(F.ReturnType->Size, ExpectPair ? 8u : 4u) << C.str();
        EXPECT_EQ(C.contains("int64_t bpf_read_value("), ExpectPair) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    };
    Check(Wide);
    I.BytePatchRanges.emplace_back(I.Segments.back().VA, 4);
    Check(false);
    I.BytePatchRanges.clear();
    I.Symbols.back().Name = "bpf_another_value_proto";
    Check(false);
  }
}

TEST(X86LinuxKernelSource, I386PairSurvivesSplitEpilogue) {
  // A null input returns zero. Otherwise both exits forward EDX:EAX,
  // including the one after the verified save/call/restore thunk.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x74, 16,   0xe8, 16,   0,    0,    0,    0x85,
                  0xc0, 0x74, 1,    0xc3, 0xe8, 12,   0,    0,    0,    0xc3,
                  0x31, 0xc0, 0x31, 0xd2, 0xc3, 0x8b, 0x50, 4,    0x8b, 0,
                  0xc3, 0xe9, 0,    0,    0,    0,    0x50, 0x51, 0x52, 0xe8,
                  4,    0,    0,    0,    0x5a, 0x59, 0x58, 0xc3, 0xc3});
  I.Symbols.front().Size = 25;
  registerReadCallback(I);
  I.addSymbol("__sock_gen_cookie", Entry + 25, 6, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("__SCT__preempt_schedule", Entry + 31, 5, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("preempt_schedule", Entry + 48, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
    EXPECT_TRUE(C.contains("__sock_gen_cookie(")) << C.str();
    EXPECT_TRUE(C.contains("__SCT__preempt_schedule(")) << C.str();
    EXPECT_FALSE(C.contains("return (uint64_t)((uint32_t)(")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, SavingBothCookieWordsDoesNotReturnTheLowOne) {
  // The saved buffer crosses a one-pointer call and receives both words.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x53, 0x89, 0xd3, 0xe8, 7,    0,    0, 0,    0x89, 3,   0x89,
                  0x53, 4,    0x5b, 0xc3, 0x8b, 0x50, 4, 0x8b, 0,    0xc3});
  I.Symbols.front().Size = 15;
  I.Symbols.front().Name = "sock_diag_save_cookie";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.addSymbol("__sock_gen_cookie", Entry + 15, 6, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_EQ(F.Params.size(), 2u);
    EXPECT_TRUE(C.contains("void sock_diag_save_cookie(")) << C.str();
    EXPECT_TRUE(C.contains("__sock_gen_cookie(")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386PairTimeConversionForwardsBothWords) {
  // call clock; call convert; mov eax,edx; ret. Neither a separate read
  // of the first high word nor a live second low word is required.
  for (const char *Name :
       {"jiffies_64_to_clock_t", "jiffies64_to_nsecs", "jiffies64_to_msecs",
        "nsecs_to_jiffies64", "nsec_to_clock_t"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xe8, 8,    0,    0,    0,    0xe8, 14, 0,    0,  0, 0x89,
                    0xd0, 0xc3, 0xb8, 7,    0,    0,    0,  0xba, 13, 0, 0,
                    0,    0xc3, 0x01, 0xd0, 0x83, 0xd2, 0,  0xc3});
    I.Symbols.front().Size = 13;
    I.addSymbol("get_jiffies_64", Entry + 13, 11, true).Origin =
        NameOrigin::Stated;
    I.addSymbol(Name, Entry + 24, 6, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      EXPECT_TRUE(F.CallInfos.front().Args.empty());
      const auto &Call = F.CallInfos.back();
      EXPECT_EQ(Call.Args.size(), 2u);
      for (const auto &CI : F.CallInfos)
        EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
      EXPECT_TRUE(C.contains("get_jiffies_64()")) << C.str();
      EXPECT_TRUE(C.contains(Name)) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
    I.Symbols.back().Name += ".other";
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 24));
  }
}

TEST(X86LinuxKernelSource, I386TraceAndPerfQueriesReturnBothWords) {
  for (const char *Name : {"tracing_map_read_sum", "tracing_map_read_var",
                           "tracing_map_read_var_once", "perf_get_pgtable_size",
                           "tsc_read_refs"}) {
    SCOPED_TRACE(Name);
    // ECX is a decoy; only the high half of the result is consumed.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xb9, 9, 0, 0, 0, 0xe8, 3, 0, 0, 0, 0x89, 0xd0, 0xc3, 0x8b,
                    0x14, 0xd0, 0x8b, 0x00, 0xc3});
    I.Symbols.front().Size = 13;
    I.addSymbol(Name, Entry + 13, 6, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(CI.Args.size(), 2u) << C.str();
      EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386LongLongParserAndDmaMapKeepStackAndHighWord) {
  for (const char *Name :
       {"simple_strntoull", "simple_strntoll", "dma_map_page_attrs"}) {
    SCOPED_TRACE(Name);
    const bool DMA = llvm::StringRef(Name) == "dma_map_page_attrs";
    std::vector<uint8_t> B;
    if (DMA)
      B.insert(B.end(), {0x6a, 6, 0x6a, 5});
    // push fourth argument; call helper; consume EDX after stack cleanup.
    B.insert(B.end(), {0x6a, 4, 0xe8, 6, 0, 0, 0, 0x83, 0xc4,
                       uint8_t(DMA ? 12 : 4), 0x89, 0xd0, 0xc3});
    const auto Size = B.size();
    B.insert(B.end(), {0x8b, 0x54, 0x24, 4, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Size = Size;
    I.addSymbol(Name, Entry + Size, 5, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    auto &Phys = I.addSymbol("phys_initrd_start", Entry + 64, 4, false);
    Phys.Origin = NameOrigin::Stated;
    EXPECT_EQ(x86LinuxCalls(I)->Pairs.contains(Entry + Size), !DMA);
    Phys.Size = 8;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      ASSERT_EQ(CI.Args.size(), DMA ? 6u : 4u) << C.str();
      EXPECT_EQ(CI.IntegerRegisterArgCount, 3u);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      ASSERT_TRUE(Op.IntegerCallSignature);
      const auto &Args = Op.IntegerCallSignature->Parameters;
      ASSERT_EQ(Args.size(), CI.Args.size());
      for (size_t J = 3; J < Args.size(); ++J) {
        EXPECT_EQ(Args[J].Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Args[J].StackOffset, (J - 2) * 4);
        EXPECT_EQ(Args[J].Bytes, 4u);
      }
      EXPECT_EQ(Op.Output.Size, 8u);
      EXPECT_TRUE(C.contains("4, 5, 6)") || C.contains(" = 6;") || !DMA)
          << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386AddressTakenIsNotAnIndirectResultProof) {
  for (bool SameTarget : {false, true}) {
    // The candidate also writes EDX. Storing its address before an
    // unrelated i64 call does not make the candidate return i64.
    std::vector<uint8_t> B{0x8b, 0x12, 0x8b, 0x00, 0xc3};
    const auto Size = B.size();
    if (SameTarget)
      B.insert(B.end(), {0x90, 0xb9}); // mov ecx, candidate
    else
      B.insert(B.end(), {0xc7, 0x00}); // mov [eax], candidate
    B.insert(B.end(), {0, 0, 0, 0, 0xff, 0xd1, 0x01, 0xd0, 0xc3});
    llvm::support::endian::write32le(B.data() + Size + 2, Entry);
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Size = Size;
    I.addSymbol("dispatch", Entry + Size, 11, true).Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_TRUE(F.ReturnType) << C.str();
          EXPECT_EQ(F.ReturnType->Size, SameTarget ? 8u : 4u) << C.str();
        },
        Entry + Size);
  }
}

TEST(X86LinuxKernelSource, I386PairKeepsUntouchedInputExit) {
  // Return the original EDX:EAX pair on one path; otherwise double
  // it with ADD/ADC. The second variant uses EAX as scratch but
  // restores the incoming low word on the early exit.
  for (bool Restore : {false, true}) {
    SCOPED_TRACE(Restore);
    std::vector<uint8_t> Code;
    if (Restore)
      Code = {0x89, 0xc1, 0x83, 0xe0, 1,    0x74, 7,    0x89, 0xc8,
              0x01, 0xc0, 0x11, 0xd2, 0xc3, 0x89, 0xc8, 0xc3};
    else
      Code = {0x85, 0xc0, 0x74, 5, 0x01, 0xc0, 0x11, 0xd2, 0xc3, 0xc3};
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name = "jiffies64_to_msecs";
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      ASSERT_TRUE(F.ReturnType);
      EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
      EXPECT_EQ(F.Params.size(), 2u) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386PCIIdentityStillTakesADevice) {
  // mov eax,edx; call weak implementation; test eax,eax; sete al; ret
  // The unoverridden implementation can simply return its argument.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x89, 0xd0, 0xe8, 6, 0, 0, 0, 0x85, 0xc0, 0x0f, 0x94, 0xc0,
                  0xc3, 0x55, 0x89, 0xe5, 0x5d, 0xc3});
  I.Symbols.front().Size = 13;
  I.addSymbol("pci_real_dma_dev", Entry + 13, 5, true).Origin =
      NameOrigin::Stated;
  for (va_t Extra : {InvalidVA, Entry + 13}) {
    SCOPED_TRACE(Extra);
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          EXPECT_EQ(CI.Args.size(), 1u);
          EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 4u);
          EXPECT_TRUE(C.contains("pci_real_dma_dev(")) << C.str();
          EXPECT_FALSE(C.contains("= pci_real_dma_dev();")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Extra);
  }
}

TEST(X86LinuxKernelSource, I386PairResourceCallsRequireWidePhysicalStorage) {
  for (const char *Name :
       {"pci_iov_resource_size", "pci_sriov_resource_alignment",
        "pcibios_iov_resource_alignment", "pcibios_window_alignment",
        "pcibios_default_alignment"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xe8, 3, 0, 0, 0, 0x89, 0xd0, 0xc3, 0xb8, 1, 0, 0, 0, 0x31,
                    0xd2, 0xc3});
    I.Symbols.front().Size = 8;
    I.addSymbol(Name, Entry + 8, 8, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    auto &Phys = I.addSymbol("phys_initrd_start", Entry + 64, 4, false);
    Phys.Origin = NameOrigin::Stated;
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
    Phys.Size = 8;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
      EXPECT_EQ(CI.Args.size(),
                llvm::StringRef(Name) == "pcibios_default_alignment" ? 0u : 2u);
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
    I.Symbols[1].Name = "pci_cardbus_resource_alignment";
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
  }
}

TEST(X86LinuxKernelSource,
     StackedAllocatorDescriptorDoesNotConsumeMoreRegisters) {
  // The three-pointer descriptor is passed by value, not in RSI:RCX.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x6a, 3,    0x6a, 2,    0x6a, 1,  0xe8, 5,    0,
                  0,    0,    0x48, 0x83, 0xc4, 24, 0xc3, 0x48, 0x8b,
                  0x44, 0x24, 16,   0x48, 0x89, 7,  0xc3});
  I.Symbols.front().Size = 16;
  I.addSymbol("ZSTD_customFree", Entry + 16, 9, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    // A single HighC selection does not need module call summaries.
    const MedOp *Call = nullptr;
    for (const auto &Block : F.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ASSERT_EQ(Call, nullptr);
          Call = &Op;
        }
    ASSERT_NE(Call, nullptr) << C.str();
    EXPECT_EQ(Call->Output.Size, 0u);
    ASSERT_TRUE(Call->IntegerCallSignature);
    const auto &Args = Call->IntegerCallSignature->Parameters;
    ASSERT_EQ(Args.size(), 4u);
    EXPECT_EQ(Args.front().Register, x86reg::RDI);
    for (unsigned N = 1; N < Args.size(); ++N) {
      EXPECT_EQ(Args[N].Kind, SourceABICarrierKind::Stack);
      EXPECT_EQ(Args[N].StackOffset, N * 8);
      EXPECT_EQ(Args[N].Bytes, 8u);
    }
    EXPECT_TRUE(C.contains("ZSTD_customFree(")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
  // Select the definition too. Reading just the middle member must
  // neither delete the unused members nor introduce RSI through R9.
  checkKernelProjection(
      I,
      [](const MedFunc &, llvm::StringRef C) {
        EXPECT_TRUE(C.contains("arg3")) << C.str();
        EXPECT_FALSE(C.contains("arg4")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      },
      Entry + 16);
  I.BytePatchRanges.emplace_back(Entry + 16, 1);
  EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + 16));
  I.BytePatchRanges.clear();
  for (const char *Name :
       {"ZSTD_customMalloc", "ZSTD_customCalloc", "ZSTD_createDDict_advanced",
        "ZSTD_createDCtx_advanced", "ZSTD_createDStream_advanced"}) {
    I.Symbols[1].Name = Name;
    SCOPED_TRACE(Name);
    auto Contracts = x86LinuxCalls(I);
    auto It = Contracts->Direct.find(Entry + 16);
    ASSERT_NE(It, Contracts->Direct.end());
    const auto &ABI = It->second;
    EXPECT_EQ(ABI.Result, x86reg::RAX);
    EXPECT_EQ(ABI.ResultBytes, 8u);
    const auto &Args = ABI.Arguments.Parameters;
    unsigned Prefix = llvm::StringRef(Name).starts_with("ZSTD_custom") ? 1u
                      : llvm::StringRef(Name) == "ZSTD_createDDict_advanced"
                          ? 4u
                          : 0u;
    ASSERT_EQ(Args.size(), Prefix + 3);
    for (unsigned N = 0; N < 3; ++N) {
      EXPECT_EQ(Args[N + Prefix].Kind, SourceABICarrierKind::Stack);
      EXPECT_EQ(Args[N + Prefix].StackOffset, 8 * (N + 1));
    }
    EXPECT_FALSE(x86LinuxVoidParameters(Name, Arch::X64));
  }
}

TEST(X86LinuxKernelSource, I386WholeRecordsKeepTheirRegisterPrefix) {
  // Reserve an outgoing area and copy a complete by-value record (or
  // two). Read the arguments from that area after REP, not from ECX.
  for (const char *Name :
       {"tnum_in", "tnum_strn", "tnum_sbin", "tnum_subreg"}) {
    SCOPED_TRACE(Name);
    const bool Pair = llvm::StringRef(Name) == "tnum_in";
    const uint8_t Words = Pair ? 8 : 4;
    const uint8_t Size = Words * 4;
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x83, 0xec, Size, 0x89, 0xe7, 0x89, 0xc6, 0xb9, Words, 0,
                    0,    0,    0xf3, 0xa5, 0xe8, 4,    0,    0,    0,     0x83,
                    0xc4, Size, 0xc3, 0x8b, 0x44, 0x24, 4,    0xc3});
    I.Symbols.front().Size = 23;
    I.addSymbol(Name, Entry + 23, 5, true).Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
          const auto &Args = Op.IntegerCallSignature->Parameters;
          const unsigned Prefix = Pair                                     ? 0
                                  : llvm::StringRef(Name) == "tnum_subreg" ? 1
                                                                           : 2;
          ASSERT_EQ(Args.size(), Prefix + Words);
          EXPECT_TRUE(C.contains("regparm(" + std::to_string(Prefix) + ")"))
              << C.str();
          EXPECT_FALSE(C.contains("void " + std::string(Name) + "("))
              << C.str();
          if (Prefix)
            EXPECT_EQ(Args[0].Register, x86reg::RAX);
          if (Prefix == 2)
            EXPECT_EQ(Args[1].Register, x86reg::RDX);
          for (unsigned N = 0; N < Words; ++N) {
            EXPECT_EQ(Args[Prefix + N].Kind, SourceABICarrierKind::Stack);
            EXPECT_EQ(Args[Prefix + N].StackOffset, 4 * (N + 1));
          }
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Entry + 23);
  }
}

TEST(X86LinuxKernelSource, I386WideVoidArgumentsLeaveEcxUnused) {
  for (const char *Name : {"swsusp_show_speed", "__devm_release_region"}) {
    SCOPED_TRACE(Name);
    // Four stack words and two register words. An available ECX is
    // deliberately unrelated to the call.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x6a, 6,    0x6a, 5,    0x6a, 4,  0x6a, 3, 0xb9, 7,
                    0,    0,    0,    0xba, 2,    0,  0,    0, 0xb8, 1,
                    0,    0,    0,    0xe8, 4,    0,  0,    0, 0x83, 0xc4,
                    16,   0xc3, 0x8b, 0x4c, 0x24, 16, 0x89, 8, 0xc3});
    I.Symbols.front().Size = 32;
    I.addSymbol(Name, Entry + 32, 7, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    if (llvm::StringRef(Name) == "__devm_release_region") {
      EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + 32));
      I.addSymbol("phys_initrd_start", Entry + 64, 8, false).Origin =
          NameOrigin::Stated;
    }
    for (va_t Other : {InvalidVA, Entry + 32})
      checkKernelProjection(
          I,
          [&](const MedFunc &F, llvm::StringRef C) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &CI = F.CallInfos.front();
            const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
            EXPECT_EQ(Op.Output.Size, 0u);
            ASSERT_TRUE(Op.IntegerCallSignature);
            ASSERT_EQ(CI.Args.size(), 6u);
            EXPECT_EQ(i386LinuxWordRegparm(&I, Op, CI.Args.size()), 2u);
            const auto &Args = Op.IntegerCallSignature->Parameters;
            ASSERT_EQ(Args.size(), 6u);
            EXPECT_EQ(Args[0].Register, x86reg::RAX);
            EXPECT_EQ(Args[1].Register, x86reg::RDX);
            for (unsigned J = 2; J < 6; ++J) {
              EXPECT_EQ(Args[J].Kind, SourceABICarrierKind::Stack);
              EXPECT_EQ(Args[J].StackOffset, 4 * (J - 1));
              EXPECT_EQ(Args[J].Bytes, 4u);
              EXPECT_NE(CI.Args[J].Kind, MedVar::Unspecified);
            }
            EXPECT_TRUE(C.contains("void " + std::string(Name) + "("))
                << C.str();
            EXPECT_TRUE(C.contains("regparm(2)")) << C.str();
            EXPECT_FALSE(C.contains("no recovered")) << C.str();
          },
          Other);
  }
}

TEST(X86LinuxKernelSource, I386SysctlKeepsBufferAndBothStackWords) {
  // The helper forwards ECX but does not itself load the buffer.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x6a, 5, 0x6a, 4,    0xb9, 3,    0,    0,    0,    0xba, 2,
             0,    0, 0,    0xb8, 1,    0,    0,    0,    0xe8, 4,    0,
             0,    0, 0x83, 0xc4, 8,    0xc3, 0x03, 0x44, 0x24, 8,    0xc3});
  I.Symbols.front().Size = 28;
  I.addSymbol("proc_dointvec_minmax", Entry + 28, 5, true).Origin =
      NameOrigin::Stated;
  for (va_t Other : {InvalidVA, Entry + 28})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          ASSERT_TRUE(Op.IntegerCallSignature);
          ASSERT_EQ(CI.Args.size(), 5u);
          const auto &Args = Op.IntegerCallSignature->Parameters;
          ASSERT_EQ(Args.size(), 5u);
          EXPECT_EQ(Args[2].Register, x86reg::RCX);
          EXPECT_EQ(Args[3].StackOffset, 4);
          EXPECT_EQ(Args[4].StackOffset, 8);
          EXPECT_NE(Op.Output.Size, 0u);
          EXPECT_TRUE(C.contains("proc_dointvec_minmax(")) << C.str();
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
        },
        Other);
}

TEST(X86LinuxKernelSource, I386TimerKeepsUnusedLockdepArguments) {
  // With lockdep disabled the callee ignores both stack arguments. Their
  // zeroes still belong to this call, not to stores in the caller's frame.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x6a, 0,    0x6a, 0, 0x31, 0xc9, 0xe8, 6,    0,    0,
                  0,    0x83, 0xc4, 8, 0x31, 0xc0, 0xc3, 0x89, 0x10, 0xc3});
  I.Symbols.front().Size = 17;
  I.addSymbol("init_timer_key", Entry + 17, 3, true).Origin =
      NameOrigin::Stated;
  for (va_t Other : {InvalidVA, Entry + 17})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          ASSERT_EQ(CI.Args.size(), 5u) << C.str();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          ASSERT_TRUE(Op.IntegerCallSignature);
          const auto &Args = Op.IntegerCallSignature->Parameters;
          ASSERT_EQ(Args.size(), 5u);
          EXPECT_EQ(Args[3].StackOffset, 4);
          EXPECT_EQ(Args[4].StackOffset, 8);
          EXPECT_EQ(Op.Output.Size, 0u);
          EXPECT_TRUE(C.contains("void init_timer_key(")) << C.str();
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
        },
        Other);
}

TEST(X86LinuxKernelSource, X64TimerKeepsWordFlagsAndBothLockdepPointers) {
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0xbf, 7, 0, 0, 0, 0xbe, 9,    0,    0,    0,
                  0xba, 1, 0, 0, 0, 0x31, 0xc9, 0x45, 0x31, 0xc0,
                  0xe8, 3, 0, 0, 0, 0x31, 0xc0, 0xc3, 0xc3});
  I.Symbols.front().Size = 28;
  I.addSymbol("init_timer_on_stack_key", Entry + 28, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
    EXPECT_TRUE(C.contains("void init_timer_on_stack_key(uint64_t, uint64_t, "
                           "uint32_t, uint64_t, uint64_t)"))
        << C.str();
    EXPECT_TRUE(C.contains("init_timer_on_stack_key(7, 9, 1, 0, 0)"))
        << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386WarningHasAFixedKernelPrototype) {
  // __warn(file, line, caller, taint, regs, args), not libc warn(fmt, ...).
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x6a, 6,    0x6a, 5,  0x6a, 4, 0xb9, 3,    0,  0,
                  0,    0xba, 2,    0,  0,    0, 0xb8, 1,    0,  0,
                  0,    0xe8, 4,    0,  0,    0, 0x83, 0xc4, 12, 0xc3,
                  0x8b, 0x4c, 0x24, 12, 0x89, 8, 0xc3});
  I.Symbols.front().Size = 30;
  I.addSymbol("__warn", Entry + 30, 7, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    ASSERT_EQ(CI.Args.size(), 6u);
    EXPECT_LT(CI.VarArgFixedCount, 0);
    ASSERT_TRUE(CI.SourceCalleeType);
    EXPECT_FALSE(CI.SourceCalleeType->FunctionVariadic);
    EXPECT_EQ(CI.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
    EXPECT_TRUE(C.contains("void __warn(")) << C.str();
    EXPECT_FALSE(C.contains("...")) << C.str();
    EXPECT_FALSE(C.contains("no recovered")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386PairToSequenceWriterUsesTheStack) {
  for (const char *Name : {"seq_put_decimal_ll", "seq_put_decimal_ull",
                           "seq_put_hex_ll", "seq_put_decimal_ull_width"}) {
    SCOPED_TRACE(Name);
    const bool Width = llvm::StringRef(Name) == "seq_put_hex_ll" ||
                       llvm::StringRef(Name).ends_with("_width");
    // call ticks; push width/padding; push edx; push eax; set delimiter
    // and file; call writer; discard the three stack words. ECX is not
    // half of a split argument, even when the caller reserves padding.
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0xe8, 23,   0,    0,    0,  0x6a, 9,    0x52, 0x50, 0xba, 11,
               0,    0,    0,    0xb8, 7,  0,    0,    0,    0xe8, 10,   0,
               0,    0,    0x83, 0xc4, 12, 0xc3, 0x8b, 0x50, 4,    0x8b, 0,
               0xc3, 0x8b, 0x4c, 0x24, 8,  0x89, 8,    0xc3});
    I.Symbols.front().Size = 28;
    I.addSymbol("__delayacct_blkio_ticks", Entry + 28, 6, true).Origin =
        NameOrigin::Stated;
    I.addSymbol(Name, Entry + 34, 7, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &Ticks = F.CallInfos.front();
      EXPECT_EQ(Ticks.Args.size(), 1u);
      EXPECT_EQ(F.Blocks[Ticks.BlockId].Ops[Ticks.OpIdx].Output.Size, 8u);
      const auto &Writer = F.CallInfos.back();
      const auto &Op = F.Blocks[Writer.BlockId].Ops[Writer.OpIdx];
      EXPECT_EQ(Op.Output.Size, 0u);
      ASSERT_TRUE(Op.IntegerCallSignature);
      const auto &Args = Op.IntegerCallSignature->Parameters;
      ASSERT_EQ(Args.size(), Width ? 5u : 4u);
      EXPECT_EQ(Writer.Args.size(), Args.size());
      EXPECT_EQ(Args[0].Register, x86reg::RAX);
      EXPECT_EQ(Args[1].Register, x86reg::RDX);
      for (size_t J = 2; J < Args.size(); ++J) {
        EXPECT_EQ(Args[J].Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Args[J].StackOffset, 4 * (J - 1));
        EXPECT_EQ(Args[J].Bytes, 4u);
      }
      EXPECT_TRUE(C.contains("__delayacct_blkio_ticks(")) << C.str();
      EXPECT_TRUE(C.contains("__attribute__((regparm(2)))")) << C.str();
      EXPECT_TRUE(C.contains(std::string(Name) + "(")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
    I.Symbols.back().Name += ".other";
    EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + 34));
  }
}

TEST(X86LinuxKernelSource, I386PredicateDoesNotAcquireAnEBXParameter) {
  // SETE BL; MOV EAX,EBX. The true return value is AL. EBX is saved and
  // restored, but its high bytes must not displace the two regparm inputs.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x53, 0x39, 0xd0, 0x0f, 0x94, 0xc3, 0x89, 0xd8, 0x5b, 0xc3});
  I.Symbols.front().Name = "bpf_offload_prog_map_match";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 2u) << C.str();
    EXPECT_EQ(F.Params.front().RegOff, x86reg::RAX);
    EXPECT_EQ(F.Params.back().RegOff, x86reg::RDX);
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 1u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, ShiftAfterCallOnlyReadsTheReloadedCountByte) {
  // Save the buffer across a call, scan bytes in CL until CL <= 57. The call
  // clobbers the rest of RCX, which is not an input to the shift.
  for (uint8_t ModRM : {0xe0, 0xe8, 0xf8}) { // SHL, SHR, SAR
    SCOPED_TRACE(unsigned(ModRM));
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0x53, 0x48, 0x89, 0xfb,  0xe8, 17,   0,    0,    0,    0x8a,
               0x0b, 0x80, 0xf9, 0x39,  0x76, 5,    0x48, 0xff, 0xc3, 0xeb,
               0xf4, 0x48, 0xd3, ModRM, 0x5b, 0xc3, 0x48, 0x8b, 0x07, 0xc3});
    I.Symbols.front().Size = 26;
    I.addSymbol("read_word", Entry + 26, 4, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
      EXPECT_TRUE(C.contains("read_word(")) << C.str();
      EXPECT_TRUE(C.contains("return ")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386SiblingCallsRestorePrivateRegisterInputs) {
  // Save all six words over a selector call. Both sibling targets read
  // the three nonstandard arguments from BX, SI and DI after the POPs.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x55, 0x89, 0xe5, 0x50, 0x53, 0x51, 0x52, 0x56, 0x57, 0xe8, 13,
             0,    0,    0,    0x85, 0xc0, 0x5f, 0x5e, 0x5a, 0x59, 0x5b, 0x58,
             0x5d, 0x74, 5,    0xeb, 14,   0x31, 0xc0, 0xc3, 0x01, 0xd0, 0x01,
             0xc8, 0x01, 0xd8, 0x01, 0xf0, 0x01, 0xf8, 0xc3, 0x01, 0xd0, 0x01,
             0xc8, 0x01, 0xd8, 0x01, 0xf0, 0x01, 0xf8, 0xc3});
  I.Symbols.front().Size = 27;
  I.addSymbol("selector", Entry + 27, 3, true).Origin = NameOrigin::Stated;
  I.addSymbol("first_leaf", Entry + 30, 11, true).Origin = NameOrigin::Stated;
  I.addSymbol("second_leaf", Entry + 41, 11, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    unsigned Saves = 0;
    for (const auto &Op : F.Blocks.front().Ops)
      if (Op.Opcode == NdOp::STORE && !Op.PrologueSave)
        ++Saves;
    EXPECT_EQ(Saves, 6u) << C.str();
    EXPECT_EQ(C.count("mov{l %%"), 6u) << C.str();
    EXPECT_EQ(C.count("__asm__ volatile("), 1u) << C.str();
    for (auto Name : {"first_leaf(", "second_leaf("}) {
      const auto At = C.rfind(Name);
      ASSERT_NE(At, llvm::StringRef::npos) << C.str();
      const auto Call = C.substr(At).split(';').first;
      EXPECT_EQ(Call.count(','), 5u) << C.str();
      EXPECT_FALSE(Call.contains(", 0,")) << C.str();
    }
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, FieldViewReadsOnlyTheExtractedWord) {
  // The two stores consume only EAX and EDX from the register pair.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x53, 0x48, 0x89, 0xfb, 0xe8, 9,    0,    0,
                  0,    0x89, 0x03, 0x89, 0x53, 4,    0x31, 0xc0,
                  0x5b, 0xc3, 0x89, 0xf8, 0x89, 0xf2, 0xc3});
  I.Symbols.front().Size = 18;
  I.addSymbol("word_pair", Entry + 18, 5, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_TRUE(C.contains("uint32_t field_0;")) << C.str();
    EXPECT_TRUE(C.contains("uint32_t field_1;")) << C.str();
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
            Op.Inputs[0].Kind == MedVar::Reg &&
            Op.Output.RegOff == Op.Inputs[0].RegOff && Op.Output.Size == 4) {
          EXPECT_EQ(Op.Inputs[0].Size, 4u) << C.str();
        }
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386SuffixResultIsTheStoredByte) {
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x0f, 0xb6, 0x50, 4, 0x88, 0x50, 6, 0x89, 0xd0, 0xc3});
  I.Symbols.front().Name = "update_suffix";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 1u) << C.str();
    EXPECT_EQ(F.Params.size(), 1u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, ColdEntryEqualityRequiresAnUninterruptedCompare) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Bypass : {false, true}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Bypass);
      // A second edge directly to JBE would skip CMP. In that case
      // the cold JNE must not borrow this comparison. MOVSB needs DF.
      std::vector<uint8_t> Code{
          0x74, uint8_t(Bypass ? 4 : 0), 0x48, 0x83, 0xf8, 13, 0x76, 1, 0xc3,
          0x75, 10, 0x89, 0x02, 0xa4,
          // Stack use must not prepend a second SysV prefix.
          0x8b, 0x4c, 0x24, 0x10, 0x89, 0x0a, 0xc3, 0xc3};
      if (A == Arch::X86)
        Code[2] = 0x90;
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.Symbols.front().Name = "length";
      I.Symbols.front().Size = 9;
      I.Entry = Entry + 9;
      I.addSymbol("length.cold", I.Entry, 13, true).Origin = NameOrigin::Stated;
      markLinkedKernel(I);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        if (!Bypass) {
          ASSERT_FALSE(F.Params.empty()) << C.str();
          EXPECT_EQ(F.Params.front().RegOff, x86reg::RAX) << C.str();
          EXPECT_FALSE(C.contains("mov{q %%rax,")) << C.str();
        }
        const auto &Ops = F.Blocks.front().Ops;
        EXPECT_EQ(llvm::any_of(Ops,
                               [](const MedOp &Op) {
                                 return Op.Opcode == NdOp::INT_NOTEQUAL &&
                                        Op.NumInputs == 2 &&
                                        Op.Inputs[1].isConst() &&
                                        Op.Inputs[1].ConstVal == 13;
                               }),
                  !Bypass)
            << C.str();
        EXPECT_EQ(C.contains("__builtin_trap"), Bypass) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, I386NexthopPredicateUsesOnlyTheLowByteAtTheJoin) {
  // A conditionally defined DL travels through a full EDX -> EAX copy.
  // Neither the unused high bytes of EDX nor a second result are live.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x39, 0xd0, 0x74, 7, 0x84, 0xc9, 0x0f, 0x95, 0xc2, 0xeb, 2,
                  0x31, 0xd2, 0x89, 0xd0, 0xc3});
  I.Symbols.front().Name = "nh_dump_filtered";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 1u) << C.str();
    EXPECT_EQ(F.Params.size(), 3u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, PerCpuFitOutputsDoNotReturnTheCursor) {
  // The original helper and its specialized clones write their results
  // through pointers. A similarly named function has no such guarantee.
  for (const char *Name :
       {"pcpu_next_fit_region", "pcpu_next_fit_region.constprop.12",
        "pcpu_next_fit_region.constprop.other"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x8b, 0x54, 0x24, 4, 0x83, 0xc0, 8, 0x89, 0x02, 0xc3});
    I.Symbols.front().Name = Name;
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
      EXPECT_EQ(C.contains("void pcpu_next_fit_region"),
                !llvm::StringRef(Name).ends_with(".other"))
          << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386PredicateDoesNotReadTheRestOfECX) {
  // A full-register copy transports SETNE CL; only AL is returned.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xe8, 4, 0, 0, 0, 0x0f, 0xb6, 0xc0, 0xc3, 0x85, 0xc0, 0x0f,
                  0x95, 0xc1, 0x89, 0xc8, 0xc3});
  I.Symbols.front().Size = 9;
  I.addSymbol("kprobe_disarmed", Entry + 9, 8, true).Origin =
      NameOrigin::Stated;
  for (va_t Other : {InvalidVA, Entry + 9})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          EXPECT_EQ(F.CallInfos.front().Args.size(), 1u) << C.str();
          EXPECT_TRUE(C.contains("kprobe_disarmed(")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Other);
  // At a shared epilogue do not search predecessors for a stale full
  // result when the current block already transfers the low byte.
  auto B = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x74, 5, 0x0f, 0x95, 0xc1, 0xeb, 2, 0x31, 0xc9,
                  0x89, 0xc8, 0xc3});
  B.Symbols.front().Name = "kprobe_disarmed";
  B.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(B, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 1u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386StaticCallDoesNotPreserveTheNullStubRegisters) {
  // A static-call trampoline may initially be a plain return. A patched
  // implementation supplies EDX:EAX even when only EDX is consumed.
  for (bool Selected : {false, true}) {
    SCOPED_TRACE(Selected);
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0xba, 37,   0,    0,    0,    0xe8, 3,    0,    0,    0,   0x89,
               0xd0, 0xc3, 0xc3, 0xcc, 0x90, 0x90, 0x90, 0x0f, 0xb9, 0xcc});
    I.Symbols.front().Size = 13;
    I.addSymbol("__SCT__x86_pmu_update", Entry + 13, 8, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(
        I,
        [Selected](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          EXPECT_EQ(CI.Args.size(), 1u) << C.str();
          EXPECT_EQ(Op.Output.Size, 8u) << C.str();
          EXPECT_FALSE(Op.CallPreservedGPRs & (1u << (x86reg::RDX / 8)));
          EXPECT_FALSE(C.contains("no recovered semantics")) << C.str();
          EXPECT_TRUE(C.contains("int64_t __SCT__x86_pmu_update(")) << C.str();
          if (Selected)
            EXPECT_TRUE(C.contains("%%edx")) << C.str();
        },
        Selected ? Entry + 13 : InvalidVA);
    I.Symbols.back().Name = "__SCT__x86_pmu_set_period";
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 13));
    I.Symbols.back().Name = "__SCT__x86_pmu_update";
    I.Symbols.back().Size = 1;
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 13));
  }
}

TEST(X86LinuxKernelSource, PmuStopConsumesTheEventAndFlagsButReturnsNothing) {
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x31, 0xd2, 0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
  I.Symbols.front().Size = 8;
  I.addSymbol("x86_pmu_stop", Entry + 8, 1, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    EXPECT_EQ(CI.Args.size(), 2u) << C.str();
    EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 0u);
    EXPECT_TRUE(C.contains("void x86_pmu_stop(")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386SingleOmittedLeafBeforePushedArgument) {
  for (bool WritesCL : {false, true}) {
    // ECX is live over a single helper call, then pushed as an argument.
    // The result register EAX alone cannot prove that ECX was preserved.
    std::vector<uint8_t> B{0xb9, 37,   0, 0, 0, 0xe8, 11,   0,    0, 0,   0x51,
                           0x50, 0xe8, 9, 0, 0, 0,    0x83, 0xc4, 8, 0xc3};
    B.insert(B.end(), {0x8b, 0x00, uint8_t(WritesCL ? 0xb1 : 0x90),
                       uint8_t(WritesCL ? 0x07 : 0x90), 0xc3, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Size = 21;
    I.addSymbol("leaf", Entry + 21, 5, true).Origin = NameOrigin::Stated;
    I.addSymbol("consume", Entry + 26, 1, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
      const auto &CI = F.CallInfos.front();
      const auto &Call = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Call.CallPreservedGPRs & (1u << (x86reg::RCX / 8))),
                !WritesCL)
          << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386OmittedLeafBudgetIsLocalToTheCaller) {
  // The first function alone consumes a full allowance. Selecting it
  // must not lose the EDX proof for the unrelated final lookup.
  constexpr size_t N = limits::pipeline::kI386RepeatedLeafTargets;
  std::vector<uint8_t> B;
  const auto Pair = [&] {
    auto Offset = B.size();
    B.insert(B.end(), {0xba, 37, 0, 0, 0, 0xe8, 0, 0, 0, 0, 0xe8, 0, 0, 0, 0});
    return Offset;
  };
  std::vector<size_t> Starts;
  for (size_t I = 0; I < N; ++I)
    Starts.push_back(Pair());
  B.push_back(0xc3);
  const auto Second = Pair();
  Starts.push_back(Second);
  B.push_back(0xc3);
  const auto Leaves = B.size();
  for (auto Offset : Starts) {
    for (size_t End : {Offset + 10, Offset + 15})
      llvm::support::endian::write32le(B.data() + End - 4, B.size() - End);
    B.insert(B.end(), {0x01, 0xd0, 0xc3}); // add eax,edx; ret
  }
  auto I = image(Arch::X86, BinaryFormat::ELF, std::move(B));
  I.Symbols.front().Size = Second;
  I.Entry = Entry + Second;
  I.addSymbol("last", I.Entry, Leaves - Second, true).Origin =
      NameOrigin::Stated;
  for (size_t J = 0; J <= N; ++J)
    I.addSymbol("lookup" + std::to_string(J), Entry + Leaves + J * 3, 3, true)
        .Origin = NameOrigin::Stated;
  checkKernelProjection(
      I,
      [](const MedFunc &F, llvm::StringRef) {
        ASSERT_EQ(F.CallInfos.size(), 2u);
        const auto &CI = F.CallInfos.back();
        ASSERT_EQ(CI.Args.size(), 2u);
        EXPECT_EQ(CI.Args[1].ConstVal, 37u);
      },
      Entry);
}

TEST(X86LinuxKernelSource, I386RepeatedOmittedLeafProvesTheReusedIp) {
  for (bool WritesDX : {false, true}) {
    // Two lookups with different hashes, one definition of EDX. A
    // callee writing just DL invalidates the whole-word proof.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xba,
                    37,
                    0,
                    0,
                    0,
                    0xb8,
                    1,
                    0,
                    0,
                    0,
                    0xe8,
                    11,
                    0,
                    0,
                    0,
                    0xb8,
                    2,
                    0,
                    0,
                    0,
                    0xe8,
                    1,
                    0,
                    0,
                    0,
                    0xc3,
                    0x01,
                    0xd0,
                    uint8_t(WritesDX ? 0xb2 : 0x90),
                    uint8_t(WritesDX ? 0x07 : 0x90),
                    0xc3});
    I.Symbols.front().Size = 26;
    I.addSymbol("lookup", Entry + 26, 5, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &CI = F.CallInfos.back();
      const auto &Call = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Call.CallPreservedGPRs & (1u << (x86reg::RDX / 8))),
                !WritesDX)
          << C.str();
      if (!WritesDX) {
        ASSERT_EQ(CI.Args.size(), 2u) << C.str();
        EXPECT_EQ(CI.Args[1].ConstVal, 37u);
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386PciIrqRoutingHasThreeRegisterArguments) {
  // A saved value in the outgoing stack slot isn't a fourth parameter.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x6a, 99, 0xb8, 7, 0,    0, 0, 0xba, 3, 0,    0,    0,   0xb9,
                  11,   0,  0,    0, 0xe8, 2, 0, 0,    0, 0x5b, 0xc3, 0xc3});
  I.Symbols.front().Size = 24;
  I.addSymbol("pcibios_set_irq_routing", Entry + 24, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 3u) << Text.str();
    EXPECT_EQ(Args[0].ConstVal, 7u);
    EXPECT_EQ(Args[1].ConstVal, 3u);
    EXPECT_EQ(Args[2].ConstVal, 11u);
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
  });
  // Its callback has four arguments instead. EDX is the device and
  // [esp+4] is irq; the unused ECX parameter still owns its position.
  auto Router = image(Arch::X86, BinaryFormat::ELF,
                      {0x8b, 0x44, 0x24, 4, 0x01, 0xd0, 0xc3});
  Router.Symbols.front().Name = "pirq_bios_set";
  Router.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(Router, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 4u) << C.str();
    EXPECT_EQ(F.Params[2].RegOff, x86reg::RCX);
  });
}

TEST(X86LinuxKernelSource, I386FourthWordAfterSavedEBXIsOnTheStack) {
  // ECX plus a saved EBX and the stack argument. A callee-save spill
  // does not add a fourth argument register to the selected definition.
  for (const char *Name : {"acpi_walk_resources", "__alloc_pages"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x6a, 5,    0xe8, 2,    0,    0,    0,    0x5a, 0xc3,
                    0x55, 0x89, 0xe5, 0x53, 0x89, 0xc3, 0x8b, 0x45, 8,
                    0x01, 0xd8, 0x01, 0xd0, 0x01, 0xc8, 0x5b, 0x5d, 0xc3});
    I.Symbols.front().Size = 9;
    I.addSymbol(Name, Entry + 9, 18, true).Origin = NameOrigin::Stated;
    for (va_t Other : {InvalidVA, Entry + 9})
      checkKernelProjection(
          I,
          [](const MedFunc &F, llvm::StringRef C) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &Args = F.CallInfos.front().Args;
            ASSERT_EQ(Args.size(), 4u) << C.str();
            EXPECT_FALSE(C.contains("regparm(")) << C.str();
            EXPECT_TRUE(Args.back().isConst());
            EXPECT_EQ(Args.back().ConstVal, 5u);
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          },
          Other);
  }
}

TEST(X86LinuxKernelSource, I386UserLoadBindsAllThreeResults) {
  for (llvm::StringRef Name : {"__get_user_8", "__get_user_nocheck_8",
                               "__get_user_4", "__get_user_8.part.1"}) {
    SCOPED_TRACE(Name.str());
    // The low and high halves are independent of the status. In particular
    // ECX is not the incoming regparm word and is not part of EDX:EAX.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x53, 0x89, 0xd3, // save EBX; destination in EBX
                    0xe8, 9,    0,    0,    0,    0x89, 0x13, 0x89,
                    0x4b, 4,    0x85, 0xc0, 0x5b, 0xc3, 0x8b, 0x10,
                    0x8b, 0x48, 4,    0x31, 0xc0, 0xc3});
    I.Symbols.front().Size = 17;
    I.addSymbol(Name.str(), Entry + 17, 8, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const bool Wide = Name.ends_with("_8");
      EXPECT_EQ(C.contains("calll __get_user"), Wide) << C.str();
      if (!Wide)
        return;
      EXPECT_EQ(C.count(("calll " + Name).str()), 1u) << C.str();
      EXPECT_TRUE(C.contains("\"=a\"(__status)")) << C.str();
      EXPECT_TRUE(C.contains("\"=d\"(__lo)")) << C.str();
      EXPECT_TRUE(C.contains("\"=c\"(__hi)")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
      unsigned Loads = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
              Op.Inputs[0].ConstVal == unsigned(Intrinsic::X86LinuxGetUser64)) {
            EXPECT_EQ(Op.IntrinsicOutputs.size(), 3u);
            ++Loads;
          }
      EXPECT_EQ(Loads, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, I386LoopForwardsTheInnerJumpRegister) {
  // The successor has no CALL at all: it is a separate zero-sized
  // assembly symbol consisting of a jump through a preserved register.
  for (uint8_t Jump : {0xe3, 0xe6, 0xe7}) {
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x85, 0xd2, 0x74, 4, 0x8b, 0x12, 0xeb, 0xf8, 0xff, Jump});
    I.Symbols.front().Size = 8;
    I.addSymbol("finish_list", Entry + 8, 0, false).Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
          EXPECT_TRUE(C.contains("finish_list(")) << C.str();
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &Call = F.CallInfos.front();
          ASSERT_EQ(Call.Args.size(), 1u);
          EXPECT_FALSE(llvm::any_of(F.Params, [&](const auto &P) {
            return P.RegOff == Call.Args[0].RegOff;
          })) << C.str();
          EXPECT_EQ(Call.Args[0].RegOff, Jump == 0xe3   ? x86reg::RBX
                                         : Jump == 0xe6 ? x86reg::RSI
                                                        : x86reg::RDI);
        },
        Entry + 8);
  }
}

TEST(X86LinuxKernelSource, TraceCallbackHandsOffTheFlagsWithoutPushingAPC) {
  // Callback, TEST, then the independently selected conditional epilogue.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x9c, 0xe8, 18,   0,    0, 0,    0x48, 0x85, 0xc0,
                  0x75, 6,    0x9d, 0xe9, 6, 0,    0,    0,    0x9d,
                  0xe9, 0,    0,    0,    0, 0xc3, 0xc3});
  I.Symbols.front().Name = "ftrace_regs_caller";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = 23;
  I.Entry = Entry + 1;
  I.addSymbol("ftrace_regs_call", I.Entry, 0, false).Origin =
      NameOrigin::Stated;
  I.addSymbol("ftrace_regs_caller_jmp", Entry + 9, 0, false).Origin =
      NameOrigin::Stated;
  I.addSymbol("ftrace_regs_caller_end", Entry + 12, 0, false).Origin =
      NameOrigin::Stated;
  I.addSymbol("__x86_return_thunk", Entry + 23, 1, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("ftrace_stub", Entry + 24, 1, true).Origin = NameOrigin::Stated;
  checkKernelProjection(
      I,
      [](const MedFunc &, llvm::StringRef C) {
        EXPECT_TRUE(C.contains("callq ftrace_stub")) << C.str();
        EXPECT_TRUE(
            C.contains("testq %rax, %rax\\n\\tjmp ftrace_regs_caller_jmp"))
            << C.str();
        EXPECT_FALSE(C.contains("callq ftrace_regs_caller_jmp")) << C.str();
      },
      Entry + 9);
  I.Segments.front().Data[7] = 0x89; // a MOV does not establish ZF
  EXPECT_TRUE(x86LinuxNativeFrame(I, I.Entry, "ftrace_regs_call").empty());
}

TEST(X86LinuxKernelSource, TraceExitConsumesFlagsBeforeEitherPop) {
  // Both arms pop flags and reach the return thunk. The branch can
  // only be spelled as a local jump to the second arm, not a C test
  // after a prologue has already changed ZF and the stack.
  for (bool ToBoundary : {false, true}) {
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x85, 0xc0, 0x75, uint8_t(ToBoundary ? 6 : 7), 0x9d,
                    0xe9, 6, 0, 0, 0, 0x9d, 0xe9, 0, 0, 0, 0, 0xc3});
    I.Symbols.front().Name = "ftrace_regs_caller";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 17;
    I.Entry = Entry + 3;
    I.addSymbol("ftrace_regs_caller_jmp", I.Entry, 0, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("ftrace_regs_caller_end", Entry + 6, 0, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("__x86_return_thunk", Entry + 17, 1, true).Origin =
        NameOrigin::Stated;
    if (!ToBoundary) {
      markLinkedKernel(I);
      EXPECT_TRUE(
          x86LinuxNativeFrame(I, I.Entry, "ftrace_regs_caller_jmp").empty());
      continue;
    }
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
      EXPECT_TRUE(C.contains("attribute__((naked))")) << C.str();
      EXPECT_TRUE(C.contains("jne 1f")) << C.str();
      EXPECT_EQ(C.count("popfq"), 2u);
      EXPECT_EQ(C.count("jmp __x86_return_thunk"), 2u);
    });
  }
}

TEST(X86LinuxKernelSource, StackJumpCannotUseACPrologue) {
  for (bool ThroughStack : {true, false}) {
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0xff, uint8_t(ThroughStack ? 0xe4 : 0xe0)});
    I.Symbols.front().Name = "__x86_indirect_its_thunk_rsp";
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
      EXPECT_EQ(C.contains("jmpq *%rsp"), ThroughStack) << C.str();
      EXPECT_EQ(C.contains("attribute__((naked))"), ThroughStack) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386ControlPageKeepsBothStacksAndResumedPC) {
  std::vector<uint8_t> B = {0xc3}; // preceding relocation entry
  const auto Start = B.size();
  B.insert(B.end(), {0x6a, 0, 0x52, 0x50, 0x53, 0xe8, 0, 0, 0, 0});
  const auto First = B.size();
  B.insert(B.end(), {0x83, 0xc4, 8,    0x85, 0xf6, 0x75, 2,    0xc3,
                     0xcc, 0x5a, 0x8b, 0x67, 4,    0x83, 0xc4, 32,
                     0xff, 0xd2, 0xe8, 0,    0,    0,    0});
  const auto Resume = B.size();
  B.insert(B.end(), {0x5b, 0x81, 0xeb, uint8_t(Resume), 0, 0, 0, 0x8d, 0x63, 32,
                     0x50, 0x52, 0xe8, 0, 0, 0, 0});
  const auto Second = B.size();
  B.insert(B.end(), {0x83, 0xc4, 8, 0x8d, 0x67, 32, 0x89, 0xf8, 5, 0, 0, 0, 0,
                     0x50, 0xc3, 0xcc});
  const auto Virtual = B.size();
  llvm::support::endian::write32le(B.data() + Virtual - 7, Virtual);
  B.push_back(0xc3);
  const auto Swap = B.size();
  B.insert(B.end(), {0x8b, 0x54, 0x24, 8, 0x8b, 0x4c, 0x24, 4, 0xc3});
  for (const auto After : {First, Second})
    llvm::support::endian::write32le(B.data() + After - 4, Swap - After);
  for (bool Matches : {false, true}) {
    auto I = image(Arch::X86, BinaryFormat::ELF, B);
    I.Symbols.clear();
    I.Entry = Entry + Start;
    I.addSymbol("relocate_kernel", Entry, Start, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("identity_mapped", I.Entry, Virtual - Start, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("virtual_mapped", Entry + Virtual, 1, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("swap_pages", Entry + Swap, B.size() - Swap, false).Origin =
        NameOrigin::Stated;
    if (!Matches)
      ++I.Segments.front().Data[Resume + 3]; // wrong CALL/POP base
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
      EXPECT_EQ(C.contains("attribute__((naked))"), Matches) << C.str();
      if (!Matches)
        return;
      EXPECT_EQ(C.count("calll swap_pages"), 2u);
      EXPECT_EQ(C.count("\\tint3"), 2u);
      EXPECT_TRUE(C.contains("calll *%edx")) << C.str();
      EXPECT_TRUE(C.contains("b-0b+")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386RelocationHelperTakesOnlyTwoStackWords) {
  // arch/x86/kernel/relocate_kernel_32.S: local STT_NOTYPE helper.
  // A call retains unrelated register values, including the word just
  // pushed. Neither an extra register argument nor a return is implied.
  for (bool Match : {false, true}) {
    SCOPED_TRACE(Match);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xb8,
                    42,
                    0,
                    0,
                    0,
                    0x50,
                    0x6a,
                    7,
                    0xe8,
                    6,
                    0,
                    0,
                    0,
                    0x83,
                    0xc4,
                    8,
                    0x31,
                    0xc0,
                    0xc3,
                    0x8b,
                    0x54,
                    0x24,
                    uint8_t(Match ? 8 : 12),
                    0x8b,
                    0x4c,
                    0x24,
                    4,
                    0x89,
                    0x11,
                    0xc3});
    I.Symbols.front().Size = 19;
    I.addSymbol("swap_pages", Entry + 19, 11, false).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      ASSERT_EQ(bool(Op.IntegerCallSignature), Match) << C.str();
      if (!Match)
        return;
      ASSERT_EQ(CI.Args.size(), 2u);
      // Unoptimized LLVM may still read the pushed 42 from its spill.
      const auto &Args = Op.IntegerCallSignature->Parameters;
      ASSERT_EQ(Args.size(), 2u);
      for (unsigned I = 0; I < 2; ++I) {
        EXPECT_EQ(Args[I].Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Args[I].StackOffset, (I + 1) * 4);
      }
      EXPECT_TRUE(C.contains("regparm(0)")) << C.str();
      EXPECT_TRUE(C.contains("swap_pages(7, ")) << C.str();
      EXPECT_TRUE(C.contains("0x2A")) << C.str();
      EXPECT_FALSE(Op.Output.Size);
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386ShmemKeepsTheFolioOutputBeforeTheMode) {
  // EAX and EDX arrive from the caller. Pass the address of the cleared
  // word in ECX, push the mode, then read the word back after the call.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xe5, 0x6a, 0,    0x8d, 0x4d, 0xfc, 0x6a,
                  1,    0xe8, 6,    0,    0,    0,    0x5a, 0x8b, 0x45,
                  0xfc, 0xc9, 0xc3, 0x89, 0x11, 0x31, 0xc0, 0xc3});
  I.Symbols.front().Size = 21;
  I.addSymbol("shmem_get_folio", Entry + 21, 5, true).Origin =
      NameOrigin::Stated;
  for (va_t Other : {InvalidVA, Entry + 21})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &Args = F.CallInfos.front().Args;
          ASSERT_EQ(Args.size(), 4u) << C.str();
          EXPECT_FALSE(Args[2].isConst()) << C.str();
          ASSERT_TRUE(Args[3].isConst());
          EXPECT_EQ(Args[3].ConstVal, 1u);
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
          EXPECT_TRUE(C.contains("shmem_get_folio(")) << C.str();
        },
        Other);
}

TEST(X86LinuxKernelSource, I386PathFlagSurvivesSelectionOfTheWrapper) {
  // The wrapper consumes DL before clearing EDX. It forwards the flag
  // on the stack, but its own callers must still pass it in EDX.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0xba, 1,    0,    0,    0,    0xe8, 1,    0,    0,    0,    0xc3,
             0x53, 0x0f, 0xb6, 0xda, 0x53, 0x31, 0xc9, 0x31, 0xd2, 0xe8, 3,
             0,    0,    0,    0x5a, 0x5b, 0xc3, 0x8b, 0x44, 0x24, 4,    0xc3});
  I.Symbols.front().Size = 11;
  I.addSymbol("acpi_ns_get_normalized_pathname", Entry + 11, 17, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("acpi_ns_build_normalized_path", Entry + 28, 5, true).Origin =
      NameOrigin::Stated;
  for (va_t Other : {InvalidVA, Entry + 11})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &Args = F.CallInfos.front().Args;
          ASSERT_EQ(Args.size(), 2u) << C.str();
          ASSERT_TRUE(Args.back().isConst()) << C.str();
          EXPECT_EQ(Args.back().ConstVal, 1u);
          EXPECT_FALSE(C.contains("%%edx")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Other);
}

TEST(X86LinuxKernelSource, I386ForwardedHighWordIsNotCallScratch) {
  // Consume the high word directly, even when the producer is unselected.
  for (const char *Name :
       {"stable_page_flags", "acpi_os_get_timer", "secure_ipv4_port_ephemeral",
        "secure_ipv6_port_ephemeral", "__siphash_unaligned", "tg_bps_limit",
        "calculate_bytes_allowed"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xe8, 3, 0, 0, 0, 0x89, 0xd0, 0xc3, 0xb8, 3, 0, 0, 0, 0xba,
                    9, 0, 0, 0, 0xc3});
    I.Symbols.front().Size = 8;
    I.addSymbol(Name, Entry + 8, 11, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
      EXPECT_TRUE(C.contains(Name));
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
    I.Symbols.back().Name += ".other";
    EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 8));
  }
  // A selected wrapper still forwards both words without a consumer.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0xe8, 1, 0, 0, 0, 0xc3, 0xb8, 3, 0, 0, 0, 0xba, 9, 0, 0, 0, 0xc3});
  I.Symbols.front().Name = "secure_ipv6_port_ephemeral";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = 6;
  I.addSymbol("__siphash_unaligned", Entry + 6, 11, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, LinkedKernelCallsKeepTheirFourthArgument) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    // The host sched_setscheduler prototype has three parameters. This
    // image's helper reads one more, from the stack under regparm(3).
    auto I = A == Arch::X86
                 ? image(A, BinaryFormat::ELF,
                         {0x6a, 13, 0xb8, 7,    0,    0,    0, 0xba, 9,
                          0,    0,  0,    0xb9, 11,   0,    0, 0,    0xe8,
                          4,    0,  0,    0,    0x83, 0xc4, 4, 0xc3, 1,
                          0xd0, 1,  0xc8, 3,    0x44, 0x24, 4, 0xc3})
                 : image(A, BinaryFormat::ELF,
                         {0xbf, 7,    0,    0, 0,    0xbe, 9,    0,    0,
                          0,    0xba, 11,   0, 0,    0,    0xb9, 13,   0,
                          0,    0,    0xe8, 1, 0,    0,    0,    0xc3, 0x89,
                          0xf8, 1,    0xf0, 1, 0xd0, 1,    0xc8, 0xc3});
    I.Symbols.front().Size = 26;
    I.addSymbol("__sched_setscheduler", Entry + 26, 9, true).Origin =
        NameOrigin::Stated;
    for (va_t Extra : {InvalidVA, Entry + 26})
      checkKernelProjection(
          I,
          [A](const MedFunc &F, llvm::StringRef C) {
            if (A == Arch::X86) {
              ASSERT_EQ(F.CallInfos.size(), 1u);
              ASSERT_EQ(F.CallInfos.front().Args.size(), 4u) << C.str();
            }
            EXPECT_TRUE(C.contains("(7, 9, 0xB, 0xD)")) << C.str();
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          },
          Extra);
  }
}

TEST(X86LinuxKernelSource, GrantReferenceKeepsTheRegisterPrefix) {
  // The unselected implementation dispatches through a method table.
  // Only i386 passes the last argument on the stack. Use a fence
  // instead of an empty body so the call has an observable effect.
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    auto I = A == Arch::X86
                 ? image(A, BinaryFormat::ELF,
                         {0x6a, 1, 0xb8, 7,    0, 0,    0,    0xba, 9,    0,
                          0,    0, 0xb9, 11,   0, 0,    0,    0xe8, 4,    0,
                          0,    0, 0x83, 0xc4, 4, 0xc3, 0x0f, 0xae, 0xf0, 0xc3})
                 : image(A, BinaryFormat::ELF,
                         {0xbf, 7,  0, 0, 0, 0xbe, 9,    0,    0,    0,
                          0xba, 11, 0, 0, 0, 0xb9, 1,    0,    0,    0,
                          0xe8, 1,  0, 0, 0, 0xc3, 0x0f, 0xae, 0xf0, 0xc3});
    I.Symbols.front().Size = 26;
    I.addSymbol("gnttab_grant_foreign_access_ref", Entry + 26, 4, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [A](const MedFunc &F, llvm::StringRef C) {
      if (A == Arch::X86) {
        ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
        ASSERT_EQ(F.CallInfos.front().Args.size(), 4u) << C.str();
      }
      const char *Signature =
          A == Arch::X86
              ? "void gnttab_grant_foreign_access_ref(uint32_t, uint16_t, "
                "uint32_t, uint32_t)"
              : "void gnttab_grant_foreign_access_ref(uint32_t, uint16_t, "
                "uint64_t, uint32_t)";
      EXPECT_TRUE(C.contains(Signature)) << C.str();
      EXPECT_TRUE(C.contains("gnttab_grant_foreign_access_ref(7, 9, 0xB, 1)"))
          << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386LinkedCArgumentsExcludeScratchRegisters) {
  for (const char *Name : {"wp_page_copy", "__sched_setaffinity",
                           "blk_rq_append_bio", "icmp_build_probe"}) {
    SCOPED_TRACE(Name);
    // ecx is scratch, and so is edx for the unary helper.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xb8, 7, 0, 0,    0, 0xba, 9, 0, 0,    0,    0xb9, 11,
                    0,    0, 0, 0xe8, 1, 0,    0, 0, 0xc3, 0x31, 0xc0, 0xc3});
    I.Symbols.front().Size = 21;
    I.addSymbol(Name, Entry + 21, 3, true).Origin = NameOrigin::Stated;
    for (va_t Extra : {InvalidVA, Entry + 21})
      checkKernelProjection(
          I,
          [&](const MedFunc &F, llvm::StringRef C) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &Args = F.CallInfos.front().Args;
            ASSERT_EQ(Args.size(),
                      llvm::StringRef(Name) == "wp_page_copy" ? 1u : 2u)
                << C.str();
            EXPECT_EQ(Args.front().ConstVal, 7u);
            if (Args.size() == 2)
              EXPECT_EQ(Args.back().ConstVal, 9u);
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          },
          Extra);
    I.BytePatchRanges.emplace_back(Entry + 22, 1);
    EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + 21));
  }
}

TEST(X86LinuxKernelSource, I386ByteWriteDoesNotWidenAnotherCallersWord) {
  // test eax,eax; setne dl; movzx edx,dl; add eax,edx. The merge to
  // keep EDX[31:8] isn't evidence of a pair unless those bytes are read.
  for (bool Upper : {false, true}) {
    SCOPED_TRACE(Upper);
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0x90, 0xe8, 18,   0,    0,    0,    0x85, 0xc0, 0x0f, 0x95,
               0xc2, 0x0f, 0xb6, 0xd2, 0x01, 0xd0, 0xc3, 0x90, 0xe8, 1,
               0,    0,    0,    0xc3, 0x8b, 0x50, 4,    0x8b, 0x00, 0xc3});
    if (Upper)
      std::fill_n(I.Segments.front().Data.begin() + 11, 3, 0x90);
    I.Symbols.front().Size = 17;
    I.addSymbol("second", Entry + 17, 7, true).Origin = NameOrigin::Stated;
    I.addSymbol("word_helper", Entry + 24, 6, true).Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          const auto Call =
              llvm::find_if(F.CallInfos, [](const MedCallInfo &CI) {
                return CI.TargetAddr == Entry + 24;
              });
          ASSERT_NE(Call, F.CallInfos.end());
          const auto &Op = F.Blocks[Call->BlockId].Ops[Call->OpIdx];
          if (F.Entry == Entry)
            EXPECT_EQ(Op.Output.Size, Upper ? 8u : 4u) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Entry + 17);
  }
}

TEST(X86LinuxKernelSource, I386LoopJoinDoesNotWidenAnotherCallersWord) {
  // Two callers of the same word helper. Its first result reaches a
  // loop join with both EAX and EDX phis. Only EAX is used; EDX is
  // overwritten in full before the next call. The second caller must
  // not store a two-word aggregate into an EAX-sized slot at LLVM O0.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x74, 7, 0x31, 0xc0, 0x31, 0xd2, 0xeb, 6,
                  0x90, 0xe8, 20,   0, 0,    0,    0x50, 0x89, 0xf2, 0xe8,
                  13,   0,    0,    0, 0x5a, 0x85, 0xc0, 0x75, 0xe3, 0xc3,
                  0xe8, 1,    0,    0, 0,    0xc3, 0xc3, 0xc3});
  I.Symbols.front().Size = 30;
  I.addSymbol("second", Entry + 30, 6, true).Origin = NameOrigin::Stated;
  I.addSymbol("word_helper", Entry + 36, 1, true).Origin = NameOrigin::Stated;
  I.addSymbol("consume", Entry + 37, 1, true).Origin = NameOrigin::Stated;
  checkKernelProjection(
      I,
      [](const MedFunc &F, llvm::StringRef C) {
        const auto Call = llvm::find_if(F.CallInfos, [](const MedCallInfo &CI) {
          return CI.TargetAddr == Entry + 36;
        });
        ASSERT_NE(Call, F.CallInfos.end());
        EXPECT_EQ(F.Blocks[Call->BlockId].Ops[Call->OpIdx].Output.Size, 4u)
            << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      },
      Entry + 30);
}

TEST(X86LinuxKernelSource, I386PairKeepsCommonHighWordAcrossGuards) {
  // rdtsc; mov ecx,eax; mov eax,-1; mov edx,INT_MAX; test cl,1; jz limit;
  // test cl,2; jz limit; mov eax,9; mov edx,7; ret; limit: ret.
  // Both guards reach the same EDX write. Neither needs an EDX PHI.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x0f, 0x31, 0x89, 0xc1, 0xb8, 0xff, 0xff, 0xff, 0xff,
                  0xba, 0xff, 0xff, 0xff, 0x7f, 0xf6, 0xc1, 1,    0x74,
                  16,   0xf6, 0xc1, 2,    0x74, 11,   0xb8, 9,    0,
                  0,    0,    0xba, 7,    0,    0,    0,    0xc3, 0xc3});
  I.Symbols.front().Name = "ntp_get_next_leap";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
    EXPECT_TRUE(F.Params.empty()) << C.str();
    EXPECT_TRUE(C.contains("0x7FFFFFFF") || C.contains("9223372036854775807"))
        << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386PairRejectsAnUnprovenHighWord) {
  MedFunc F;
  F.Entry = Entry;
  F.Blocks.resize(3);
  auto &Root = F.Blocks[0];
  auto &Guard = F.Blocks[1];
  auto &Join = F.Blocks[2];
  Root.Id = 0;
  Root.StartAddr = Entry;
  Guard.Id = 1;
  Guard.Preds = {0};
  Join.Id = 2;
  Join.Preds = {0, 1};
  const std::map<int, const MedBlock *> Blocks{
      {0, &Root}, {1, &Guard}, {2, &Join}};
  auto High = [&] { return commonI386HighLiteral(F, Join, Blocks); };
  EXPECT_EQ(High(), nullptr);
  auto &Write = Root.Ops.emplace_back();
  Write.Opcode = NdOp::COPY;
  Write.Output.Kind = MedVar::Reg;
  Write.Output.RegOff = x86reg::RDX;
  Write.Output.Size = 4;
  Write.NumInputs = 1;
  Write.Inputs[0] = MedVar::makeConst(7, 4);
  EXPECT_EQ(High(), &Write.Inputs[0]);
  Guard.Ops.push_back(Write);
  Guard.Ops.back().Inputs[0] = MedVar::makeConst(8, 4);
  EXPECT_EQ(High(), nullptr);
  Guard.Ops.back().Output.Size = 1;
  Guard.Ops.back().Inputs[0] = MedVar::makeConst(8, 1);
  EXPECT_EQ(High(), nullptr);
  Guard.Ops.clear();
  Guard.Ops.emplace_back().Opcode = NdOp::CALL;
  EXPECT_EQ(High(), nullptr);
  Guard.Ops.clear();
  Guard.ExceptionalPreds.emplace_back();
  EXPECT_EQ(High(), nullptr);
}

TEST(X86LinuxKernelSource, I386PairJoinsOnlyHighWord) {
  // mov ecx,eax; mov eax,[esp+4]; or eax,ecx; xor edx,ecx;
  // test ecx,ecx; jz done; inc edx; done: ret.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x89, 0xc1, 0x8b, 0x44, 0x24, 4, 0x09, 0xc8, 0x31, 0xca, 0x85,
                  0xc9, 0x74, 1, 0x42, 0xc3});
  I.Symbols.front().Name = "__mptcp_expand_seq";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
    EXPECT_EQ(F.I386Regparm, 2u) << C.str();
    EXPECT_EQ(F.Params.size(), 4u) << C.str();
    auto Body = C.split('{').second;
    EXPECT_TRUE(Body.contains("arg1") && Body.contains("arg2")) << C.str();
    EXPECT_TRUE(Body.contains("<< 0x20") || Body.contains("<< 32")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386PairForwardsFirstAndStacksSecondOperand) {
  for (const char *Name :
       {"ktime_add_safe", "to_ratio", "div64_u64", "__mptcp_expand_seq"}) {
    SCOPED_TRACE(Name);
    // call clock; push 3; push 5; call add; add esp,8; xor eax,edx; ret
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xe8, 15, 0,    0,    0,    0x6a, 3,    0x6a, 5,    0xe8,
                    17,   0,  0,    0,    0x83, 0xc4, 8,    0x31, 0xd0, 0xc3,
                    0xb8, 7,  0,    0,    0,    0xba, 13,   0,    0,    0,
                    0xc3, 3,  0x44, 0x24, 4,    0x13, 0x54, 0x24, 8,    0xc3});
    I.Symbols.front().Size = 20;
    I.addSymbol("ktime_get", Entry + 20, 11, true).Origin = NameOrigin::Stated;
    I.addSymbol(Name, Entry + 31, 9, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &CI = F.CallInfos.back();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      ASSERT_EQ(Op.Output.Size, 8u);
      ASSERT_TRUE(Op.IntegerCallSignature);
      const auto &Args = Op.IntegerCallSignature->Parameters;
      ASSERT_EQ(Args.size(), 4u);
      EXPECT_EQ(Args[0].Register, x86reg::RAX);
      EXPECT_EQ(Args[1].Register, x86reg::RDX);
      EXPECT_EQ(Args[2].StackOffset, 4);
      EXPECT_EQ(Args[3].StackOffset, 8);
      EXPECT_TRUE(C.contains("ktime_get()")) << C.str();
      EXPECT_TRUE(C.contains("__attribute__((regparm(2)))")) << C.str();
      EXPECT_TRUE(C.contains(Name)) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386CallbackForwardsPairThroughStackSetup) {
  // call eax; [xor edx,edx]; push 3; push 5; call add; add esp,8; ret
  // A redefinition of EDX disqualifies the callback as a pair producer.
  for (bool ReplaceHigh : {false, true}) {
    SCOPED_TRACE(ReplaceHigh);
    auto I = image(
        Arch::X86, BinaryFormat::ELF,
        {uint8_t(ReplaceHigh ? 0xff : 0x90), uint8_t(ReplaceHigh ? 0xd0 : 0x90),
         uint8_t(ReplaceHigh ? 0x31 : 0xff), uint8_t(ReplaceHigh ? 0xd2 : 0xd0),
         0x6a, 3, 0x6a, 5, 0xe8, 4, 0, 0, 0, 0x83, 0xc4, 8, 0xc3, 0xc3});
    I.Symbols.front().Size = 17;
    I.addSymbol("ktime_add_safe", Entry + 17, 1, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &Callback = F.CallInfos.front();
      EXPECT_TRUE(Callback.IsIndirect);
      EXPECT_EQ(F.Blocks[Callback.BlockId].Ops[Callback.OpIdx].Output.Size,
                ReplaceHigh ? 4u : 8u)
          << C.str();
      EXPECT_TRUE(C.contains("regparm(2)")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386ThreePairsHaveOnlyTwoRegisterWords) {
  // A pair in EDX:EAX and two pairs entirely on the stack. The helper
  // reads all six words but returns only the low word of its result.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0xb8, 1,  0,    0,    0,    0xba, 2,    0,    0,  0,   0x6a, 6,
             0x6a, 5,  0x6a, 4,    0x6a, 3,    0xe8, 4,    0,  0,   0,    0x83,
             0xc4, 16, 0xc3, 0x01, 0xd0, 3,    0x44, 0x24, 4,  3,   0x44, 0x24,
             8,    3,  0x44, 0x24, 12,   3,    0x44, 0x24, 16, 0xc3});
  I.Symbols.front().Size = 27;
  I.addSymbol("calc_pmtimer_ref", Entry + 27, 19, true).Origin =
      NameOrigin::Stated;
  for (va_t Extra : {InvalidVA, Entry + 27})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          ASSERT_EQ(Op.Output.Size, 4u);
          ASSERT_TRUE(Op.IntegerCallSignature);
          const auto &Args = Op.IntegerCallSignature->Parameters;
          ASSERT_EQ(Args.size(), 6u);
          EXPECT_EQ(Args[0].Register, x86reg::RAX);
          EXPECT_EQ(Args[1].Register, x86reg::RDX);
          for (unsigned J = 2; J < 6; ++J)
            EXPECT_EQ(Args[J].StackOffset, 4 * (J - 1));
          EXPECT_TRUE(C.contains("__attribute__((regparm(2)))")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Extra);
  I.Symbols.back().Name += ".other";
  EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + 27));
}

TEST(X86LinuxKernelSource, I386FeatureMasksLeaveECXUnused) {
  // Return the low half of the second mask and high half of the third.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x8b, 0x44, 0x24, 4, 0x8b, 0x54, 0x24, 16, 0xc3});
  I.Symbols.front().Name = "netdev_increment_features";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
    EXPECT_EQ(F.I386Regparm, 2u) << C.str();
    EXPECT_EQ(F.Params.size(), 6u) << C.str();
    EXPECT_TRUE(C.contains("regparm(2)")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386StackedPairCanBeTheEntireResult) {
  // The third argument occupies both stack words even if the first two
  // parameters are unused. Do not return EDX:EAX or put a half in ECX.
  for (const char *Name : {"passthru_features_check", "__blkg_prfill_u64",
                           "xxh64", "bpf_kfunc_call_test1"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x8b, 0x44, 0x24, 4, 0x8b, 0x54, 0x24, 8, 0xc3});
    I.Symbols.front().Name = Name;
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_TRUE(F.ReturnType);
      EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
      EXPECT_EQ(F.I386Regparm, 2u) << C.str();
      EXPECT_EQ(F.Params.size(),
                llvm::StringRef(Name) == "bpf_kfunc_call_test1" ? 7u : 4u)
          << C.str();
      EXPECT_TRUE(C.contains("regparm(2)")) << C.str();
      EXPECT_TRUE(C.contains("arg2") && C.contains("arg3")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386SeekWrapperJoinsFullOffsetAndError) {
  for (const char *Name :
       {"fixed_size_llseek", "no_seek_end_llseek_size", "no_seek_end_llseek"}) {
    SCOPED_TRACE(Name);
    // The success edge forwards EDX:EAX from a separately selected helper.
    // The error edge defines both halves locally and joins the same RET.
    // clang-format off
    std::vector<uint8_t> Code{
        0x83, 0x7c, 0x24, 4, 1, 0x77, 19,  // cmp whence,1; ja error
        0x6a, 5, 0x6a, 4, 0x6a, 3, 0x6a, 2, 0x6a, 1,
        0xe8, 16, 0, 0, 0, 0x83, 0xc4, 20, 0xc3,
        0xb8, 0xea, 0xff, 0xff, 0xff, 0xba, 0xff, 0xff, 0xff, 0xff,
        0xeb, 0xf3, 0xc3};
    // clang-format on
    const auto Size = Code.size() - 1;
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name = Name;
    I.Symbols.front().Size = Size;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("generic_file_llseek_size", Entry + Size, 1, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_TRUE(F.ReturnType);
      EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
      EXPECT_EQ(F.Params.size(),
                llvm::StringRef(Name) == "no_seek_end_llseek" ? 4u : 6u)
          << C.str();
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), 8u) << C.str();
      EXPECT_TRUE(C.contains("generic_file_llseek_size(")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386StackedNumberKeepsFollowingWord) {
  // Two register words, a stacked u64 and a final word (width, callback
  // or device pointer). No part of the stacked pair can occupy ECX.
  for (const char *Name : {"num_to_str", "__inet_hash_connect",
                           "mtrr_type_lookup", "iommu_dma_alloc_iova"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x6a, 13,   0x6a, 8,  0x6a, 9,    0xe8, 4,    0,  0,
                    0,    0x83, 0xc4, 12, 0xc3, 0x8b, 0x44, 0x24, 12, 0xc3});
    I.Symbols.front().Size = 15;
    I.addSymbol(Name, Entry + 15, 5, true).Origin = NameOrigin::Stated;
    for (va_t Other : {InvalidVA, Entry + 15})
      checkKernelProjection(
          I,
          [](const MedFunc &F, llvm::StringRef C) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &CI = F.CallInfos.front();
            ASSERT_EQ(CI.Args.size(), 5u) << C.str();
            // The trailing push can still be a frame load before promotion.
            const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
            ASSERT_TRUE(Op.IntegerCallSignature);
            const auto &Args = Op.IntegerCallSignature->Parameters;
            ASSERT_EQ(Args.size(), 5u);
            for (int J = 2; J < 5; ++J) {
              EXPECT_EQ(Args[J].Kind, SourceABICarrierKind::Stack);
              EXPECT_EQ(Args[J].StackOffset, (J - 1) * 4);
            }
            EXPECT_EQ(Op.Output.Size, 4u);
            EXPECT_TRUE(C.contains("13") || C.contains("0xD")) << C.str();
            EXPECT_TRUE(C.contains("regparm(2)")) << C.str();
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          },
          Other);
    if (llvm::StringRef(Name) == "iommu_dma_alloc_iova") {
      auto &Phys = I.addSymbol("phys_initrd_start", Entry + 64, 4, false);
      Phys.Origin = NameOrigin::Stated;
      EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry + 15));
      Phys.Size = 8;
      EXPECT_TRUE(x86LinuxCalls(I)->Pairs.contains(Entry + 15));
    }
  }
}

TEST(X86LinuxKernelSource, I386PatProtectionReturnsTheConfiguredPteWidth) {
  // A non-present entry is unchanged. On the other path clear NX in
  // the high half and the write bit in the low half of the PAE pair.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xa8, 1, 0x74, 9, 0x81, 0xe2, 0xff, 0xff, 0xff, 0x7f, 0x83,
                  0xe0, 0xfd, 0xc3});
  I.Symbols.front().Name = "static_protections";
  I.Symbols.front().Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  auto &Mask = I.addSymbol("__supported_pte_mask", Entry + 64, 4, false);
  Mask.Origin = NameOrigin::Stated;
  EXPECT_FALSE(x86LinuxCalls(I)->Pairs.contains(Entry));
  Mask.Size = 8;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_TRUE(F.ReturnType);
    EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386DeviceLookupTakesFullDeviceID) {
  // movzx edx,word [eax]; mov eax,vendor; xor ecx,ecx; call; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x0f, 0xb7, 0x10, 0xb8, 0x86, 0x80, 0, 0, 0x31, 0xc9, 0xe8, 1,
                  0, 0, 0, 0xc3, 0x89, 0xd0, 0xc3});
  I.Symbols.front().Size = 16;
  I.addSymbol("pci_get_device", Entry + 16, 3, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
    ASSERT_TRUE(Op.IntegerCallSignature);
    ASSERT_EQ(Op.IntegerCallSignature->Parameters.size(), 3u);
    EXPECT_EQ(Op.IntegerCallSignature->Parameters[1].Bytes, 4u);
    EXPECT_FALSE(C.contains("pci_get_device(uint32_t, uint8_t,")) << C.str();
    EXPECT_FALSE(C.contains("regparm(")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386SignedTestOfPointerCarrier) {
  // cmp eax,-4096; ja check; mov eax,[eax]; ret; check: test eax,eax;
  // jle fail; mov eax,1; ret; fail: xor eax,eax; ret
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x3d, 0, 0xf0, 0xff, 0xff, 0x77, 3, 0x8b, 0,    0xc3, 0x85, 0xc0,
             0x7e, 6, 0xb8, 1,    0,    0,    0, 0xc3, 0x31, 0xc0, 0xc3});
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
    if (C.contains("if ((uint32_t)(uintptr_t)arg0 <= 0xFFFFF000)"))
      EXPECT_TRUE(C.contains("if ((int32_t)(uintptr_t)arg0 > 0)")) << C.str();
    EXPECT_FALSE(C.contains("if ((uintptr_t)arg0 > 0)")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, SaveAroundNoArgumentCallIsNotForwarding) {
  // The three incoming words survive the call but the callee reads none.
  // push eax; push ecx; push edx; call worker; pop edx; pop ecx; pop eax; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x50, 0x51, 0x52, 0xe8, 4, 0, 0, 0, 0x5a, 0x59, 0x58, 0xc3,
                  0x31, 0xc0, 0xc3});
  I.Symbols.front().Size = 12;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 12, 3));
  I.Symbols.back().Name = "worker";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_TRUE(F.CallInfos.front().Args.empty());
      EXPECT_TRUE(F.Params.empty());
    }
    EXPECT_TRUE(Text.contains("worker()")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, RegparmWordsForwardToRequiredStackParameters) {
  // Caller: save ECX, push the two regparm inputs behind a constant, call
  // consume, discard three words, restore ECX. Only the first three stack
  // words are read by consume; ECX is a save, not a third parameter.
  auto I = image(
      Arch::X86, BinaryFormat::ELF,
      {0x51, 0x52, 0x50, 0x6a, 7, 0xe8, 5, 0, 0, 0, 0x83, 0xc4, 12, 0x59, 0xc3,
       // mov eax,[esp+4]; add eax,[esp+8]; xor eax,[esp+12]; ret
       0x8b, 0x44, 0x24, 4, 0x03, 0x44, 0x24, 8, 0x33, 0x44, 0x24, 12, 0xc3});
  I.Symbols.front().Size = 15;
  I.addSymbol("consume", Entry + 15, 13, true).Origin = NameOrigin::Stated;
  checkKernelProjection(
      I,
      [](const MedFunc &F, llvm::StringRef Text) {
        ASSERT_EQ(F.Params.size(), 2u) << Text.str();
        EXPECT_EQ(F.Params[0].RegOff, x86reg::RAX);
        EXPECT_EQ(F.Params[1].RegOff, x86reg::RDX);
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &Args = F.CallInfos.front().Args;
        ASSERT_EQ(Args.size(), 3u);
        EXPECT_TRUE(Args[0].isConst() && Args[0].ConstVal == 7);
        EXPECT_EQ(Args[1].RegOff, x86reg::RAX);
        EXPECT_EQ(Args[2].RegOff, x86reg::RDX);
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      },
      Entry + 15);
}

TEST(X86LinuxKernelSource, ForwardedNarrowArgumentsKeepTheirExtensions) {
  // movzx ecx,cl; movsx edx,dx; movzx eax,al; call consume; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x0f, 0xb6, 0xc9, 0x0f, 0xbf, 0xd2, 0x0f, 0xb6, 0xc0, 0xe8,
                  1,    0,    0,    0,    0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 15;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 15, 5));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.Params.size(), 3u);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), 3u);
    }
    EXPECT_TRUE(Text.contains("consume(")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, RegisterBetweenFillAndCallSetupSurvives) {
  // EDX is live across REP STOSD. Both EAX and ECX are rewritten
  // afterwards. The fill value and count are not the call operands.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x89, 0xc7, 0xba, 13,   0, 0,    0,    0x31, 0xc0, 0xb9, 5,   0, 0,
             0,    0xf3, 0xab, 0xb9, 7, 0,    0,    0,    0xb8, 11,   0,   0, 0,
             0xe8, 1,    0,    0,    0, 0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 32;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 32, 5));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 3u);
      EXPECT_EQ(Args[0].ConstVal, 11u);
      EXPECT_EQ(Args[1].ConstVal, 13u);
      EXPECT_EQ(Args[2].ConstVal, 7u);
    }
    EXPECT_TRUE(Text.contains("consume(0xB, 0xD, 7)")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ForwardingAddsToAnExistingStackPrefix) {
  // The unselected wrapper gets two words on the stack, then also
  // forwards EDX:EAX in ECX:EDX. ECX holds unrelated scratch.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xb9, 37,   0,    0,    0,    0x6a, 17,   0x6a, 13,   0xba,
                  11,   0,    0,    0,    0xb8, 7,    0,    0,    0,    0xe8,
                  3,    0,    0,    0,    0x59, 0x5a, 0xc3, 0x55, 0x89, 0xd1,
                  0x89, 0xc2, 0xb8, 3,    0,    0,    0,    0x89, 0xe5, 0xff,
                  0x75, 12,   0xff, 0x75, 8,    0xe8, 4,    0,    0,    0,
                  0x59, 0x5a, 0xc9, 0xc3, 0x01, 0xd0, 0x01, 0xc8, 0x03, 0x44,
                  0x24, 4,    0x03, 0x44, 0x24, 8,    0xc3});
  I.Symbols.front().Size = 27;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 27, 27));
  I.Symbols.back().Name = "pass_pairs";
  I.Symbols.push_back(Symbol::makeFunc(Entry + 54, 13));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 4u);
      EXPECT_EQ(Args[0].ConstVal, 7u);
      EXPECT_EQ(Args[1].ConstVal, 11u);
      EXPECT_EQ(Args[2].ConstVal, 13u);
      EXPECT_EQ(Args[3].ConstVal, 17u);
    }
    EXPECT_TRUE(Text.contains("pass_pairs(7, 0xB, 0xD, 0x11)")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, FillDoesNotConsumeIncomingDataRegister) {
  // EDX is not assigned locally. STOS modifies the count and cursor;
  // after new EAX and ECX setup the callee still receives entry EDX.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x89, 0xc7, 0x31, 0xc0, 0xb9, 2,    0,    0,    0,    0xf3, 0xab,
             0xb9, 7,    0,    0,    0,    0xb8, 11,   0,    0,    0,    0xe8,
             1,    0,    0,    0,    0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 27;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 27, 5));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.Params.size(), 2u);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 3u);
      EXPECT_EQ(Args[1].RegOff, F.Params[1].RegOff);
    }
    EXPECT_TRUE(Text.contains("consume(0xB, ") &&
                (Text.contains("arg1, 7)") || Text.contains("arg_1, 7)")))
        << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, LoopHeaderInheritsFrameFromSyntheticEntry) {
  // Entry is also a branch target. Only the synthetic root defines EBP.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x8b, 0x45, 0xf8, 0x85, 0xc0, 0x74, 0xf9, 0xc3});
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.Blocks.empty()) {
      EXPECT_EQ(F.Params.size(), 1u);
      EXPECT_GT(F.Blocks.size(), 2u);
    }
    EXPECT_TRUE(Text.contains("arg0")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, StackForwardingRequiresAnOverwrittenRegister) {
  // Three register arguments are set in the wrapper. The incoming ECX
  // is saved either for a fourth argument *after* reassigning ECX, or
  // for a matching pop, before ECX was set. The calls otherwise agree.
  for (bool Forward : {true, false}) {
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0xb8, 7,    0,    0,    0,    0xba, 11,   0,    0,    0,    0xb9,
               13,   0,    0,    0,    0xe8, 1,    0,    0,    0,    0xc3, 0x57,
               0x89, 0xcf, 0x90, 0x89, 0xd1, 0x89, 0xc2, 0xb8, 9,    0,    0,
               0,    0x57, 0xe8, 3,    0,    0,    0,    0x59, 0x5f, 0xc3, 0x01,
               0xd0, 0x01, 0xc8, 0x03, 0x44, 0x24, 4,    0xc3});
    I.Symbols.front().Size = 21;
    I.Symbols.push_back(Symbol::makeFunc(Entry + 21, 22));
    I.Symbols.back().Name = "wrapper";
    I.Symbols.push_back(Symbol::makeFunc(Entry + 43, 9));
    I.Symbols.back().Name = "consume";
    if (!Forward) {
      auto &Bytes = I.Segments.front().Data;
      Bytes[24] = 0x51;
      Bytes[34] = 0x90;
      Bytes[47] = 0xc3;
    }
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      if (!F.CallInfos.empty()) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        EXPECT_EQ(F.CallInfos.front().Args.size(), Forward ? 3u : 2u);
      }
      EXPECT_TRUE(
          Text.contains(Forward ? "wrapper(7, 0xB, 0xD)" : "wrapper(7, 0xB)"))
          << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, RestoredRegparmWordReachesNextCall) {
  // The excluded wrapper saves ECX in EDI across an ordinary call,
  // then explicitly restores it to the same argument position. The
  // stack operand must follow this restored register, not replace it.
  auto I = image(
      Arch::X86, BinaryFormat::ELF,
      {0x6a, 17,   0xb8, 7,    0,    0,    0,    0xba, 11,   0,    0,    0,
       0xb9, 13,   0,    0,    0,    0xe8, 2,    0,    0,    0,    0x59, 0xc3,
       0x55, 0x89, 0xe5, 0x57, 0x89, 0xcf, 0x56, 0x89, 0xc6, 0x89, 0xd0, 0xe8,
       19,   0,    0,    0,    0xff, 0x75, 8,    0x89, 0xf9, 0x89, 0xc2, 0x89,
       0xf0, 0xe8, 8,    0,    0,    0,    0x59, 0x5e, 0x5f, 0xc9, 0xc3, 0x31,
       0xc9, 0xc3, 0x01, 0xd0, 0x01, 0xc8, 0x03, 0x44, 0x24, 4,    0xc3});
  I.Symbols.front().Size = 24;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 24, 35));
  I.Symbols.back().Name = "wrapper";
  I.Symbols.push_back(Symbol::makeFunc(Entry + 59, 3));
  I.Symbols.back().Name = "first";
  I.Symbols.push_back(Symbol::makeFunc(Entry + 62, 9));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 4u);
      EXPECT_EQ(Args[2].ConstVal, 13u);
      EXPECT_EQ(Args[3].ConstVal, 17u);
    }
    EXPECT_TRUE(Text.contains("wrapper(7, 0xB, 0xD, 0x11)")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, FillKeepsEarlierSecondWordWithoutFreshCount) {
  // No ECX assignment follows REP STOSD. Its result is not an
  // argument, but EDX was explicitly set before the memory operation.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x89, 0xc7, 0x31, 0xc0, 0xb9, 2,    0,    0,    0,    0xba,
                  13,   0,    0,    0,    0xf3, 0xab, 0xb8, 11,   0,    0,
                  0,    0xe8, 1,    0,    0,    0,    0xc3, 0x01, 0xd0, 0xc3});
  I.Symbols.front().Size = 27;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 27, 3));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 2u);
      EXPECT_EQ(Args[0].ConstVal, 11u);
      EXPECT_EQ(Args[1].ConstVal, 13u);
    }
    EXPECT_TRUE(Text.contains("consume(0xB, 0xD)")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, FrameEpilogueDoesNotFillSparseRegisterHoles) {
  // test eax,eax; jg restore; mov [eax],ecx; restore: lea esp,[ebp-12];
  // pop ebx; pop esi; pop edi; pop ebp; ret. Only EAX and ECX carry data.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x7f, 2, 0x89, 0x08, 0x8d, 0x65, 0xf4, 0x5b, 0x5e,
                  0x5f, 0x5d, 0xc3});
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.Blocks.empty()) {
      ASSERT_EQ(F.Params.size(), 2u);
      EXPECT_NE(F.Params[0].RegOff, F.Params[1].RegOff);
      EXPECT_GE(F.Params[0].Id, 0);
      EXPECT_GE(F.Params[1].Id, 0);
    }
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ByteFillDoesNotReadAnUndefinedUpperCarrier) {
  for (auto A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(unsigned(A));
    // Preserve EBX. Only BL is initialized; the register copy does not
    // make the other bytes live at STOSB. Keep a low image object with
    // the same numeric value as the count.
    auto I = image(A, BinaryFormat::ELF,
                   {0x53, 0xb3, 0xff, 0xb9, 0, 2, 0, 0, 0x89, 0xd8, 0xf3, 0xaa,
                    0x31, 0xc0, 0x5b, 0xc3});
    Segment Low;
    Low.VA = 0x200;
    Low.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Low.Data.resize(32);
    Low.Size = Low.FileSz = Low.Data.size();
    I.Segments.insert(I.Segments.begin(), std::move(Low));
    I.addSymbol("count_collision", 0x200, 32, false).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
      auto Op =
          C.split("__builtin_ia32_rep_stos_state").second.split(';').first;
      EXPECT_FALSE(Op.empty()) << C.str();
      EXPECT_FALSE(Op.contains("count_collision")) << C.str();
      EXPECT_TRUE(Op.contains("0x200") || Op.contains("512")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, ScalarCounterSurvivesLoopCarriedRepCount) {
  // Two scalar zero seeds (xor ebx,ebx), a self edge and an update via
  // lea ebx,[rbx+1]. A mixed PHI summary alone cannot prove the count.
  // dec esi; jz exit; test esi,1; jnz loop; mov ecx,ebx; rep stosb;
  // lea ebx,[rbx+1]; jmp loop
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x53, 0x31, 0xc0, 0x31, 0xdb, 0x85, 0xf6, 0x78, 2,
                  0x31, 0xdb, 0xff, 0xce, 0x74, 0x11, 0xf7, 0xc6, 1,
                  0,    0,    0,    0x75, 0xf4, 0x89, 0xd9, 0xf3, 0xaa,
                  0x8d, 0x5b, 1,    0xeb, 0xeb, 0x5b, 0xc3});
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("rep stosb")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, NarrowRuntimeFieldIsNotAPartialRelocation) {
  // A writable cell supplies a runtime object. A separate 32-bit field in
  // that object supplies the complete, explicitly zero-extended target.
  auto I = image(
      Arch::X64, BinaryFormat::ELF,
      {0x48, 0x8b, 0x05, 0xf9, 0x0f, 0, 0, 0x8b, 0x40, 0x18, 0xff, 0xd0, 0xc3});
  Segment Data;
  Data.VA = Entry + 0x1000;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.resize(64);
  Data.Size = Data.FileSz = Data.Data.size();
  I.CodePtrRelocSlots.insert(Data.VA + 32);
  I.Segments.push_back(std::move(Data));
  // As with a separate per-CPU area, the scalar field offset falls in the
  // VA range of a segment that also holds unrelated relocation slots.
  Segment Low = I.Segments.back();
  Low.VA = 0;
  I.CodePtrRelocSlots.insert(32);
  I.Segments.insert(I.Segments.begin(), std::move(Low));
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("uint32_t")) << Text.str();
    EXPECT_TRUE(Text.contains("0x18") || Text.contains("+ 24")) << Text.str();
  });

  // Reading just the low half of a real relocated pointer still fails.
  auto &Code = I.Segments.at(1);
  Code.Data = {0x8b, 0x05, 0x1a, 0x10, 0, 0, 0xff, 0xd0, 0xc3};
  Code.Size = Code.FileSz = I.Symbols.front().Size = Code.Data.size();
  for (bool NoOpt : {false, true}) {
    llvm::LLVMContext Ctx;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.SourceProjection = O.LiftMode = true;
    O.NoOpt = NoOpt;
    O.OnlyFunctionEntries.insert(I.Entry);
    auto R = Pipeline().run(I, Ctx, O);
    EXPECT_FALSE(R.Success);
    EXPECT_TRUE(llvm::StringRef(R.Error).contains(
        "does not preserve the whole pointer"))
        << R.Error;
  }
}

TEST(X86LinuxKernelSource, RepCountWritebackIsNotThirdArgumentSetup) {
  // An unselected wrapper fills memory, reloads only EAX, then calls
  // another function. The REP count update does not imply an EDX input.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0xb8, 7, 0,    0,    0,    0xba, 11,   0,    0,    0,    0xe8, 1,
             0,    0, 0,    0xc3, 0x57, 0x53, 0x89, 0xc3, 0x89, 0xc7, 0xb9, 4,
             0,    0, 0,    0x31, 0xc0, 0xf3, 0xab, 0x89, 0xd8, 0xe8, 3,    0,
             0,    0, 0x5b, 0x5f, 0xc3, 0x83, 0xc0, 1,    0xc3});
  I.Symbols.front().Size = 16;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 16, 25));
  I.Symbols.back().Name = "fill";
  I.Symbols.push_back(Symbol::makeFunc(Entry + 41, 4));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), 1u);
    }
    EXPECT_TRUE(Text.contains("fill(7)")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, InheritedAndNewFrameBasesAreDistinct) {
  // A fragment jumps to the next block where EBP-8 is read. Contrast
  // a body that actually establishes a frame before the same load.
  for (bool Inherited : {true, false}) {
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0x55, 0x89, 0xe5, 0xeb, 1, 0x90, 0x8b, 0x45, 0xf8, 0x5d, 0xc3});
    if (Inherited) {
      auto &Bytes = I.Segments.front().Data;
      Bytes[0] = Bytes[1] = Bytes[2] = Bytes[9] = 0x90;
    }
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      if (!F.Blocks.empty()) {
        EXPECT_EQ(F.Params.size(), Inherited ? 1u : 0u);
      }
      if (Inherited) {
        EXPECT_TRUE(Text.contains("arg0")) << Text.str();
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, WideStackTailDoesNotDuplicateTheLastRegister) {
  // EDX:EAX is the first wide operand. The next wide operand cannot
  // straddle ECX and the stack. Its low word is pushed from ECX.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x55, 0x89, 0xe5, 0x6a, 4,    0x6a, 0,    0x51, 0xe8, 5,    0,
             0,    0,    0x83, 0xc4, 12,   0xc9, 0xc3, 0x01, 0xd0, 0x03, 0x44,
             0x24, 4,    0x03, 0x44, 0x24, 8,    0x03, 0x44, 0x24, 12,   0xc3});
  I.Symbols.front().Size = 18;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 18, 15));
  I.Symbols.back().Name = "consume_words";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      EXPECT_EQ(Call.IntegerRegisterArgCount, 2);
      ASSERT_EQ(Call.Args.size(), 5u);
      EXPECT_EQ(Call.Args.back().ConstVal, 4u);
      ASSERT_EQ(F.Params.size(), 3u);
      EXPECT_EQ(Call.Args[2].RegOff, F.Params[2].RegOff);
    }
    EXPECT_TRUE(Text.contains("consume_words(")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, TailTransferCarriesTheCurrentFrame) {
  // push ebp; mov ebp,esp; sub esp,8; mov [ebp-8],eax; jmp next
  // next: mov eax,[ebp-8]; leave; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xe5, 0x83, 0xec, 8,    0x89, 0x45, 0xf8, 0xe9,
                  1,    0,    0,    0,    0x90, 0x8b, 0x45, 0xf8, 0xc9, 0xc3});
  I.Symbols.front().Size = 14;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 15, 5));
  I.Symbols.back().Name = "next_fragment";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      ASSERT_EQ(F.CallInfos.front().Args.size(), 1u);
      const MedVar &Frame = F.CallInfos.front().Args.front();
      EXPECT_EQ(Frame.Kind, MedVar::Reg);
      EXPECT_GT(Frame.SSAVer, 0);
    }
    EXPECT_TRUE(Text.contains("next_fragment(")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ForwardedWordBindsAnExistingGap) {
  // EAX and ECX are used in arithmetic. EDX is copied to EAX for
  // the call; its incoming value must bind the gap left by ECX.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x01, 0xc8, 0x89, 0xc1, 0x89, 0xd0, 0xba, 7,    0,    0,    0,
             0xe8, 1,    0,    0,    0,    0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 17;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 17, 5));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.Params.size(), 3u);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 3u);
      EXPECT_GE(F.Params[1].Id, 0);
      EXPECT_EQ(F.Params[1].Id, Args[0].Id);
    }
    EXPECT_TRUE(Text.contains("consume(")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, SparseI386ForwarderRetainsThePhysicalCarrier) {
  // Read the private EBX input and pass it as EAX. EDX is set locally.
  // Only an untouched ECX belongs before EBX, not an unused EAX/EDX pair.
  for (bool Forward : {true, false}) {
    std::vector<uint8_t> Code{0x8b, 3, 0xba, 7, 0, 0, 0};
    if (!Forward)
      Code.insert(Code.end(), {0xb9, 9, 0, 0, 0});
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xc3});
    const auto Offset = Code.size();
    Code.insert(Code.end(), {1, 0xd0, 1, 0xc8, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Offset;
    I.addSymbol("consume_words", Entry + Offset, 5, true).Origin =
        NameOrigin::Stated;
    for (va_t Extra : {InvalidVA, Entry + Offset})
      checkKernelProjection(
          I,
          [&](const MedFunc &F, llvm::StringRef C) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &Args = F.CallInfos.front().Args;
            ASSERT_EQ(Args.size(), 3u) << C.str();
            ASSERT_EQ(F.Params.size(), Forward ? 2u : 1u) << C.str();
            EXPECT_EQ(F.Params.back().RegOff, x86reg::RBX);
            if (Forward) {
              EXPECT_EQ(F.Params.front().RegOff, x86reg::RCX);
              EXPECT_EQ(Args.back().RegOff, x86reg::RCX);
            } else {
              EXPECT_EQ(Args.back().ConstVal, 9u);
            }
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          },
          Extra);
  }
}

TEST(X86LinuxKernelSource, InheritedFrameKeepsForwardedAndStoredRegisters) {
  // In a split frame ESI reaches the call through EAX and EDI is the
  // stored value, not the base. EBP is the parent's frame pointer.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x89, 0xf0, 0xe8, 7, 0, 0, 0, 0x89, 0x7b, 4, 0x8b, 0x45, 0xf0,
                  0xc3, 0x8b, 0x00, 0xc3});
  I.Symbols.front().Size = 14;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 14, 3));
  I.Symbols.back().Name = "consume_pointer";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.Params.size(), 4u);
    EXPECT_EQ(F.Params[0].RegOff, x86reg::RBX);
    EXPECT_EQ(F.Params[1].RegOff, x86reg::RSI);
    EXPECT_EQ(F.Params[2].RegOff, x86reg::RDI);
    EXPECT_EQ(F.Params[3].RegOff, x86reg::RBP);
    EXPECT_TRUE(Text.contains("consume_pointer("));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, InheritedFrameKeepsOnlyForwardedRegparmWords) {
  // A cold continuation supplies EAX and ECX from its parent's frame.
  // Only EDX flows through untouched, unless the caller overwrites it.
  for (bool Forward : {true, false}) {
    SCOPED_TRACE(Forward);
    std::vector<uint8_t> Code;
    if (!Forward)
      Code.insert(Code.end(), {0xba, 7, 0, 0, 0}); // mov edx, 7
    Code.insert(Code.end(), {0x6a, 1, 0x8b, 0x4d, 4, 0x8b, 0x45, 0xe8, 0xe8, 4,
                             0, 0, 0, 0x83, 0xc4, 4, 0xc3});
    const size_t Offset = Code.size();
    // add eax,edx; add eax,ecx; add eax,[esp+4]; ret
    Code.insert(Code.end(), {1, 0xd0, 1, 0xc8, 3, 0x44, 0x24, 4, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Offset;
    I.addSymbol("consume_words", Entry + Offset, 9, true).Origin =
        NameOrigin::Stated;
    for (va_t Extra : {InvalidVA, Entry + Offset})
      checkKernelProjection(
          I,
          [&](const MedFunc &F, llvm::StringRef C) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &Args = F.CallInfos.front().Args;
            ASSERT_EQ(Args.size(), 4u) << C.str();
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
            ASSERT_EQ(F.Params.size(), Forward ? 2u : 1u) << C.str();
            EXPECT_EQ(F.Params.back().RegOff, x86reg::RBP);
            if (Forward) {
              EXPECT_EQ(F.Params.front().RegOff, x86reg::RDX);
              EXPECT_EQ(Args[1].RegOff, x86reg::RDX);
            } else {
              EXPECT_TRUE(Args[1].isConst());
              EXPECT_EQ(Args[1].ConstVal, 7u);
            }
          },
          Extra);
  }
}

TEST(X86LinuxKernelSource, InheritedFrameKeepsPushedLoadAddresses) {
  // push [ebx+4]; push [edi]; push 1; call log_words; add esp,12
  // mov eax,[ebp-20]; ret. EBX and EDI are addresses, not saved inputs.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xff, 0x73, 4,    0xff, 0x37, 0x6a, 1,    0xe8, 7,    0,
                  0,    0,    0x83, 0xc4, 12,   0x8b, 0x45, 0xec, 0xc3, 0xc3});
  I.Symbols.front().Size = 19;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 19, 1));
  I.Symbols.back().Name = "log_words";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.Params.size(), 3u);
    EXPECT_EQ(F.Params[0].RegOff, x86reg::RBX);
    EXPECT_EQ(F.Params[1].RegOff, x86reg::RDI);
    EXPECT_EQ(F.Params[2].RegOff, x86reg::RBP);
    EXPECT_TRUE(Text.contains("log_words("));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, SysVStackWordJoinsAtTheCall) {
  // Both incoming edges push the seventh argument. Neither value
  // dominates the call. The callee reads all six registers and [rsp+8].
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x85, 0xff, 0x74, 4,    0x6a, 0,    0xeb, 2,    0x6a,
                  1,    0xe8, 2,    0,    0,    0,    0x59, 0xc3, 0x8b,
                  0x44, 0x24, 8,    0x01, 0xf8, 0x01, 0xf0, 0x01, 0xd0,
                  0x01, 0xc8, 0x44, 0x01, 0xc0, 0x44, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 17;
  I.addSymbol("consume_seven", Entry + 17, 19, true).Origin =
      NameOrigin::Stated;
  // A template at zero must not relocate either flag to a pointer.
  I.LoadsAtLinkAddress = true;
  Segment Area;
  Area.VA = 0;
  Area.Size = Area.FileSz = 16;
  Area.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Area.Data.resize(Area.Size);
  Section Template;
  Template.Name = ".data..percpu";
  Template.VA = Area.VA;
  Template.Size = Template.FileSz = Area.Size;
  Template.Flags = Area.Flags;
  I.Segments.insert(I.Segments.begin(), std::move(Area));
  I.Sections.push_back(Template);
  for (va_t Other : {InvalidVA, Entry + 17})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &Args = F.CallInfos.front().Args;
          ASSERT_EQ(Args.size(), 7u) << C.str();
          EXPECT_NE(Args.back().Kind, MedVar::Unspecified);
          EXPECT_FALSE(Args.back().isConst());
          std::set<uint64_t> Incoming;
          for (const auto &Block : F.Blocks)
            for (const auto &Phi : Block.Phis)
              if (Phi.Output == Args.back())
                for (const auto &[Pred, Value] : Phi.Args)
                  if (Value.isConst()) {
                    EXPECT_EQ(Value.Provenance,
                              ConstantAddressProvenance::Scalar);
                    Incoming.insert(Value.ConstVal);
                  }
          EXPECT_EQ(Incoming, (std::set<uint64_t>{0, 1})) << C.str();
          EXPECT_TRUE(C.contains("consume_seven("));
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Other);
}

TEST(X86LinuxKernelSource, RegparmStackTailJoinsBeforeSharedPush) {
  // EDX:EAX, then three stack words. The middle word depends on the
  // predecessor and the last one agrees. Both paths have the same depth.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x74, 6,    0x6a, 9,    0x6a, 5,    0xeb, 4,
                  0x6a, 9,    0x6a, 7,    0x6a, 3,    0xe8, 4,    0,    0,
                  0,    0x83, 0xc4, 12,   0xc3, 0x01, 0xd0, 0x03, 0x44, 0x24,
                  4,    0x03, 0x44, 0x24, 8,    0x03, 0x44, 0x24, 12,   0xc3});
  I.Symbols.front().Size = 25;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 25, 15));
  I.Symbols.back().Name = "consume_words";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Call = F.CallInfos.front();
    ASSERT_EQ(Call.Args.size(), 5u);
    EXPECT_EQ(Call.IntegerRegisterArgCount, 2);
    ASSERT_TRUE(Call.Args[2].isConst());
    EXPECT_EQ(Call.Args[2].ConstVal, 3u);
    EXPECT_FALSE(Call.Args[3].isConst());
    EXPECT_NE(Call.Args[3].Kind, MedVar::Unspecified);
    EXPECT_EQ(Call.Args[4].ConstVal, 9u);
    EXPECT_TRUE(Text.contains("consume_words("));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, RegparmPushJoinOnLoopCarriedStack) {
  // Both arms push two words from the same loop-carried ESP; a third
  // push is shared. The callee returns zero to retry the setup.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x53, 0x89, 0xc3, 0x85, 0xdb, 0x74, 6,    0x6a, 9,    0x6a, 5,
             0xeb, 4,    0x6a, 9,    0x6a, 7,    0x6a, 3,    0x89, 0xd8, 0xba,
             1,    0,    0,    0,    0xe8, 9,    0,    0,    0,    0x83, 0xc4,
             12,   0x85, 0xc0, 0x74, 0xdd, 0x5b, 0xc3, 0x01, 0xd0, 0x03, 0x44,
             0x24, 4,    0x03, 0x44, 0x24, 8,    0x03, 0x44, 0x24, 12,   0xc3});
  I.Symbols.front().Size = 40;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 40, 15));
  I.Symbols.back().Name = "retry_words";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 5u);
    EXPECT_EQ(Args[2].ConstVal, 3u);
    EXPECT_NE(Args[3].Kind, MedVar::Unspecified);
    EXPECT_FALSE(Args[3].isConst());
    EXPECT_EQ(Args[4].ConstVal, 9u);
    EXPECT_TRUE(Text.contains("retry_words("));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, SplitPushesRequireDisjointFrameSpills) {
  // Each diamond either pushes and discards a word or skips it.
  // Their interlocking SP joins precede two different argument setups.
  // Only one arm spills through EBP after pushing the common last word.
  for (bool Overlap : {false, true}) {
    SCOPED_TRACE(Overlap);
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5};
    constexpr unsigned Frame = 8;
    Code.insert(Code.end(), {0x83, 0xec, Frame});
    const auto Loop = Code.size();
    for (unsigned K = 0; K < 32; ++K)
      Code.insert(Code.end(),
                  {0x83, 0xf8, uint8_t(K), 0x74, 4, 0x50, 0x83, 0xc4, 4});
    Code.insert(Code.end(), {0x85, 0xc0, 0x74, 12, 0x6a, 9, 0x88, 0x85});
    const auto Disp = Code.size();
    Code.resize(Disp + 4);
    llvm::support::endian::write32le(Code.data() + Disp,
                                     Overlap ? -(Frame + 1) : -1);
    Code.insert(Code.end(),
                {0x6a, 5,    0xeb, 4,    0x6a, 9,    0x6a, 7,    0x6a,
                 3,    0xba, 1,    0,    0,    0,    0xe8, 13,   0,
                 0,    0,    0x83, 0xc4, 12,   0x85, 0xc0, 0x0f, 0x84});
    const auto End = Code.size();
    Code.resize(End + 4);
    llvm::support::endian::write32le(Code.data() + End, Loop - End - 4);
    Code.insert(Code.end(), {0xc9, 0xc3});
    const auto Size = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0, 0x03, 0x44, 0x24, 4, 0x03, 0x44, 0x24,
                             8, 0x03, 0x44, 0x24, 12, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Size;
    I.addSymbol("consume_words", Entry + Size, 15, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 5u);
      EXPECT_EQ(Args[2].ConstVal, 3u);
      EXPECT_NE(Args[3].Kind, MedVar::Unspecified);
      EXPECT_FALSE(Args[3].isConst());
      EXPECT_EQ(Args[4].Kind == MedVar::Unspecified, Overlap) << C.str();
      if (!Overlap) {
        ASSERT_TRUE(Args[4].isConst());
        EXPECT_EQ(Args[4].ConstVal, 9u);
      }
      EXPECT_EQ(C.contains("no recovered"), Overlap) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, StackOnlySplitPushesExcludeAdjacentLocal) {
  // A spill at the bottom of the local frame is adjacent to the last
  // pushed word. Its address is known but it is not a variadic argument,
  // however many joins the proof of the call's stack pointer crosses.
  for (const unsigned Arms : {0u, 2u, 32u}) {
    SCOPED_TRACE(Arms);
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5, 0x83, 0xec, 8};
    const auto Loop = Code.size();
    for (unsigned K = 0; K < Arms; ++K)
      Code.insert(Code.end(),
                  {0x83, 0xf8, uint8_t(K), 0x74, 4, 0x50, 0x83, 0xc4, 4});
    Code.insert(Code.end(),
                {0x89, 0x45, 0xf8, // mov [ebp-8],eax
                 0x85, 0xc0, 0x74, 4,    0x6a, 5,    0xeb,
                 2,    0x6a, 5,    0x8d, 0x45, 0xfc,    // lea eax,[ebp-4]
                 0x6a, 4,    0x6a, 3,    0x50, 0x6a, 1, // dynamic format
                 0xe8, 13,   0,    0,    0,    0x83, 0xc4,
                 20,   0x85, 0xc0, 0x0f, 0x84});
    const auto End = Code.size();
    Code.resize(End + 4);
    llvm::support::endian::write32le(Code.data() + End, Loop - End - 4);
    Code.insert(Code.end(), {0xc9, 0xc3});
    const auto Size = Code.size();
    Code.insert(Code.end(), {0x8b, 0x44, 0x24, 4, 0x03, 0x44, 0x24, 8, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Size;
    I.addSymbol("trace_seq_printf", Entry + Size, 9, true).Origin =
        NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 5u) << C.str();
      EXPECT_EQ(Args[0].ConstVal, 1u);
      EXPECT_EQ(Args[2].ConstVal, 3u);
      EXPECT_EQ(Args[3].ConstVal, 4u);
      EXPECT_EQ(Args[4].ConstVal, 5u);
    });
  }
}

TEST(X86LinuxKernelSource, BalancedPopsBeforeSplitPushesHaveACommonBase) {
  // One path pops a second earlier push. Neither popped word is an
  // argument. The loop prevents using the entry SP as an absolute base.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x53, 0x89, 0xc3, 0x6a, 0,    0x59, 0x85, 0xdb, 0x74, 6,    0x6a,
             9,    0x6a, 5,    0xeb, 7,    0x6a, 8,    0x59, 0x6a, 9,    0x6a,
             7,    0x6a, 3,    0x89, 0xd8, 0xba, 2,    0,    0,    0,    0xe8,
             9,    0,    0,    0,    0x83, 0xc4, 12,   0x85, 0xc0, 0x74, 0xd7,
             0x5b, 0xc3, 0x01, 0xd0, 0x03, 0x44, 0x24, 4,    0x03, 0x44, 0x24,
             8,    0x03, 0x44, 0x24, 12,   0xc3});
  I.Symbols.front().Size = 46;
  I.addSymbol("consume_pushed", Entry + 46, 15, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 5u) << Text.str();
    EXPECT_EQ(Args[2].ConstVal, 3u);
    EXPECT_FALSE(Args[3].isConst());
    EXPECT_NE(Args[3].Kind, MedVar::Unspecified);
    EXPECT_EQ(Args[4].ConstVal, 9u);
  });
}

TEST(X86LinuxKernelSource, PushfJoinsComputedAndIncomingAuxiliaryCarry) {
  // TEST leaves AF unspecified on one edge. ADD defines it on the other.
  // The PUSHF image must select just that bit, not discard ADD's carry.
  for (Arch A : {Arch::X86, Arch::X64}) {
    auto I = image(A, BinaryFormat::ELF,
                   {0x85, 0xc0, 0x74, 3, 0x83, 0xc0, 1, 0x9c, 0x58, 0xc3});
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
      EXPECT_TRUE(Text.contains("__readeflags")) << Text.str();
      EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, PushfJoinsComputedFlagsWithNativeCallState) {
  // test eax,eax; jz save; call change; save: pushfd; pop eax; ret.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x74, 5, 0xe8, 3, 0, 0, 0, 0x9c, 0x58, 0xc3, 0x83,
                  0xc0, 7, 0xc3});
  I.Symbols.front().Size = 12;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 12, 4));
  I.Symbols.back().Name = "change_flags";
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("__readeflags"));
    EXPECT_TRUE(Text.contains("change_flags("));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, FrameStoresReadNativeInputsBeforeTheCall) {
  // push ecx; push edx; push eax; mov eax,esp; call consume; add esp,12; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x51, 0x52, 0x50, 0x89, 0xe0, 0xe8, 4, 0, 0, 0, 0x83, 0xc4,
                  12, 0xc3, 0x8b, 0x00, 0xc3});
  I.Symbols.front().Size = 14;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 14, 3));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    for (auto R : {x86reg::RAX, x86reg::RDX, x86reg::RCX}) {
      if (llvm::any_of(F.Params,
                       [=](const MedVar &P) { return P.RegOff == R; }))
        continue;
      auto Name =
          llvm::StringRef(getTargetRegInfo(Arch::X86).GetRegName(R, 4)).lower();
      EXPECT_EQ(Text.count("mov{l %%" + Name + ","), 1u);
    }
  });
}

TEST(X86LinuxKernelSource, AssemblyStoreReturnsStatusInThePointerRegister) {
  // mov eax,7; mov ecx,ptr; call __put_user_4; add eax,ecx; ret
  // The status is in ECX, while EAX still holds the stored word.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xb8, 7, 0, 0,    0,    0xb9, 0x78, 0x56, 0x34, 0x12, 0xe8, 3,
                  0,    0, 0, 0x01, 0xc8, 0xc3, 0x89, 0x01, 0x31, 0xc9, 0xc3});
  I.Symbols.front().Size = 18;
  auto S = Symbol::makeFunc(Entry + 18, 5);
  S.Name = "__put_user_4";
  S.Origin = NameOrigin::Stated;
  I.Symbols.push_back(S);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 2u);
    ASSERT_TRUE(Args[0].isConst() && Args[1].isConst());
    EXPECT_EQ(Args[0].ConstVal, 7u);
    EXPECT_EQ(Args[1].ConstVal, 0x12345678u);
    EXPECT_TRUE(Text.contains("__put_user_4"));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, I386UserStoreKeepsPairAndReturnsPointerStatus) {
  // The first two words are the value, not one value and one pointer.
  // Both halves remain live on the success path.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x53, 0xe8, 13,   0,    0,    0,    0x5b, 0x85, 0xc9, 0x75,
                  3,    0x01, 0xd0, 0xc3, 0x89, 0xc8, 0xc3, 0x90, 0x90, 0x89,
                  0xcb, 0x89, 0x01, 0x89, 0x51, 4,    0x31, 0xc9, 0xc3});
  I.Symbols.front().Size = 17;
  I.addSymbol("__put_user_8", Entry + 19, 10, true).Origin = NameOrigin::Stated;
  checkKernelProjection(
      I,
      [](const MedFunc &F, llvm::StringRef C) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &CI = F.CallInfos.front();
        EXPECT_EQ(CI.Args.size(), 3u);
        EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.RegOff,
                  x86reg::RCX);
        EXPECT_TRUE(C.contains("__put_user_8(")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      },
      Entry + 19);
}

TEST(X86LinuxKernelSource, Amd64UserStoreBindsTheValueAndReturnsCX) {
  // A store consumes a view of AX and all of CX. Success uses the
  // original AX and DX; failure returns the sign-extended status in ECX.
  for (unsigned Width : {1u, 2u, 4u, 8u})
    for (bool Inner : {false, true}) {
      const auto Name =
          std::string(Inner ? "__put_user_nocheck_" : "__put_user_") +
          std::to_string(Width);
      SCOPED_TRACE(Name);
      // clang-format off
      std::vector<uint8_t> Code{
          0x53, 0x48, 0x89, 0xf8, 0x48, 0x89, 0xf1,
          0xe8, 0, 0, 0, 0, 0x5b, 0x85, 0xc9, 0x75, 4,
          0x48, 0x01, 0xd0, 0xc3, 0x48, 0x63, 0xc1, 0xc3};
      // clang-format on
      const auto End = Code.size();
      llvm::support::endian::write32le(Code.data() + 8, End - 12);
      if (!Inner)
        Code.insert(Code.end(), {0x48, 0x89, 0xcb}); // mov rbx,rcx
      if (Width == 8 || Width == 2)
        Code.push_back(Width == 8 ? 0x48 : 0x66);
      Code.push_back(Width == 1 ? 0x88 : 0x89);
      Code.insert(Code.end(), {1, 0x31, 0xc9, 0xc3});
      const auto Size = Code.size() - End;
      auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Size = End;
      I.addSymbol(Name, Entry + End, Inner ? 0 : Size, !Inner).Origin =
          NameOrigin::Stated;
      bool WithDefinition = false;
      auto Check = [&](const MedFunc &F, llvm::StringRef C) {
        // A fully bound machine call need not have a separate inferred
        // C CallInfo. Check its actual register operands in every mode.
        ASSERT_FALSE(F.Blocks.empty());
        const auto &Ops = F.Blocks.front().Ops;
        const auto It = llvm::find_if(
            Ops, [](const MedOp &Op) { return Op.Opcode == NdOp::CALL; });
        ASSERT_NE(It, Ops.end()) << C.str();
        const auto &Call = *It;
        ASSERT_TRUE(Call.IntegerCallSignature) << C.str();
        const auto &Args = Call.IntegerCallSignature->Parameters;
        ASSERT_EQ(Args.size(), 2u);
        EXPECT_EQ(Args[0].Register, x86reg::RAX);
        EXPECT_EQ(Args[0].Bytes, Width);
        EXPECT_EQ(Args[1].Register, x86reg::RCX);
        EXPECT_EQ(Args[1].Bytes, 8u);
        EXPECT_EQ(Call.Output.RegOff, x86reg::RCX);
        EXPECT_EQ(Call.Output.Size, 4u);
        EXPECT_EQ(llvm::any_of(F.CallClobbers,
                               [&](const auto &Clobber) {
                                 return Clobber.CallSiteId == Call.CallSiteId &&
                                        Clobber.Value.RegOff == x86reg::RBX;
                               }),
                  !Inner);
        EXPECT_TRUE(C.contains(Name + "(")) << C.str();
        if (WithDefinition)
          EXPECT_TRUE(C.contains("int32_t " + Name + "(")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      };
      checkKernelProjection(I, Check);
      WithDefinition = true;
      if (!Inner)
        checkKernelProjection(I, Check, Entry + End);
      I.BytePatchRanges.emplace_back(Entry + End, 1);
      EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + End));
    }
}

TEST(X86LinuxKernelSource, JoinReadsTheHighHalfOfTheHelperResult) {
  // test eax,eax; jz zero; call __get_user_4; jmp join;
  // zero: xor edx,edx; join: mov eax,edx; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x85, 0xc0, 0x74, 7,    0xe8, 7,    0,    0,    0,    0xeb, 2,
                  0x31, 0xd2, 0x89, 0xd0, 0xc3, 0x8b, 0x10, 0x31, 0xc0, 0xc3});
  I.Symbols.front().Size = 16;
  auto S = Symbol::makeFunc(Entry + 16, 5);
  S.Name = "__get_user_4";
  S.Origin = NameOrigin::Stated;
  I.Symbols.push_back(S);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    EXPECT_EQ(F.CallInfos.front().Args.size(), 1u);
    EXPECT_TRUE(Text.contains("__get_user_4"));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    EXPECT_TRUE(llvm::any_of(F.Blocks, [](const MedBlock &B) {
      return llvm::any_of(B.Ops, [](const MedOp &Op) {
        return Op.Opcode == NdOp::CALL && Op.Output.Size == 8;
      });
    }));
  });
}

TEST(X86LinuxKernelSource, OmittedPairIsComparedAcrossAJoin) {
  for (bool Overwrite : {false, true}) {
    SCOPED_TRACE(Overwrite);
    // One arm saves the low result in ECX; the other supplies a pair.
    // The common CMP/SBB reads the high result only after the join.
    const uint8_t ModRM = Overwrite ? 0xd2 : 0xc0;
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0x85, 0xc0, 0x74, 11,                // test eax,eax; jz other
               0xe8, 22,   0,    0,     0,          // call pair_source
               0x89, 0xc1, 0x31, ModRM,             // ecx=eax; clear eax or edx
               0xeb, 6,                             // jmp join
               0x31, 0xc9, 0x31, 0xd2,  0x42, 0x42, // other
               0xb8, 7,    0,    0,     0,          // join: mov eax,7
               0x39, 0xc8, 0x19, 0xd0,  0xc3, // cmp eax,ecx; sbb eax,edx; ret
               0xb8, 2,    0,    0,     0,    0xba, 3, 0, 0, 0, 0xc3});
    I.Symbols.front().Size = 31;
    auto S = Symbol::makeFunc(Entry + 31, 11);
    S.Name = "pair_source";
    S.Origin = NameOrigin::Stated;
    I.Symbols.push_back(S);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      unsigned Wide = 0;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Output.Size == 8)
            ++Wide;
      EXPECT_EQ(Wide, Overwrite ? 0u : 1u) << Text.str();
      EXPECT_TRUE(Text.contains("pair_source(")) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, FatalBranchPreservesLiveAlternative) {
  // mov ecx,17; test eax,eax; jz live; call fortify_panic;
  // live: mov eax,ecx; ret. The live path must not read a clobber.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xb9, 17, 0, 0, 0, 0x85, 0xc0, 0x74, 5, 0xe8, 3, 0, 0, 0,
                  0x89, 0xc8, 0xc3, 0x0f, 0x0b});
  I.Symbols.front().Size = 17;
  auto S = Symbol::makeFunc(Entry + 17, 2);
  S.Name = "fortify_panic";
  S.Origin = NameOrigin::Stated;
  I.Symbols.push_back(S);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("fortify_panic("));
    EXPECT_TRUE(Text.contains("return 17") || Text.contains("0x11"))
        << Text.str();
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    EXPECT_TRUE(llvm::any_of(F.Blocks, [](const MedBlock &B) {
      return llvm::any_of(B.Ops, [](const MedOp &Op) {
        return Op.Opcode == NdOp::CALL && Op.DoesNotReturn;
      });
    }));
  });
}

TEST(X86LinuxKernelSource, CopyKeepsArgumentsButReplacesTheCount) {
  // EAX and EDX are set before the copy, ECX is replaced after it.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x89, 0xc7, 0x89, 0xd6, 0xb8, 11,   0,    0, 0, 0xba,
                  13,   0,    0,    0,    0xb9, 4,    0,    0, 0, 0xf3,
                  0xa5, 0xb9, 7,    0,    0,    0,    0xe8, 1, 0, 0,
                  0,    0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Size = 32;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 32, 5));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 3u);
    ASSERT_TRUE(Args[0].isConst() && Args[1].isConst() && Args[2].isConst());
    EXPECT_EQ(Args[0].ConstVal, 11u);
    EXPECT_EQ(Args[1].ConstVal, 13u);
    EXPECT_EQ(Args[2].ConstVal, 7u);
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ResetDefinesTheControlWordForIntegerStore) {
  // call; fninit; fld1; fistp dword ptr [ebx]; ret.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xe8, 7, 0, 0, 0, 0xdb, 0xe3, 0xd9, 0xe8, 0xdb, 0x1b, 0xc3,
                  0xdb, 0xe2, 0xc3});
  I.Symbols.front().Size = 12;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 12, 3));
  I.Symbols.back().Name = "enter_fp";
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("fninit")) << Text.str();
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    EXPECT_FALSE(Text.contains("incoming register has")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, GuestVersionBindsOnlyTheDocumentedInputs) {
  for (uint8_t Command : {10, 11}) {
    // The same instruction with a different command keeps the entire
    // generic register exchange. The result packet is never shortened.
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x53, 0xb8, 0x68, 0x58, 0x4d,    0x56, 0xbb, 0xff,
                    0xff, 0xff, 0xff, 0xb9, Command, 0,    0,    0,
                    0x31, 0xd2, 0x0f, 0x01, 0xc1,    0x5b, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_TRUE(Text.contains("volatile(\"vmcall\"")) << Text.str();
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
              Op.Inputs[0].ConstVal == uint64_t(Intrinsic::X86GuestVmcall)) {
            ++Calls;
            EXPECT_EQ(Op.Output.Size, 64u);
            const auto Shape = x86SystemStateMedShape(Op, Arch::X64);
            EXPECT_EQ(Shape.ExchangeMask.has_value(), Command == 10);
            EXPECT_EQ(Shape.Arguments, Command == 10 ? 5u : 7u);
            if (Shape.ExchangeMask) {
              EXPECT_EQ(*Shape.ExchangeMask, 15u);
              auto Bad = Shape;
              Bad.ExchangeMask = 7;
              EXPECT_FALSE(
                  x86SystemStateShapeIsValid(Intrinsic::X86GuestVmcall, Bad));
            }
          }
      EXPECT_EQ(Calls, 1u);
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

static BinaryImage paravirtSlotImage(const char *Name,
                                     llvm::ArrayRef<uint8_t> Body, bool Match) {
  // mov rbx,rdi; call *pv_ops(%rip); movl $7,(%rbx); ret.
  auto I = image(
      Arch::X64, BinaryFormat::ELF,
      {0x48, 0x89, 0xfb, 0xff, 0x15, 0x17, 0, 0, 0, 0xc7, 3, 7, 0, 0, 0, 0xc3});
  auto &Text = I.Segments.front();
  Text.Data.insert(Text.Data.end(), Body.begin(), Body.end());
  Text.Data.resize(64);
  Text.Size = Text.FileSz = Text.Data.size();
  llvm::support::endian::write64le(Text.Data.data() + 32, Entry + 16);
  llvm::support::endian::write64le(Text.Data.data() + 48, Entry + 3);
  Text.Data[56] = Match ? 0 : 1;
  Text.Data[57] = 6;
  auto S = Symbol::makeFunc(Entry + 16, Body.size());
  S.Name = Name;
  S.Origin = NameOrigin::Stated;
  I.Symbols.push_back(S);
  Symbol Table;
  Table.Name = "pv_ops";
  Table.Addr = Entry + 32;
  Table.Origin = NameOrigin::Stated;
  Table.Size = 16;
  I.Symbols.push_back(Table);
  Section Record;
  Record.Name = ".parainstructions";
  Record.VA = Entry + 48;
  Record.Size = Record.FileSz = 16;
  I.Sections.push_back(Record);
  return I;
}

TEST(X86LinuxKernelSource, ColdFrameCrossesOnlyVerifiedParavirtSlots) {
  // The original indirect call is mutable. Only the matching patch record
  // establishes a balanced paravirt call before the jump into the cold part.
  for (bool Match : {false, true}) {
    auto I = paravirtSlotImage("pv_native_irq_enable", {0xfb, 0xc3}, Match);
    auto &Text = I.Segments.front();
    const uint8_t Hot[] = {0x48, 0x83, 0xec, 0x10,       // sub rsp,16
                           0xff, 0x15, 22,   0,    0, 0, // call *pv_ops(%rip)
                           0xeb, 52};                    // jmp cold
    llvm::copy(Hot, Text.Data.begin());
    llvm::support::endian::write64le(Text.Data.data() + 48, Entry + 4);
    const uint8_t Cold[] = {0x0f, 0xb6, 0x44, 0x24, 7,    0x88,
                            7,    0x48, 0x83, 0xc4, 0x10, 0xc3};
    I.Entry = Entry + Text.Data.size();
    llvm::append_range(Text.Data, Cold);
    Text.Size = Text.FileSz = Text.Data.size();
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = sizeof(Hot);
    I.addSymbol("sample.cold", I.Entry, sizeof(Cold), true).Origin =
        NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    ASSERT_EQ(x86LinuxCalls(I)->ParavirtSites.contains(Entry + 4), Match);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const bool Seeded = llvm::any_of(
          F.MutableStackParamHomes, [](auto Home) { return Home.second == 0; });
      const bool Extract = C.contains(">> 56") || C.contains(">> 0x38");
      EXPECT_EQ(Seeded || Extract, Match) << C.str();
      if (Match)
        EXPECT_FALSE(C.contains("var_7") || C.contains("__builtin_trap"))
            << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, ColdFrameChecksBothJumpLabelStates) {
  for (bool Taken : {false, true}) {
    // Either installed state has another possible path with an extra push.
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x83, 0xec, 0x10, uint8_t(Taken ? 0xeb : 0x66),
                    uint8_t(Taken ? 1 : 0x90), 0x50, 0xeb, 0, 0xc3});
    markLinkedKernel(I);
    auto Sites = std::make_shared<X86LinuxPatchSites>();
    Sites->ColdParts.try_emplace(Entry + 9,
                                 X86LinuxPatchSites::ColdPart{Entry, 9, 1});
    Sites->Jumps.push_back(
        {Entry + 4, Entry + 16, Entry + 7, Entry + 32, 2, Taken});
    I.X86LinuxSites = Sites;
    MedFunc F;
    F.Entry = Entry + 9;
    EXPECT_FALSE(x86LinuxColdFrame(I, F));
  }
}

TEST(X86LinuxKernelSource,
     IrqSlotRequiresMatchingPatchRecordAndKeepsLiteralStore) {
  for (bool Match : {true, false}) {
    auto I = paravirtSlotImage("pv_native_irq_disable", {0xfa, 0xc3}, Match);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Source) {
      EXPECT_FALSE(Source.contains("v_1_0")) << Source.str();
      bool Indirect = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            Indirect = true;
            EXPECT_EQ(Op.Output.Size == 0, Match);
            EXPECT_EQ(Op.CallPreservedGPRs == 0xffff, Match);
          }
      EXPECT_TRUE(Indirect);
    });
  }
}

TEST(X86LinuxKernelSource, ReadCR2SlotReturnsAXAndPreservesArgumentRegisters) {
  for (unsigned Variant : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Variant);
    auto I = paravirtSlotImage("pv_native_read_cr2",
                               {0x0f, 0x20, uint8_t(Variant == 1 ? 0xd8 : 0xd0),
                                uint8_t(Variant == 2 ? 0x90 : 0xc3)},
                               Variant != 3);
    // Keep the original DI and the new AX live across the mutable slot.
    auto &Code = I.Segments.front().Data;
    Code[9] = 0x48;
    Code[10] = 0x89;
    Code[11] = 0x07; // mov [rdi],rax
    Code[12] = 0xc3;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Opcode != NdOp::INDIR_CALL)
            continue;
          ++Calls;
          EXPECT_EQ(Op.CallPreservedGPRs, Variant ? 0u : 0xfffeu);
          if (!Variant) {
            ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
            EXPECT_TRUE(Op.IntegerCallSignature->Parameters.empty());
            EXPECT_EQ(Op.Output.Size, 8u);
            EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          }
        }
      EXPECT_EQ(Calls, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, PageWordSlotPreservesRegistersButRemainsMutable) {
  for (unsigned Variant : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Variant);
    auto I = paravirtSlotImage("_paravirt_ident_64",
                               {0x48, 0x89, uint8_t(Variant == 1 ? 0xf0 : 0xf8),
                                uint8_t(Variant == 2 ? 0x90 : 0xc3)},
                               Variant != 3);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Opcode != NdOp::INDIR_CALL)
            continue;
          ++Calls;
          EXPECT_EQ(Op.CallPreservedGPRs, Variant ? 0u : 0xfffeu);
          if (Variant) {
            EXPECT_FALSE(Op.IntegerCallSignature);
            continue;
          }
          ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
          const auto &Params = Op.IntegerCallSignature->Parameters;
          ASSERT_EQ(Params.size(), 1u);
          EXPECT_EQ(Params.front().Register, x86reg::RDI);
          EXPECT_EQ(Params.front().Bytes, 8u);
          EXPECT_EQ(Op.Output.Size, 8u);
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        }
      EXPECT_EQ(Calls, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, OrdinaryParavirtSlotsKeepNormalCallClobbers) {
  const auto Check = [](const char *Name, llvm::ArrayRef<uint8_t> Body,
                        int Args, bool Match = true) {
    SCOPED_TRACE(Name);
    auto I = paravirtSlotImage(Name, Body, Match);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Opcode != NdOp::INDIR_CALL)
            continue;
          ++Calls;
          EXPECT_EQ(Op.CallPreservedGPRs, 0u);
          if (Args < 0) {
            EXPECT_FALSE(Op.IntegerCallSignature);
            continue;
          }
          ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
          const auto &Params = Op.IntegerCallSignature->Parameters;
          ASSERT_EQ(Params.size(), static_cast<size_t>(Args));
          if (Args)
            EXPECT_EQ(Params.front().Register, x86reg::RDI);
          if (Args == 2) {
            EXPECT_EQ(Params[0].Bytes, 8u);
            EXPECT_EQ(Params[1].Register, x86reg::RSI);
            EXPECT_EQ(Params[1].Bytes, 8u);
          }
          EXPECT_EQ(Op.Output.Size, 0u);
          EXPECT_TRUE(C.contains("void (*)(")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        }
      EXPECT_EQ(Calls, 1u);
    });
  };
  Check("native_halt", {0xf4, 0xc3}, 0);
  Check("native_safe_halt",
        {0xeb, 7, 0x0f, 0, 0x2d, 0, 0, 0, 0, 0xfb, 0xf4, 0xc3}, 0);
  Check("native_wbinvd", {0x0f, 0x09, 0xc3}, 0);
  Check("pv_native_write_cr2", {0x0f, 0x22, 0xd7, 0xc3}, 1);
  Check("native_write_cr3", {0x0f, 0x22, 0xdf, 0xc3}, 1);
  // The slot stays mutable. Its initializer stores RSI at [RDI] and
  // returns; neither a live DX input nor an AX result is part of this ABI.
  for (auto Name : {"native_set_pte", "native_set_pmd", "native_set_pud",
                    "native_set_p4d", "native_set_pgd"})
    Check(Name, {0x48, 0x89, 0x37, 0xc3}, 2);
  Check("native_set_pte", {0x48, 0x89, 0x17, 0xc3}, -1);
  Check("native_set_pte", {0x48, 0x89, 0x37, 0x90, 0xc3}, -1);
  Check("native_set_pte", {0x48, 0x89, 0x37, 0xc3}, -1, false);
  Check("native_set_fixmap", {0x48, 0x89, 0x37, 0xc3}, -1);
  Check("native_halt", {0xf4, 0xc3}, -1, false);
  Check("native_safe_halt", {0xf4, 0xc3}, -1);
  Check("native_write_cr3", {0x0f, 0x22, 0xd7, 0xc3}, -1);
  Check("native_wbinvd", {0x0f, 0x09, 0x90, 0xc3}, -1);
}

TEST(X86LinuxKernelSource, OrdinaryParavirtForwarderReadsBothEntryWords) {
  // No BTF binding and no explicit reads before the indirect call.
  // The slot, not the wrapper's name, establishes both parameter reads.
  auto I = paravirtSlotImage("native_set_pte", {0x48, 0x89, 0x37, 0xc3}, true);
  auto &Bytes = I.Segments.front().Data;
  const uint8_t Forward[] = {0xff, 0x15, 0x1a, 0, 0, 0, 0xc3};
  std::copy(std::begin(Forward), std::end(Forward), Bytes.begin());
  I.Symbols.front().Size = sizeof(Forward);
  llvm::support::endian::write64le(Bytes.data() + 48, Entry);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_EQ(F.Params.size(), 2u) << C.str();
    EXPECT_TRUE(C.contains("void (*)(")) << C.str();
    EXPECT_FALSE(C.contains("__entry")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, OrdinaryParavirtSlotsKeepDistinctPrototypes) {
  // call *pv_ops[0] (native_write_cr3); call *pv_ops[1] (native_halt).
  auto I =
      paravirtSlotImage("native_write_cr3", {0x0f, 0x22, 0xdf, 0xc3}, true);
  auto &Text = I.Segments.front();
  Text.Data.resize(80);
  Text.Size = Text.FileSz = Text.Data.size();
  const uint8_t SecondCall[] = {0xff, 0x15, 0x19, 0, 0, 0};
  std::copy(std::begin(SecondCall), std::end(SecondCall),
            Text.Data.begin() + 9);
  Text.Data[20] = 0xf4;
  Text.Data[21] = 0xc3;
  auto S = Symbol::makeFunc(Entry + 20, 2);
  S.Name = "native_halt";
  S.Origin = NameOrigin::Stated;
  I.Symbols.push_back(S);
  llvm::support::endian::write64le(Text.Data.data() + 40, Entry + 20);
  llvm::support::endian::write64le(Text.Data.data() + 64, Entry + 9);
  Text.Data[72] = 1;
  Text.Data[73] = 6;
  I.Sections.back().Size = I.Sections.back().FileSz = 32;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    unsigned Calls = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::INDIR_CALL) {
          ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
          EXPECT_EQ(Op.IntegerCallSignature->Parameters.size(),
                    Calls ? 0u : 1u);
          ++Calls;
        }
    EXPECT_EQ(Calls, 2u);
    EXPECT_EQ(C.count("void (*)("), 2u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, OrdinaryVoidSlotKillsOnlyTheOldResult) {
  for (bool Rewrite : {false, true}) {
    auto I = paravirtSlotImage("native_halt", {0xf4, 0xc3}, true);
    if (Rewrite) {
      // Replace the store with mov eax,37; nop. A real result wins.
      auto &Bytes = I.Segments.front().Data;
      const uint8_t Result[] = {0xb8, 37, 0, 0, 0, 0x90};
      std::copy(std::begin(Result), std::end(Result), Bytes.begin() + 9);
    }
    checkKernelProjection(I, [Rewrite](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.ReturnsNoValue, !Rewrite) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      EXPECT_TRUE(C.contains("void (*)(")) << C.str();
      if (Rewrite)
        EXPECT_TRUE(C.contains("37") || C.contains("0x25")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, PciBiosQueryKeepsCarryAndOnlyDeclaredInputs) {
  for (bool Match : {false, true}) {
    // mov eax, PCI_BIOS_PRESENT; lcall *table; setc al; ret
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xb8, 0x01, 0xb1, 0, 0, 0xff, 0x1d, 0, 0, 0, 0, 0x0f, 0x92,
                    0xc0, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    auto &Text = I.Segments.front();
    Text.Data.resize(32);
    Text.Size = Text.FileSz = Text.Data.size();
    llvm::support::endian::write32le(Text.Data.data() + 7, Entry + 24);
    Symbol Table;
    Table.Name = Match ? "pci_indirect" : "other_indirect";
    Table.Addr = Entry + 24;
    Table.Origin = NameOrigin::Stated;
    Table.Size = 8;
    I.Symbols.push_back(Table);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Source) {
      EXPECT_TRUE(Source.contains("lcalll")) << Source.str();
      EXPECT_TRUE(Source.contains("setc")) << Source.str();
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
              Op.Inputs[0].ConstVal == uint64_t(Intrinsic::X86FarCall32)) {
            ++Calls;
            const auto Shape = x86SystemStateMedShape(Op, Arch::X86);
            EXPECT_EQ(Op.Output.Size, 32u);
            EXPECT_EQ(Shape.ExchangeMask.value_or(0), Match ? 0x31u : 0u);
          }
      EXPECT_EQ(Calls, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, CopiedArgumentsReadTheCompletedStackImageOnce) {
  // Reserve three words; MOVS copies the aggregate, leaving ECX zero.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x83, 0xec, 12,   0x89, 0xc6, 0x89, 0xe7, 0xb9, 3,    0, 0,
                  0,    0xb8, 5,    0,    0,    0,    0xf3, 0xa5, 0xe8, 4, 0,
                  0,    0,    0x83, 0xc4, 12,   0xc3, 0x03, 0x44, 0x24, 4, 0x03,
                  0x44, 0x24, 8,    0x03, 0x44, 0x24, 12,   0xc3});
  I.Symbols.front().Size = 28;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 28, 13));
  I.Symbols.back().Name = "consume_record";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 4u);
    EXPECT_EQ(Args[0].ConstVal, 5u);
    unsigned Loads = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::LOAD && Op.Addr == Entry + 19) {
          ASSERT_LT(Loads, 3u);
          EXPECT_TRUE(Args[++Loads] == Op.Output);
        }
    EXPECT_EQ(Loads, 3u);
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, SelectedNoArgumentDefinitionMatchesItsCallers) {
  // A duplicate push reserves a word overwritten before the first read.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x53, 0x53, 0xc7, 0x04, 0x24, 5, 0, 0, 0, 0x58, 0x5b, 0xc3});
  I.Symbols.front().Name = "isapnp_isolate_rdp_select";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_TRUE(F.Params.empty()) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });

  // A byte predicate has no implicit argument for the upper bits of EAX.
  auto B =
      image(Arch::X86, BinaryFormat::ELF,
            {0x83, 0x3d, 0, 0, 0, 0, 0, 0x0f, 0x94, 0xc0, 0xc3, 0, 0, 0, 0, 0});
  llvm::support::endian::write32le(B.Segments.front().Data.data() + 2,
                                   Entry + 12);
  B.Symbols.front().Name = "x86_pnpbios_disabled";
  B.Symbols.front().Size = 11;
  B.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(B, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_TRUE(F.Params.empty()) << Text.str();
    unsigned Returns = 0;
    for (const auto &Block : F.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN) {
          ++Returns;
          ASSERT_EQ(Op.NumInputs, 1u);
          EXPECT_EQ(Op.Inputs[0].Size, 1u);
        }
    EXPECT_EQ(Returns, 1u);
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, IndirectPairFollowsTheSpillNotItsInitialValue) {
  // Load a mutable slot, test for null, spill it on the taken path and
  // call through the frame. An intervening store must invalidate the proof.
  for (bool Overwrite : {false, true}) {
    SCOPED_TRACE(Overwrite);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55, 0x89, 0xe5, 0x83, 0xec, 4,    0xa1, 0,    0,
                    0,    0,    0x85, 0xc0, 0x74, 13,   0x89, 0x45, 0xfc,
                    0x90, 0x90, 0x90, 0x31, 0xc0, 0xff, 0x55, 0xfc, 0xc9,
                    0xc3, 0x31, 0xc0, 0xc9, 0xc3, 0,    0,    0,    0});
    auto &Bytes = I.Segments.front().Data;
    llvm::support::endian::write32le(Bytes.data() + 7, Entry + 32);
    if (Overwrite) {
      Bytes[18] = 0x89; // mov [ebp-4], edx
      Bytes[19] = 0x55;
      Bytes[20] = 0xfc;
    }
    I.Symbols.front().Size = 32;
    Symbol Slot;
    Slot.Name = "hv_hypercall_pg";
    Slot.Addr = Entry + 32;
    Slot.Origin = NameOrigin::Stated;
    Slot.Size = 4;
    I.Symbols.push_back(Slot);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            ++Calls;
            EXPECT_EQ(Op.Output.Size == 8, !Overwrite);
            EXPECT_EQ(Op.CalleeRegisterArgs == 6, !Overwrite);
          }
      EXPECT_EQ(Calls, 1u);
      if (!Overwrite)
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, PreservedWordThroughSelectAndDecrement) {
  // Save EBX; replace BX, limit it with a wide CMOV and decrement EBX.
  // Only a low-word read can discard the old high half. Even a one-byte
  // result can still depend on it if it observes the full decrement's ZF.
  enum class Read { Low, Wide, ZeroFlag };
  for (auto Use : {Read::Low, Read::Wide, Read::ZeroFlag}) {
    SCOPED_TRACE(static_cast<unsigned>(Use));
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x53, 0x66, 0x8b, 0x1a, 0x66, 0x39, 0xc3, 0x0f, 0x47, 0xd8,
                    0x4b, 0x0f, 0xb7, 0xc3, 0x5b, 0xc3});
    auto &Bytes = I.Segments.front().Data;
    if (Use == Read::Wide) {
      Bytes[11] = 0x90;
      Bytes[12] = 0x89;
      Bytes[13] = 0xd8;
    } else if (Use == Read::ZeroFlag) {
      Bytes[12] = 0x94; // setz al
      Bytes[13] = 0xc0;
    }
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(
          llvm::any_of(F.Params,
                       [](const auto &P) { return P.RegOff == x86reg::RBX; }),
          Use != Read::Low);
      if (Use == Read::Low) {
        ASSERT_EQ(F.Params.size(), 2u);
        EXPECT_EQ(F.Params[0].RegOff, x86reg::RAX);
        EXPECT_EQ(F.Params[1].RegOff, x86reg::RDX);
      }
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

namespace {
constexpr va_t SiteTable = Entry + 0x1000;
constexpr va_t SiteData = SiteTable + 0x100;

BinaryImage linkedSiteImage(Arch A, std::vector<uint8_t> Code,
                            const char *Table, unsigned Length) {
  auto I = image(A, BinaryFormat::ELF, std::move(Code));
  markLinkedKernel(I);
  Segment Data;
  Data.VA = SiteTable;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.resize(0x110);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Data[0x100] = 'x';
  auto Add = [&](const char *Name, va_t Base, uint64_t Size,
                 SegmentFlags Flags) {
    Section S;
    S.Name = Name;
    S.VA = Base;
    S.Size = S.FileSz = Size;
    S.Flags = Flags;
    I.Sections.push_back(S);
  };
  Add(".text", Entry, I.Segments.front().Size, I.Segments.front().Flags);
  Add(Table, SiteTable, Length, Data.Flags);
  Add(".data", SiteData, 16, Data.Flags);
  I.Segments.push_back(std::move(Data));
  return I;
}

TEST(X86LinuxKernelSource, EmbeddedDwarfRelocatesOnlyThePointerOccurrence) {
  for (auto A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    const bool Wide = A == Arch::X64;
    const uint8_t Word = Wide ? 8 : 4;
    // Pass the same immediate as an address and a numeric value.
    std::vector<uint8_t> Code =
        Wide ? std::vector<uint8_t>{0x48, 0xc7, 0xc7, 0, 0x20, 0, 0,
                                    0x48, 0xc7, 0xc6, 0, 0x20, 0, 0}
             : std::vector<uint8_t>{0xb8, 0, 0x20, 0, 0, 0xba, 0, 0x20, 0, 0};
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xc3});
    const auto Offset = uint8_t(Code.size());
    if (Wide)
      Code.insert(Code.end(), {0x48, 0x89, 0xf8, 0x48, 0x31, 0xf0, 0xc3});
    else
      Code.insert(Code.end(), {0x31, 0xd0, 0xc3});
    const auto Length = uint8_t(Code.size() - Offset);
    auto I = linkedSiteImage(A, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Segments.back().Flags = SegmentFlags::Readable;
    I.Segments.back().Data[0] = 'A';
    I.Segments.back().Data[1] = 'B';
    I.Segments.back().Data[2] = 'C';
    I.Sections[I.Sections.size() - 2].Flags = SegmentFlags::Readable;
    I.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
    I.Symbols.front().Size = Offset;
    I.addSymbol("label", SiteTable, 8, false).Origin = NameOrigin::Stated;
    I.addSymbol("consume", Entry + Offset, Length, true).Origin =
        NameOrigin::Stated;
    auto Add = [&](const char *Name, std::vector<uint8_t> Bytes) {
      Section S;
      S.Name = Name;
      S.FileOff = I.Raw.size();
      S.FileSz = S.Size = Bytes.size();
      I.Raw.insert(I.Raw.end(), Bytes.begin(), Bytes.end());
      I.Sections.push_back(std::move(S));
    };
    // DWARF 4: one C definition, two formals, pointer and unsigned word.
    Add(".debug_abbrev",
        {1, 0x11, 1,    0x13, 5,    0,    0,    2,    0x2e, 1, 3,
         8, 0x11, 1,    0x12, 6,    0x27, 0x19, 0x49, 0x13, 0, 0,
         3, 5,    0,    0x49, 0x13, 0,    0,    4,    0x0f, 0, 0,
         0, 5,    0x24, 0,    0x0b, 0x0b, 0x3e, 0x0b, 0,    0, 0});
    std::vector<uint8_t> Info = {0, 0, 0,    0, 4, 0, 0, 0,
                                 0, 0, Word, 1, 2, 0, 2};
    for (char C : "consume")
      Info.push_back(C);
    Info.insert(Info.end(), {Offset, 0x10});
    Info.resize(Info.size() + Word - 2);
    Info.insert(Info.end(), {Length, 0, 0, 0});
    const auto Ptr = uint8_t(Info.size() + 15);
    const auto Scalar = uint8_t(Ptr + 1);
    Info.insert(Info.end(), {Scalar, 0, 0, 0, 3, Ptr, 0, 0,    0, 3,
                             Scalar, 0, 0, 0, 0, 4,   5, Word, 7, 0});
    Info[0] = uint8_t(Info.size() - 4);
    Add(".debug_info", std::move(Info));
    std::vector<uint8_t> Aranges(16 + 4 * Word);
    Aranges[0] = uint8_t(Aranges.size() - 4);
    Aranges[4] = 2;
    Aranges[10] = Word;
    Aranges[16] = Offset;
    Aranges[17] = 0x10;
    Aranges[16 + Word] = Length;
    Add(".debug_aranges", std::move(Aranges));
    for (bool Match : {true, false}) {
      if (!Match)
        --I.Symbols.back().Size;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        llvm::ArrayRef<MedVar> Args;
        if (F.CallInfos.empty()) {
          // Direct HighC can keep just the signature's operands.
          for (const auto &B : F.Blocks)
            for (const auto &Op : B.Ops)
              if (Op.Opcode == NdOp::CALL && Op.NumInputs == 3)
                Args = llvm::ArrayRef<MedVar>(Op.Inputs).slice(1, 2);
        } else {
          ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
          Args = F.CallInfos.front().Args;
        }
        ASSERT_EQ(Args.size(), 2u) << C.str();
        EXPECT_EQ(Args[0].Provenance == ConstantAddressProvenance::DataAddress,
                  Match)
            << C.str();
        EXPECT_NE(Args[1].Provenance, ConstantAddressProvenance::DataAddress)
            << C.str();
        if (Match) {
          EXPECT_EQ(Args[1].Provenance, ConstantAddressProvenance::Scalar);
          EXPECT_TRUE(
              C.contains("consume(label, 0x2000)") ||
              (C.contains("(unk_1000) + 0x1000") && C.contains(", 0x2000);")))
              << C.str();
        }
      });
    }
  }
}

TEST(X86LinuxKernelSource, SplitFormatSurvivesDisjointStackStores) {
  // The predecessors push different formats. The shared suffix pushes
  // the two leading arguments, optionally spilling the error in between.
  // CALL also stores the return PC just below the outgoing words.
  for (bool Spill : {false, true}) {
    SCOPED_TRACE(Spill);
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x89, 0xe5, 0x83, 0xec, 8, // push ebp; mov ebp,esp; sub esp,8
        0x85, 0xc9, 0x74, 7,             // test ecx,ecx; jz second
        0x68, 0, 0, 0, 0, 0xeb, 5,       // push first; jmp common
        0x68, 0, 0, 0, 0,                // push second
        0x52};                           // push edx
    // clang-format on
    llvm::support::endian::write32le(Code.data() + 11, SiteTable);
    llvm::support::endian::write32le(Code.data() + 18, SiteTable + 4);
    if (Spill)
      Code.insert(Code.end(), {0x89, 0x55, 0xfc}); // mov [ebp-4],edx
    Code.insert(Code.end(),
                {0x50, 0xe8, 5, 0, 0, 0, 0x83, 0xc4, 12, 0xc9, 0xc3});
    const auto Size = Code.size();
    Code.insert(Code.end(), {0x8b, 0x44, 0x24, 4, 0x03, 0x44, 0x24, 8, 0x03,
                             0x44, 0x24, 12, 0xc3});
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    I.Symbols.front().Size = Size;
    I.addSymbol("xenbus_dev_fatal", Entry + Size, 13, true).Origin =
        NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    std::memcpy(I.Segments.back().Data.data(), "one\0two", 8);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), 3u) << C.str();
      EXPECT_FALSE(Args.back().isConst()) << C.str();
      EXPECT_TRUE(C.contains("\"one\"") && C.contains("\"two\"")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, HyperVPageUsesItsPhysicalPayloadAndKeepsRdi) {
  enum class Path { Local, Checked, Overwrite, NoThirdWord, Other, Ambiguous };
  for (auto P : {Path::Local, Path::Checked, Path::Overwrite, Path::NoThirdWord,
                 Path::Other, Path::Ambiguous}) {
    SCOPED_TRACE(static_cast<int>(P));
    // Load a mutable page pointer. The non-null case keeps its value
    // across a block boundary, unless a later copy replaces it.
    std::vector<uint8_t> Code = {0x48, 0x8b, 0x05, 0, 0, 0, 0};
    if (P != Path::Local)
      Code.insert(Code.end(), {0x48, 0x85, 0xc0, 0x74, 0});
    if (P == Path::Overwrite)
      Code.insert(Code.end(), {0x48, 0x89, 0xf0});
    Code.insert(Code.end(), {0xb9, 0x23, 0, 0, 0, 0xba, 0x45, 0, 0, 0});
    if (P != Path::NoThirdWord)
      Code.insert(Code.end(), {0x49, 0x89, 0xf8}); // mov r8,rdi
    Code.insert(Code.end(), {0xff, 0xd0, 0x48, 0x01, 0xf8, 0xc3});
    if (P != Path::Local)
      Code[11] = Code.size() - 13;
    llvm::support::endian::write32le(Code.data() + 3, SiteData - Entry - 7);
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 8);
    Symbol Page;
    Page.Name = P == Path::Other ? "callback" : "hv_hypercall_pg";
    Page.Addr = SiteData;
    Page.Origin = NameOrigin::Stated;
    Page.Size = 8;
    I.Symbols.push_back(Page);
    if (P == Path::Ambiguous) {
      Page.Addr += 8;
      I.Symbols.push_back(Page);
    }
    const bool Bound = P == Path::Local || P == Path::Checked;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            ++Calls;
            EXPECT_EQ(bool(Op.IntegerCallSignature), Bound) << Text.str();
            if (Op.IntegerCallSignature) {
              ASSERT_EQ(Op.CalleeRegisterArgs, 3);
              EXPECT_NE(Op.CallPreservedGPRs & (1u << (x86reg::RDI / 8)), 0u);
              const auto &Args = Op.IntegerCallSignature->Parameters;
              ASSERT_EQ(Args.size(), 3u);
              EXPECT_EQ(Args[0].Register, x86reg::RCX);
              EXPECT_EQ(Args[1].Register, x86reg::RDX);
              EXPECT_EQ(Args[2].Register, x86reg::R8);
            }
          }
      EXPECT_EQ(Calls, 1u);
      if (Bound)
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, VaListImageStorageCannotReceiveTheSaveArea) {
  for (bool Escape : {false, true}) {
    auto Code = sequenceLogger(false);
    const size_t Store = Code.size() - 7;
    // Store the unrelated R10, or the address of the register-save area
    // in RAX. A writable global is disjoint, but storing a frame pointer
    // into that global still escapes the area.
    Code.insert(Code.begin() + Store, {uint8_t(Escape ? 0x48 : 0x4c), 0x89,
                                       uint8_t(Escape ? 5 : 0x15), 0, 0, 0, 0});
    llvm::support::endian::write32le(Code.data() + Store + 3,
                                     SiteData - (Entry + Store + 7));
    const size_t Size = Code.size();
    Code.insert(Code.end(), {0x8b, 2, 0x03, 6, 0x03, 7, 0xc3});
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".data.rel", 8);
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "seq_printf";
    I.Symbols.front().Size = Size;
    I.addSymbol("seq_vprintf", Entry + Size, 7, true).Origin =
        NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, !Escape) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), !Escape) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, ScopedVaListEndsBeforeTheBoundedMessageIsTrimmed) {
  // The consumer returns to the logger, but the logger itself never returns.
  // vsnprintf reports the required length, not the number of bytes stored.
  enum Case { Bounded, RequiredLength, OutsideImage, OtherResult };
  for (auto K : {Bounded, RequiredLength, OutsideImage, OtherResult}) {
    SCOPED_TRACE(K);
    using llvm::support::endian::write32le;
    // clang-format off
    std::vector<uint8_t> Code{
        0x48, 0x83, 0xec, 0x58,           // sub rsp, 88
        0x48, 0x89, 0x74, 0x24, 0x28,     // save RSI ... R9
        0x48, 0x89, 0x54, 0x24, 0x30,
        0x48, 0x89, 0x4c, 0x24, 0x38,
        0x4c, 0x89, 0x44, 0x24, 0x40,
        0x4c, 0x89, 0x4c, 0x24, 0x48,
        0x48, 0x85, 0xff, 0x74, 0,       // skip formatting for null fmt
        0x48, 0x8d, 0x44, 0x24, 0x60,     // overflow_arg_area
        0x48, 0x89, 0x44, 0x24, 8,
        0x48, 0x8d, 0x44, 0x24, 0x20,     // reg_save_area
        0x48, 0x89, 0x44, 0x24, 0x10,
        0xc7, 4, 0x24, 8, 0, 0, 0,        // gp_offset
        0x48, 0x89, 0xe1, 0x48, 0x89, 0xfa, // rcx = list; rdx = fmt
        0xbe, uint8_t(K == OutsideImage ? 16 : 15), 0, 0, 0,
        0xbf, 0, 0, 0, 0};               // edi = buf
    write32le(Code.data() + Code.size() - 4, SiteData + 1);
    const auto Call = Code.size();
    Code.insert(Code.end(), {
        0xe8, 0, 0, 0, 0,                 // call vscnprintf
        0x48, 0x63, uint8_t(K == OtherResult ? 0xc3 : 0xc0), // movsxd rax, eax/ebx
        0x48, 0x85, 0xc0, 0x74, 0,       // test len; jz stop
        0xba, 0, 0, 0, 0,                 // edx = buf
        0x80, 0x7c, 2, 0xff, 10, 0x75, 5, // cmp [rdx+rax-1], '\n'
        0xc6, 0x44, 2, 0xff, 0,           // trim
        0xf3, 0x90, 0xeb, 0xfc});         // stop: pause; jmp stop
    // clang-format on
    Code[33] = Code.size() - 4 - 34;
    Code[Call + 12] = Code.size() - 4 - (Call + 13);
    write32le(Code.data() + Call + 14, SiteData + 1);
    write32le(Code.data() + Call + 1, Code.size() - (Call + 5));
    const auto Size = Code.size();
    Code.insert(Code.end(), {0x8b, 1, 3, 2, 3, 0xc6, 3, 7, 0xc3});
    // A cold caller also needs the same proof before interprocedural
    // no-return propagation. Losing its format hint turns the second
    // pointer into an integer constant when the logger is selected.
    const auto Parent = Code.size();
    Code.insert(Code.end(), {0xeb, 0, 0xbf, 0, 0, 0, 0, 0xbe, 0, 0, 0, 0, 0xe8,
                             0, 0, 0, 0, 0x0f, 0x0b});
    write32le(Code.data() + Parent + 3, SiteTable);
    write32le(Code.data() + Parent + 8, SiteTable + sizeof("value: %s"));
    write32le(Code.data() + Parent + 13, 0u - (Parent + 17));
    constexpr char Text[] = "value: %s\0detail";
    auto I =
        linkedSiteImage(Arch::X64, std::move(Code), ".rodata", sizeof(Text));
    I.Symbols.front().Size = Size;
    I.Symbols.front().Name = "panic";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol(K == RequiredLength ? "vsnprintf" : "vscnprintf", Entry + Size,
                9, true)
        .Origin = NameOrigin::Stated;
    I.addSymbol("sample", Entry + Parent, 2, true).Origin = NameOrigin::Stated;
    const auto Cold = Entry + Parent + 2;
    I.addSymbol("sample.cold", Cold, 17, true).Origin = NameOrigin::Stated;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    Segment Data;
    Data.VA = SiteData;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(16);
    Data.FileSz = Data.Size = Data.Data.size();
    auto &Rodata = I.Segments.back();
    Rodata.Flags = SegmentFlags::Readable;
    Rodata.Data.resize(sizeof(Text));
    Rodata.FileSz = Rodata.Size = Rodata.Data.size();
    std::copy_n(Text, sizeof(Text), Rodata.Data.begin());
    I.Segments.push_back(std::move(Data));
    I.LoadsAtLinkAddress = true;
    I.addSymbol("message", SiteData + 1, 15, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, K == Bounded) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), K == Bounded);
      EXPECT_EQ(C.contains("__builtin_va_end("), K == Bounded);
      if (K == Bounded) {
        bool Found = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead && Op.Opcode == NdOp::INT_ADD &&
                Op.Inputs[0].isConst() &&
                Op.Inputs[0].ConstVal == SiteData + 1) {
              Found = true;
              EXPECT_EQ(Op.Inputs[0].Provenance,
                        ConstantAddressProvenance::DataAddress);
            }
        EXPECT_TRUE(Found) << C.str();
      }
    });
    if (K != Bounded)
      continue;
    I.Entry = Cold;
    ASSERT_TRUE(I.X86LinuxSites && I.X86LinuxSites->ColdParts.contains(Cold));
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          // HighC can consume the MedIR call table during projection.
          if (!F.CallInfos.empty()) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            EXPECT_EQ(F.CallInfos.front().Args.size(), 2u);
          }
          const auto Tail = C.split("\"value: %s\"").second.split(';').first;
          EXPECT_TRUE(Tail.contains("\"detail\"")) << C.str();
          EXPECT_EQ(Tail.count(','), 1u) << C.str();
        },
        Entry);
  }
}

void bugRecord(BinaryImage &I, unsigned Offset, va_t PC, bool Verbose,
               uint16_t Flags) {
  using namespace llvm::support::endian;
  auto *P = I.Segments.back().Data.data() + Offset;
  const va_t Base = SiteTable + Offset;
  write32le(P, I.Arch == Arch::X64 ? PC - Base : PC);
  if (Verbose) {
    write32le(P + 4, I.Arch == Arch::X64 ? SiteData - (Base + 4) : SiteData);
    write16le(P + 8, 319);
  }
  write16le(P + (Verbose ? 10 : 4), Flags);
}

void jumpRecord(BinaryImage &I, unsigned Offset, va_t PC, va_t Target) {
  using namespace llvm::support::endian;
  auto *P = I.Segments.back().Data.data() + Offset;
  const va_t Base = SiteTable + Offset;
  write32le(P, PC - Base);
  write32le(P + 4, Target - (Base + 4));
  const auto Tagged = (SiteData + 3) - (Base + 8);
  if (I.Arch == Arch::X64)
    write64le(P + 8, Tagged);
  else
    write32le(P + 8, Tagged);
}

constexpr va_t ExceptionTable = SiteTable + 32;

void stateFixup(BinaryImage &I, va_t Site, va_t Resume, uint32_t Descriptor) {
  using namespace llvm::support::endian;
  for (auto &S : I.Sections)
    if (S.Name == "__ex_table") {
      S.VA = ExceptionTable;
      S.Flags = SegmentFlags::Readable;
      S.Size = S.FileSz = 12;
    }
  auto *P = I.Segments.back().Data.data() + (ExceptionTable - SiteTable);
  write32le(P, Site - ExceptionTable);
  write32le(P + 4, Resume - (ExceptionTable + 4));
  write32le(P + 8, Descriptor);
}

unsigned countSites(const MedFunc &F, Intrinsic Id) {
  unsigned Count = 0;
  for (auto &B : F.Blocks)
    for (auto &Op : B.Ops)
      if (!Op.Dead && Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == unsigned(Id))
        ++Count;
  return Count;
}
} // namespace

TEST(X86LinuxKernelSource, ColdFrameChecksBothCpuFeaturePaths) {
  // The feature test jumps back to the fallthrough or directly to cold.
  // The fallthrough must rejoin at exactly the same depth.
  for (bool Push : {false, true}) {
    auto I = image(
        Arch::X64, BinaryFormat::ELF,
        {0x48, 0x83, 0xec, 16,   0xe9, 4, 0, 0, 0, uint8_t(Push ? 0x50 : 0x90),
         0xeb, 0,    0xc3, 0xf6, 5,    0, 0, 0, 0, 8, // testb $8,(%rip)
         0x0f, 0x85, 0xef, 0xff, 0xff,
         0xff,                           // jne fallthrough
         0xe9, 0xed, 0xff, 0xff, 0xff}); // jmp cold
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = 12;
    I.addSymbol("sample.cold", Entry + 12, 1, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    Section Text;
    Text.Name = ".text";
    Text.VA = Entry;
    Text.Size = Text.FileSz = 13;
    Text.Flags = I.Segments.front().Flags;
    I.Sections.push_back(Text);
    Section Aux;
    Aux.Name = ".altinstr_aux";
    Aux.VA = Entry + 13;
    Aux.Size = Aux.FileSz = 18;
    Aux.Flags = I.Segments.front().Flags;
    I.Sections.push_back(Aux);
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites &&
                I.X86LinuxSites->ColdParts.contains(Entry + 12));
    MedFunc F;
    F.Entry = Entry + 12;
    if (Push)
      EXPECT_FALSE(x86LinuxColdFrame(I, F));
    else
      EXPECT_EQ(x86LinuxColdFrame(I, F), 16);
    I.BytePatchRanges.emplace_back(Aux.VA + 7, 1);
    EXPECT_FALSE(x86LinuxColdFrame(I, F));
  }
}

TEST(X86LinuxKernelSource, ColdFrameDistinguishesTerminalBugFromWarning) {
  for (bool Warn : {true, false}) {
    auto I = linkedSiteImage(Arch::X64,
                             {0x48, 0x83, 0xec, 16, 0x74, 2, 0x0f, 0x0b, 0xc3},
                             "__bug_table", 8);
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Size = 8;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("sample.cold", Entry + 8, 1, true).Origin = NameOrigin::Stated;
    bugRecord(I, 0, Entry + 6, false, Warn);
    readX86LinuxPatchSites(I);
    MedFunc F;
    F.Entry = Entry + 8;
    if (Warn)
      EXPECT_FALSE(x86LinuxColdFrame(I, F));
    else
      EXPECT_EQ(x86LinuxColdFrame(I, F), 16);
    I.BytePatchRanges.emplace_back(SiteTable + 4, 1);
    EXPECT_FALSE(x86LinuxColdFrame(I, F));
  }
}

TEST(X86LinuxKernelSource, FatalBugInCalleeDoesNotReachNextColdPartition) {
  // The cold call ends at an unrelated function. Adjacency is not proof
  // that the call cannot return; only a fatal helper on every path is.
  enum class Kind { Bug, Warning, ReturningArm, PatchedSite, PatchedRecord };
  for (Arch A : {Arch::X64, Arch::X86})
    for (Kind K : {Kind::Bug, Kind::Warning, Kind::ReturningArm,
                   Kind::PatchedSite, Kind::PatchedRecord}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(unsigned(K));
      const uint8_t Arg = A == Arch::X64 ? 0xff : 0xc0;
      const bool Verbose = A == Arch::X64;
      auto I = linkedSiteImage(
          A, {0x85, Arg,  0x74, 2,    0xc3, 0xcc, // test; jz first.cold; ret
              0xe8, 5,    0,    0,    0,          // first.cold: call report
              0x0f, 0xae, 0xe8, 0xc3, 0xcc,       // other.cold: lfence; ret
              0x85, Arg,  0x75, 0,    0x0f, 0x0b, 0xc3}, // report: UD2; ret
          "__bug_table", Verbose ? 12 : 8);
      if (K == Kind::ReturningArm)
        I.Segments.front().Data[19] = 2; // the other arm bypasses UD2
      I.Symbols.front().Name = "first";
      I.Symbols.front().Size = 5;
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.addSymbol("first.cold", Entry + 6, 5, true).Origin = NameOrigin::Stated;
      I.addSymbol("other.cold", Entry + 11, 4, true).Origin =
          NameOrigin::Stated;
      I.addSymbol("report", Entry + 16, 7, true).Origin = NameOrigin::Stated;
      bugRecord(I, 0, Entry + 20, Verbose, K == Kind::Warning ? 0x903 : 0);
      readX86LinuxPatchSites(I);
      if (K == Kind::PatchedSite)
        I.BytePatchRanges.emplace_back(Entry + 21, 1);
      if (K == Kind::PatchedRecord)
        I.BytePatchRanges.emplace_back(SiteTable + (Verbose ? 10 : 4), 1);
      for (va_t Extra : {InvalidVA, Entry + 16}) {
        SCOPED_TRACE(Extra);
        checkKernelProjection(
            I,
            [&](const MedFunc &F, llvm::StringRef C) {
              bool Report = false, Next = false;
              for (const auto &B : F.Blocks)
                for (const auto &Op : B.Ops) {
                  if (Op.Dead || Op.Opcode != NdOp::CALL)
                    continue;
                  if (Op.Addr == Entry + 6) {
                    Report = true;
                    EXPECT_EQ(Op.DoesNotReturn, K == Kind::Bug) << C.str();
                  }
                  Next |= Op.Addr == Entry + 11;
                }
              EXPECT_TRUE(Report) << C.str();
              EXPECT_EQ(Next, K != Kind::Bug) << C.str();
              EXPECT_FALSE(F.DoesNotReturn);
              EXPECT_TRUE(C.contains("report(")) << C.str();
              // When the body is selected LLVM may itself prove an
              // unannotated trap unreachable. Check the conservative
              // MedIR edge above even in that case.
              if (Extra == InvalidVA || K == Kind::Bug || K == Kind::Warning ||
                  K == Kind::ReturningArm)
                EXPECT_EQ(C.contains("other_cold("), K != Kind::Bug) << C.str();
              if (Extra != InvalidVA) {
                EXPECT_EQ(C.contains("__bug_table"), K == Kind::Warning);
                EXPECT_EQ(C.contains("__builtin_trap"), K != Kind::Warning);
              }
            },
            Extra);
      }
    }
}

TEST(X86LinuxKernelSource, WarnResumesThroughAdjacentUd2ButBugDoesNot) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Verbose : {true, false}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Verbose);
      const unsigned Width = Verbose ? 12 : 8;
      // WARN; WARN_ONCE; mfence; BUG; lfence; ret.
      auto I = linkedSiteImage(A,
                               {0x0f, 0x0b, 0x0f, 0x0b, 0x0f, 0xae, 0xf0, 0x0f,
                                0x0b, 0x0f, 0xae, 0xe8, 0xc3},
                               "__bug_table", 3 * Width);
      bugRecord(I, 0, Entry + 2, Verbose, 0x903);
      bugRecord(I, Width, Entry + 7, Verbose, 0);
      bugRecord(I, 2 * Width, Entry, Verbose, 1);
      readX86LinuxPatchSites(I);
      ASSERT_TRUE(I.X86LinuxSites);
      const auto &W = I.X86LinuxSites->Warnings;
      ASSERT_EQ(W.size(), 2u);
      EXPECT_EQ(W.front().Site, Entry);
      EXPECT_EQ(W.back().Flags, 0x903);
      EXPECT_EQ(W.back().File, Verbose ? SiteData : InvalidVA);
      EXPECT_EQ(W.back().Line, Verbose ? 319u : 0u);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 2u) << Text.str();
        EXPECT_EQ(countSites(F, Intrinsic::Ud2), 1u);
        EXPECT_EQ(Text.count("661: ud2"), 2u) << Text.str();
        EXPECT_EQ(Text.count("__bug_table"), 2u);
        EXPECT_EQ(Text.count("\"i\"(__COUNTER__)"), 2u);
        EXPECT_EQ(Text.count("noinline, minsize"), 1u);
        EXPECT_EQ(Text.count("noinline, noclone"), 1u);
        EXPECT_EQ(Text.contains(".long 661b - ."), A == Arch::X64);
        EXPECT_EQ(Text.contains(".long %c0"), Verbose);
        EXPECT_TRUE(Text.contains("__builtin_trap")) << Text.str();
        EXPECT_TRUE(Text.contains("mfence") ||
                    Text.contains("__atomic_thread_fence"))
            << Text.str();
        EXPECT_FALSE(Text.contains("lfence"));
      });
    }
}

TEST(X86LinuxKernelSource, MaskedDispatchRetainsWarningDefault) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Warning : {false, true}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Warning);
      // The final compare exhausts the masked domain. Reoptimizing it
      // as a switch must not erase the original linked WARN record.
      auto I = linkedSiteImage(
          A, {0x89, uint8_t(A == Arch::X64 ? 0xf8 : 0xc0), // mov eax,edi/eax
              0x24, uint8_t(Warning ? 0x18 : 0x1c),        // BUG is reachable
              0x3c, 0,
              0x74, 14, // cmp al,0; je done
              0x3c, 8,
              0x74, 10, // cmp al,8; je done
              0x3c, 16,
              0x74, 6, // cmp al,16; je done
              0x3c, 24,
              0x74, 2, // cmp al,24; je done
              0x0f, 0x0b,
              0xc3}, // ud2; done: ret
          "__bug_table", 12);
      bugRecord(I, 0, Entry + 20, true, Warning ? 0x901 : 0);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        EXPECT_EQ(C.count("__bug_table"), Warning ? 1u : 0u) << C.str();
        EXPECT_EQ(C.count("cmpb %2, %1"), Warning ? 1u : 0u) << C.str();
        EXPECT_EQ(countSites(F, Intrinsic::Ud2), Warning ? 0u : 1u);
        EXPECT_EQ(C.contains("__builtin_trap"), !Warning) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, TerminalWarnKeepsThePhysicalCondition) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(unsigned(A));
    const auto Check = [&](std::vector<uint8_t> Code, llvm::StringRef Width,
                           llvm::StringRef CC) {
      const va_t Warn = Entry + Code.size();
      Code.insert(Code.end(), {0x0f, 0x0b, 0xc3}); // warn and resume
      auto I = linkedSiteImage(A, std::move(Code), "__bug_table", 12);
      bugRecord(I, 0, Warn, true, 0x901);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
        EXPECT_EQ(C.count("__bug_table"), 1u) << C.str();
        EXPECT_TRUE(C.contains(Width)) << C.str();
        EXPECT_TRUE(C.contains(CC)) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    };
    const auto First = uint8_t(A == Arch::X64 ? 0xf8 : 0xc0);
    const auto Second = uint8_t(A == Arch::X64 ? 0xf0 : 0xd0);
    // A queue sentinel: test eax,eax; jz done; cmp ax,-1; je warn; done: ret
    Check({0x89, First, 0x85, 0xc0, 0x74, 6, 0x66, 0x83, 0xf8, 0xff, 0x74, 1,
           0xc3},
          "cmpw %2, %1", "=@cce");
    // The i386 regparm selector is the same SSA value at both bounds.
    if (A == Arch::X86)
      Check({0x39, 0xd0, 0x72, 6, 0x39, 0xc8, 0x72, 2}, "cmpl %2, %1", "=@ccb");
    // cmp; cmova; test eax,eax; jns done
    Check({0x89, First, 0x85, 0xc0, 0x74, 11, 0x39, Second, 0x0f, 0x47,
           uint8_t(A == Arch::X64 ? 0xc6 : 0xc2), 0x85, 0xc0, 0x79, 2},
          "cmpl %2, %1", "=@ccl");
  }
}

TEST(X86LinuxKernelSource, KeepIndependentFlagRecheckBeforeBugOrWarn) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Warning : {false, true})
      for (bool Same : {true, false}) {
        SCOPED_TRACE(unsigned(A));
        SCOPED_TRACE(Warning);
        SCOPED_TRACE(Same);
        // if (test_bit(p)) BUG_ON(!test_bit(p)); changing the second
        // pointer must not confer volatile semantics on unrelated reads.
        uint8_t First = A == Arch::X86 ? 0x10 : 0x17;
        uint8_t Second =
            A == Arch::X86 ? (Same ? 0x08 : 0x09) : (Same ? 0x0f : 0x0e);
        auto I =
            linkedSiteImage(A,
                            {0x8b, First, 0xf6, 0xc2, 8, 0x74, 7, 0x8b, Second,
                             0xf6, 0xc1, 8, 0x74, 1, 0xc3, 0x0f, 0x0b, 0xc3},
                            "__bug_table", 12);
        bugRecord(I, 0, Entry + 15, true, Warning ? 1 : 0);
        readX86LinuxPatchSites(I);
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
          unsigned Observed = 0;
          for (const auto &Block : F.Blocks)
            for (const auto &Op : Block.Ops)
              if (!Op.Dead && Op.SourceObserved) {
                EXPECT_EQ(Op.Opcode, NdOp::LOAD);
                EXPECT_EQ(Op.MemoryOrdering, NdMemoryOrdering::None);
                ++Observed;
              }
          EXPECT_EQ(Observed, Same ? 2u : 0u) << Text.str();
          EXPECT_EQ(Text.count("661: ud2"), Warning ? 1u : 0u) << Text.str();
          EXPECT_EQ(Text.contains("__builtin_trap"), !Warning) << Text.str();
          if (Same)
            EXPECT_GE(Text.count("volatile"), 2u) << Text.str();
        });
      }
}

TEST(X86LinuxKernelSource, PublishedSelfLinkIsReadBackBeforeWarning) {
  for (auto A : {Arch::X86, Arch::X64})
    for (bool Reverse : {false, true})
      for (bool Same : {true, false}) {
        SCOPED_TRACE(unsigned(A));
        SCOPED_TRACE(Same);
        SCOPED_TRACE(Reverse);
        const bool Wide = A == Arch::X64;
        // *link = link; if (enabled && *link != link) WARN_ON(1);
        // A comparison with another value is not a self-link check.
        std::vector<uint8_t> Code;
        if (Wide)
          Code.push_back(0x48);
        Code.insert(Code.end(),
                    {0x89, uint8_t(Wide ? 0x3f : 0), 0x85,
                     uint8_t(Wide ? 0xf6 : 0xd2), 0x74, uint8_t(Wide ? 7 : 6)});
        if (Wide)
          Code.push_back(0x48);
        Code.insert(Code.end(),
                    {uint8_t(Reverse ? 0x39 : 0x3b),
                     uint8_t(Wide ? (Same ? 0x3f : 0x37) : (Same ? 0 : 0x10)),
                     0x74, 2, 0x0f, 0x0b, 0xc3});
        const va_t Site = Entry + Code.size() - 3;
        auto I = linkedSiteImage(A, std::move(Code), "__bug_table", 12);
        bugRecord(I, 0, Site, true, 1);
        readX86LinuxPatchSites(I);
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
          unsigned Observed = 0;
          for (const auto &B : F.Blocks)
            for (const auto &Op : B.Ops)
              if (!Op.Dead && Op.SourceObserved)
                ++Observed;
          EXPECT_EQ(Observed, Same ? 1u : 0u) << Text.str();
          EXPECT_EQ(Text.count("661: ud2"), 1u) << Text.str();
          EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
        });
      }
}

TEST(X86LinuxKernelSource, PausedReaderComparesItsOwnSequenceWord) {
  enum class Path { Retry, OtherWord, OtherValue, NoPause };
  for (auto A : {Arch::X86, Arch::X64})
    for (auto P :
         {Path::Retry, Path::OtherWord, Path::OtherValue, Path::NoPause}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(unsigned(P));
      // jmp poll; spin: pause; poll: mov eax,[seq]; test al,1; jnz spin
      // mov ecx,[seq]; cmp eax,ecx; jne poll; ret
      std::vector<uint8_t> Code = {0xeb, 2,    0xf3, 0x90, 0x8b, 0x05, 0,
                                   0,    0,    0,    0xa8, 1,    0x75, 0xf4,
                                   0x8b, 0x0d, 0,    0,    0,    0,    0x39,
                                   0xc8, 0x75, 0xec, 0xc3};
      if (P == Path::NoPause)
        Code[2] = 0x90;
      if (P == Path::OtherValue)
        Code[21] = 0xca;
      for (unsigned Pos : {6u, 16u}) {
        va_t Address = SiteData + (Pos == 16 && P == Path::OtherWord ? 4 : 0);
        if (A == Arch::X64)
          Address -= Entry + Pos + 4;
        llvm::support::endian::write32le(Code.data() + Pos, Address);
      }
      auto I = linkedSiteImage(A, std::move(Code), ".rodata", 8);
      I.addSymbol("poll_state", SiteData, 8).Origin = NameOrigin::Stated;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        unsigned Observed = 0;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead && Op.SourceObserved)
              ++Observed;
        EXPECT_EQ(Observed, P == Path::Retry ? 2u : 0u) << Text.str();
      });
    }
}

TEST(X86LinuxKernelSource, RecomputedFieldGuardRequiresTheSameDisplacement) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Same : {true, false}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Same);
      // Two independent loads from base + offset, with separate BUG exits.
      // i386 widens the effective address after adding the displacement.
      uint8_t Address = A == Arch::X86 ? 0x50 : 0x57;
      uint8_t Second = Same ? 12 : 16;
      auto I = linkedSiteImage(A,
                               {0x8b, Address, 12, 0x85, 0xd2, 0x74, 8, 0x8b,
                                Address, Second, 0x85, 0xd2, 0x74, 3, 0xc3,
                                0x0f, 0x0b, 0x0f, 0x0b},
                               "__bug_table", 24);
      bugRecord(I, 0, Entry + 15, true, 0);
      bugRecord(I, 12, Entry + 17, true, 0);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        unsigned Observed = 0;
        for (const auto &Block : F.Blocks)
          for (const auto &Op : Block.Ops)
            Observed += !Op.Dead && Op.SourceObserved;
        EXPECT_EQ(Observed, Same ? 2u : 0u) << Text.str();
        if (Same)
          EXPECT_GE(Text.count("volatile"), 2u) << Text.str();
        EXPECT_TRUE(Text.contains("__builtin_trap")) << Text.str();
      });
    }
}

TEST(X86LinuxKernelSource, NestedJumpLabelUsesItsMaterializedResultOnce) {
  // if (arg) first(); else if (static_key) second(); finish();
  // The second condition needs its own block. Its asm result is neither
  // a second call nor a pointer to an unnamed function.
  for (auto A : {Arch::X86, Arch::X64}) {
    const bool Wide = A == Arch::X64;
    std::vector<uint8_t> Code = {0x85,
                                 uint8_t(Wide ? 0xff : 0xc0),
                                 0x74,
                                 7,
                                 0xe8,
                                 17,
                                 0,
                                 0,
                                 0,
                                 0xeb,
                                 9,
                                 uint8_t(Wide ? 0x66 : 0x89),
                                 uint8_t(Wide ? 0x90 : 0xf6),
                                 0xeb,
                                 5,
                                 0xe8,
                                 7,
                                 0,
                                 0,
                                 0,
                                 0xe8,
                                 3,
                                 0,
                                 0,
                                 0,
                                 0xc3,
                                 0xc3,
                                 0xc3,
                                 0xc3};
    auto I =
        linkedSiteImage(A, std::move(Code), "__jump_table", Wide ? 16 : 12);
    I.Symbols.front().Size = 26;
    va_t Target = Entry + 26;
    for (const char *Name : {"first", "second", "finish"})
      I.addSymbol(Name, Target++, 1, true).Origin = NameOrigin::Stated;
    jumpRecord(I, 0, Entry + 11, Entry + 15);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxJumpLabel), 1u);
      EXPECT_EQ(Text.count("__jump_table"), 1u) << Text.str();
      EXPECT_FALSE(Text.contains("(*)(")) << Text.str();
      EXPECT_TRUE(Text.contains("first(")) << Text.str();
      EXPECT_TRUE(Text.contains("second(")) << Text.str();
      EXPECT_TRUE(Text.contains("finish(")) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, JumpLabelsKeepBothPathsAndTheTaggedKey) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Taken : {false, true})
      for (unsigned Size : {2u, 5u}) {
        SCOPED_TRACE(unsigned(A));
        SCOPED_TRACE(Taken);
        SCOPED_TRACE(Size);
        std::vector<uint8_t> Code;
        if (Taken)
          Code = Size == 2 ? std::vector<uint8_t>{0xeb, 4}
                           : std::vector<uint8_t>{0xe9, 4, 0, 0, 0};
        else if (Size == 2)
          Code = A == Arch::X64 ? std::vector<uint8_t>{0x66, 0x90}
                                : std::vector<uint8_t>{0x89, 0xf6};
        else
          Code = A == Arch::X64
                     ? std::vector<uint8_t>{0x0f, 0x1f, 0x44, 0, 0}
                     : std::vector<uint8_t>{0x3e, 0x8d, 0x74, 0x26, 0};
        // mfence; ret; lfence; ret. Neither linked state subsumes the other.
        Code.insert(Code.end(),
                    {0x0f, 0xae, 0xf0, 0xc3, 0x0f, 0xae, 0xe8, 0xc3});
        auto I = linkedSiteImage(A, std::move(Code), "__jump_table",
                                 A == Arch::X64 ? 16 : 12);
        jumpRecord(I, 0, Entry, Entry + Size + 4);
        readX86LinuxPatchSites(I);
        ASSERT_TRUE(I.X86LinuxSites);
        ASSERT_EQ(I.X86LinuxSites->Jumps.size(), 1u);
        const auto &J = I.X86LinuxSites->Jumps.front();
        EXPECT_EQ(J.Size, Size);
        EXPECT_EQ(J.Taken, Taken);
        EXPECT_EQ(J.KeyAndFlags, SiteData + 3);
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
          EXPECT_EQ(countSites(F, Intrinsic::X86LinuxJumpLabel), 1u);
          EXPECT_EQ(Text.count("__jump_table"), 1u) << Text.str();
          EXPECT_TRUE(
              Text.contains(A == Arch::X64 ? ".quad %c1" : ".long %c1"));
          EXPECT_EQ(Text.contains(Size == 2 ? ".byte 0xeb" : ".byte 0xe9"),
                    Taken);
          EXPECT_TRUE(Text.contains("mfence") ||
                      Text.contains("__atomic_thread_fence"))
              << Text.str();
          EXPECT_TRUE(Text.contains("lfence")) << Text.str();
          EXPECT_FALSE(Text.contains("__builtin_trap"));
        });
      }
}

TEST(X86LinuxKernelSource, IndependentSitesCanUseTheSameStaticKey) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    const unsigned Width = A == Arch::X64 ? 16 : 12;
    // test arg0,arg0; jz second; first: jmp next; ret; second: jmp next; ret
    const uint8_t Test = A == Arch::X86 ? 0xc0 : 0xff;
    auto I =
        linkedSiteImage(A, {0x85, Test, 0x74, 3, 0xeb, 0, 0xc3, 0xeb, 0, 0xc3},
                        "__jump_table", 2 * Width);
    jumpRecord(I, 0, Entry + 4, Entry + 6);
    jumpRecord(I, Width, Entry + 7, Entry + 9);
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites);
    ASSERT_EQ(I.X86LinuxSites->Jumps.size(), 2u);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxJumpLabel), 2u);
      EXPECT_EQ(Text.count("__jump_table"), 2u) << Text.str();
      EXPECT_EQ(Text.count("\"i\"(__COUNTER__)"), 2u) << Text.str();
      EXPECT_EQ(Text.count("noinline, minsize"), 1u);
      EXPECT_EQ(Text.count("noinline, noclone"), 1u);
    });
  }
}

TEST(X86LinuxKernelSource, LinuxSiteEvidenceMustBeUniqueCurrentAndLinked) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    auto I =
        linkedSiteImage(A, {0x0f, 0x0b, 0x0f, 0x0b, 0xc3}, "__bug_table", 16);
    bugRecord(I, 0, Entry, false, 1);
    bugRecord(I, 8, Entry, false, 0);
    readX86LinuxPatchSites(I);
    EXPECT_FALSE(I.X86LinuxSites);
    bugRecord(I, 8, Entry + 2, false, 0);
    I.IsRelocatable = true;
    readX86LinuxPatchSites(I);
    EXPECT_FALSE(I.X86LinuxSites);
    I.IsRelocatable = false;
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites);
    I.BytePatchRanges.emplace_back(SiteTable + 4, 1);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 0u);
      EXPECT_EQ(countSites(F, Intrinsic::Ud2), 1u);
      EXPECT_FALSE(Text.contains("__bug_table"));
    });

    const unsigned Width = A == Arch::X64 ? 16 : 12;
    auto J = linkedSiteImage(A, {0xeb, 1, 0xc3, 0xc3}, "__jump_table", Width);
    jumpRecord(J, 0, Entry, Entry + 2); // contradicts the encoded JMP
    readX86LinuxPatchSites(J);
    EXPECT_FALSE(J.X86LinuxSites);
    jumpRecord(J, 0, Entry, Entry + 3);
    readX86LinuxPatchSites(J);
    ASSERT_TRUE(J.X86LinuxSites);
    J.BytePatchRanges.emplace_back(Entry + 1, 1);
    checkKernelProjection(J, [](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxJumpLabel), 0u);
      EXPECT_FALSE(Text.contains("__jump_table"));
    });
  }
}

TEST(X86LinuxKernelSource, MergedJumpTableRequiresBoundsOrMixedEvidence) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    const unsigned Width = A == Arch::X64 ? 16 : 12;
    // NOP, JMP, RET, RET. A single NOP record in arbitrary data is not proof.
    auto I = linkedSiteImage(A, {0x66, 0x90, 0xeb, 1, 0xc3, 0xc3}, ".rodata",
                             5 * Width);
    if (A == Arch::X86) {
      I.Segments.front().Data[0] = 0x89;
      I.Segments.front().Data[1] = 0xf6;
    }
    jumpRecord(I, 0, Entry, Entry + 4);
    readX86LinuxPatchSites(I);
    EXPECT_FALSE(I.X86LinuxSites);
    jumpRecord(I, Width, Entry + 2, Entry + 5);
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites);
    EXPECT_EQ(I.X86LinuxSites->Jumps.size(), 2u);
    // A second plausible run makes blind recovery ambiguous.
    jumpRecord(I, 3 * Width, Entry, Entry + 4);
    jumpRecord(I, 4 * Width, Entry + 2, Entry + 5);
    readX86LinuxPatchSites(I);
    EXPECT_FALSE(I.X86LinuxSites);
    Symbol Start, Stop;
    Start.Name = "__start___jump_table";
    Start.Addr = SiteTable;
    Stop.Name = "__stop___jump_table";
    Stop.Addr = SiteTable + Width;
    I.Symbols.push_back(Start);
    readX86LinuxPatchSites(I);
    EXPECT_FALSE(I.X86LinuxSites);
    I.Symbols.push_back(Stop);
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites);
    EXPECT_EQ(I.X86LinuxSites->Jumps.size(), 1u);
    EXPECT_EQ(I.X86LinuxSites->Jumps.front().Site, Entry);
  }
}

TEST(X86LinuxKernelSource, CoincidentLabelStillEmitsTheSelector) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    auto I = linkedSiteImage(A, {0xeb, 0, 0x0f, 0xae, 0xe8, 0xc3},
                             "__jump_table", A == Arch::X64 ? 16 : 12);
    jumpRecord(I, 0, Entry, Entry + 2);
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(I.X86LinuxSites);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxJumpLabel), 1u);
      EXPECT_EQ(Text.count("__jump_table"), 1u) << Text.str();
      EXPECT_TRUE(Text.contains("lfence")) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap"));
    });
  }
}

TEST(X86LinuxKernelSource, XstateFaultSkipsSuccessAndRetainsTheWarn) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Save : {true, false}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Save);
      // EDX:EAX = 0:1 for XSAVE; FXRSTOR has status zero on entry.
      std::vector<uint8_t> Code =
          Save ? std::vector<uint8_t>{0xb8, 1, 0, 0, 0, 0x31, 0xd2}
               : std::vector<uint8_t>{0x31, 0xc0};
      const auto Site = Entry + Code.size();
      if (A == Arch::X64)
        Code.push_back(0x48);
      Code.insert(Code.end(), {0x0f, 0xae, uint8_t(Save ? 0x27 : 0x0f)});
      if (Save)
        Code.insert(Code.end(), {0x31, 0xff}); // xor edi,edi
      const auto Resume = Entry + Code.size();
      Code.insert(Code.end(), {0x85, uint8_t(Save ? 0xff : 0xc0), 0x74, 2, 0x0f,
                               0x0b, 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), "__bug_table", 12);
      bugRecord(I, 0, Resume + 4, true, 0x903);
      stateFixup(I, Site, Resume, Save ? 0xfff20711 : 0xfff20011);
      readX86LinuxPatchSites(I);
      ASSERT_TRUE(I.X86LinuxSites);
      ASSERT_EQ(I.X86LinuxSites->RegisterFixups.size(), 1u);
      const auto Id = Save ? Intrinsic::X86LinuxXsaveStatus
                           : Intrinsic::X86LinuxFxrstorStatus;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_EQ(countSites(F, Id), 1u);
        EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 1u);
        EXPECT_TRUE(Text.contains("__bug_table")) << Text.str();
        EXPECT_TRUE(Text.contains("__ex_table")) << Text.str();
        EXPECT_TRUE(Text.contains(Save ? "661: xsave" : "661: fxrstor"));
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
      });

      // A stale table, or a successful write to a different GPR, cannot
      // justify the fault predicate, even if the fixup address is correct.
      if (Save) {
        stateFixup(I, Site, Resume, 0xfff20611);
        readX86LinuxPatchSites(I);
      } else {
        I.BytePatchRanges.emplace_back(ExceptionTable + 9, 1);
      }
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_EQ(countSites(F, Id), 0u);
        EXPECT_FALSE(Text.contains("__ex_table"));
      });
    }
}

TEST(X86LinuxKernelSource, SgxLeafCallUsesOnlyConsumedReturnRegisters) {
  // The retry path uses the same scalar call. ETRACK takes RCX, not a
  // second result of the call in RDX. EWB actually consumes RDX.
  for (uint8_t Leaf : {12, 11}) {
    SCOPED_TRACE(unsigned(Leaf));
    auto I = linkedSiteImage(
        Arch::X64,
        {0xe8, 21,   0,    0, 0, 0x83, 0xf8, 11,   0x75, 15,   0x31, 0xc9,
         0xb8, Leaf, 0,    0, 0, 0x0f, 1,    0xcf, 0xe8, 1,    0,    0,
         0,    0xc3, 0xba, 1, 0, 0,    0,    0x8b, 7,    0x89, 0x17, 0xc3},
        ".rodata", 32);
    I.Symbols.front().Size = 26;
    I.addSymbol("operation", Entry + 26, 10, true).Origin = NameOrigin::Stated;
    stateFixup(I, Entry + 17, Entry + 20, 18);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxEncls), 1u);
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Calls;
            if (Op.Addr == Entry)
              EXPECT_EQ(Op.Output.Size > 8, Leaf == 11) << Text.str();
          }
      EXPECT_EQ(Calls, 2u);
      if (Leaf == 12) {
        EXPECT_FALSE(Text.contains("nd_record")) << Text.str();
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, EnclsFaultKeepsStatusAndWarningContinuation) {
  // __encls_N skips the success-only XOR. __encls_ret_N instead returns
  // the leaf status on success, sharing the resume PC with the handler.
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Clear : {true, false}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Clear);
      std::vector<uint8_t> Code = {
          0xb8, uint8_t(Clear ? 6 : 3), 0, 0, 0, 0x31, 0xdb, 0x31, 0xc9, 0x31,
          0xd2};
      const auto Site = Entry + Code.size();
      Code.insert(Code.end(), {0x0f, 0x01, 0xcf});
      if (Clear)
        Code.insert(Code.end(), {0x31, 0xc0});
      const auto Resume = Entry + Code.size();
      Code.insert(Code.end(), {0x85, 0xc0, 0x74, 2, 0x0f, 0x0b, 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), "__bug_table", 12);
      bugRecord(I, 0, Resume + 4, true, 0x903);
      stateFixup(I, Site, Resume, 18);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 1u);
        EXPECT_TRUE(Text.contains("__bug_table")) << Text.str();
        EXPECT_EQ(countSites(F, Intrinsic::X86LinuxEncls), 1u);
        EXPECT_TRUE(Text.contains("661: encls"));
        EXPECT_TRUE(Text.contains("__ex_table"));
        EXPECT_TRUE(Text.contains(".long 18"));
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
      });
      auto NoFixup = [](const MedFunc &, llvm::StringRef Text) {
        EXPECT_FALSE(Text.contains("__ex_table")) << Text.str();
      };
      for (uint32_t Other : {15u, 0x1012u}) {
        stateFixup(I, Site, Resume, Other);
        readX86LinuxPatchSites(I);
        checkKernelProjection(I, NoFixup);
      }
      stateFixup(I, Site, Resume, 18);
      readX86LinuxPatchSites(I);
      I.BytePatchRanges.emplace_back(Clear ? Resume - 1 : ExceptionTable + 8,
                                     1);
      checkKernelProjection(I, NoFixup);
    }
}

TEST(X86LinuxKernelSource, MceSafeRestoreReturnsTrapNumberNotFixedError) {
  // XSTATE_OP(XRSTOR[S]): AX is both the mask low word and the result.
  // The failure edge must skip XOR; FPU_RESTORE is a different handler.
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Supervisor : {true, false}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Supervisor);
      std::vector<uint8_t> Code = {0xb8, 1, 0, 0, 0, 0x31, 0xd2};
      const auto Site = Entry + Code.size();
      if (A == Arch::X64)
        Code.push_back(0x48);
      Code.insert(Code.end(), {0x0f, uint8_t(Supervisor ? 0xc7 : 0xae),
                               uint8_t(Supervisor ? 0x1f : 0x2f), 0x31, 0xc0});
      const auto Resume = Entry + Code.size();
      Code.insert(Code.end(), {0x85, 0xc0, 0x74, 2, 0x0f, 0x0b, 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), "__bug_table", 12);
      bugRecord(I, 0, Resume + 4, true, 0x903);
      stateFixup(I, Site, Resume, 15);
      readX86LinuxPatchSites(I);
      ASSERT_TRUE(I.X86LinuxSites);
      ASSERT_EQ(I.X86LinuxSites->RegisterFixups.size(), 1u);
      EXPECT_EQ(I.X86LinuxSites->RegisterFixups.front().Handler,
                X86LinuxRegisterFixup::Kind::TrapNumber);
      const auto Id = Supervisor ? Intrinsic::X86LinuxXrstorsFault
                                 : Intrinsic::X86LinuxXrstorFault;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_EQ(countSites(F, Id), 1u);
        EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 1u);
        EXPECT_TRUE(Text.contains("__bug_table")) << Text.str();
        EXPECT_TRUE(Text.contains("__ex_table")) << Text.str();
        EXPECT_TRUE(Text.contains(Supervisor ? "661: xrstors" : "661: xrstor"));
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
      });
      for (uint32_t Other : {6u, 0x100fu}) {
        stateFixup(I, Site, Resume, Other);
        readX86LinuxPatchSites(I);
        ASSERT_TRUE(I.X86LinuxSites);
        EXPECT_TRUE(I.X86LinuxSites->RegisterFixups.empty());
      }
    }
}

TEST(X86LinuxKernelSource, LoopNonzeroSourceDoesNotConsumeOldScanDestination) {
  // Both entries into the BSR loop require a nonzero count. The initial
  // test and the back edge refer to different SSA versions.
  for (Arch A : {Arch::X86, Arch::X64}) {
    const bool Wide = A == Arch::X64;
    std::vector<uint8_t> Code;
    if (Wide)
      Code = {0x48, 0x85, 0xd2, 0x74, 16, // test rdx,rdx; je done
              0x48, 0x0f, 0xbd, 0xca,     // bsr rcx,rdx
              0x89, 0x0f,                 // mov [rdi],ecx
              0x48, 0x83, 0xc7, 4,        // add rdi,4
              0x48, 0x83, 0xea, 1,    0x75, 0xf0, 0xc3};
    else
      Code = {0x85, 0xd2, 0x74, 13, // test edx,edx; je done
              0x0f, 0xbd, 0xca,     // bsr ecx,edx
              0x89, 0x08,           // mov [eax],ecx
              0x83, 0xc0, 4,        // add eax,4
              0x83, 0xea, 1,    0x75, 0xf3, 0xc3};
    auto I = image(A, BinaryFormat::ELF, std::move(Code));
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(F.Params.size(), Wide ? 3u : 2u) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      EXPECT_TRUE(Text.contains("clz")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, HighByteDoesNotRequireAnExistingDwordRead) {
  // The live-in is a single argument whether the program consumes just
  // the high byte, both bytes independently, or a modified word.
  for (Arch A : {Arch::X86, Arch::X64})
    for (unsigned K : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(K);
      const uint8_t Base = A == Arch::X86 ? 0 : 7; // [eax] or [rdi]
      std::vector<uint8_t> Code{0x0f, 0xb6, 0xce}; // movzx ecx,dh
      if (K == 1)
        Code.insert(Code.end(), {0x88, uint8_t(0x50 + Base), 4}); // store DL
      if (K == 2)
        Code = {0x80, 0xce, 0x40, 0x0f, 0xb7, 0xca}; // or dh,64; movzx ecx,dx
      if (K == 3)
        Code.insert(Code.begin(), {0x31, 0xd2});                // xor edx,edx
      Code.insert(Code.end(), {0x89, uint8_t(8 + Base), 0xc3}); // store ECX
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        const auto P = llvm::find_if(
            F.Params, [](const MedVar &V) { return V.RegOff == x86reg::RDX; });
        if (K == 3)
          EXPECT_EQ(P, F.Params.end()) << Text.str();
        else {
          ASSERT_NE(P, F.Params.end()) << Text.str();
          EXPECT_GE(P->Size, 2u) << Text.str();
          EXPECT_TRUE(Text.contains(A == Arch::X64 ? "arg2" : "arg1"))
              << Text.str();
        }
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      });
    }
}

TEST(X86LinuxKernelSource, HighByteBelongsToIncomingAmd64Argument) {
  // mov eax,edx; test dh,1; jz done; inc eax; done: ret
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x89, 0xd0, 0xf6, 0xc6, 1, 0x74, 2, 0xff, 0xc0, 0xc3});
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    EXPECT_FALSE(Text.contains("incoming register has no definition"));
    EXPECT_FALSE(Text.contains("__builtin_trap"));
  });
}

TEST(X86LinuxKernelSource, VcpuPredicateRequiresActualSaveAndRestore) {
  using namespace llvm::support::endian;
  for (bool Unlock : {false, true})
    for (bool Match : {true, false}) {
      SCOPED_TRACE(Unlock);
      // The predicate produces AX. The unlock consumes DI, preserving a
      // previously loaded DX across the indirect call, but has no result.
      auto I = image(Arch::X64, BinaryFormat::ELF,
                     {0xff, 0x15, 58, 0, 0, 0, 1, 0xf8, 0xc3});
      auto &Text = I.Segments.front();
      if (Unlock)
        Text.Data = {0x48, 0x8b, 0x17, 0xff, 0x15, 55,  0,
                     0,    0,    0x48, 0x89, 0xd0, 0xc3};
      Text.Data.resize(16);
      Text.Data.insert(Text.Data.end(),
                       {0x51, 0x52, 0x56, 0x57, 0x41, 0x50, 0x41, 0x51, 0x41,
                        0x52, 0x41, 0x53, 0xe8, 13,   0,    0,    0,    0x41,
                        0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x5f, 0x5e,
                        0x5a, 0x59, 0xc3, 0x31, 0xc0, 0xc3});
      if (Unlock) {
        Text.Data.resize(46);
        Text.Data.insert(Text.Data.end(), {0xc6, 0x07, 0, 0xc3});
      }
      if (!Match)
        Text.Data[41] = 0x5e; // does not restore RDI
      Text.Data.resize(96);
      Text.Size = Text.FileSz = Text.Data.size();
      write64le(Text.Data.data() + 64, Entry + 16);
      write64le(Text.Data.data() + 80, Entry + (Unlock ? 3 : 0));
      Text.Data[89] = 6;
      I.Symbols.front().Size = Unlock ? 13 : 9;
      auto Thunk = Symbol::makeFunc(Entry + 16, 30);
      Thunk.Origin = NameOrigin::Stated;
      Thunk.Name = Unlock ? "__raw_callee_save___native_queued_spin_unlock"
                          : "__raw_callee_save___native_vcpu_is_preempted";
      I.Symbols.push_back(Thunk);
      auto Native = Symbol::makeFunc(Entry + 46, Unlock ? 4 : 3);
      Native.Origin = NameOrigin::Stated;
      Native.Name =
          Unlock ? "__native_queued_spin_unlock" : "__native_vcpu_is_preempted";
      I.Symbols.push_back(Native);
      Symbol Table;
      Table.Name = "pv_ops";
      Table.Addr = Entry + 64;
      Table.Origin = NameOrigin::Stated;
      Table.Size = 8;
      I.Symbols.push_back(Table);
      Section Record;
      Record.Name = ".parainstructions";
      Record.VA = Entry + 80;
      Record.Size = Record.FileSz = 16;
      I.Sections.push_back(Record);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Source) {
        bool Found = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::INDIR_CALL) {
              Found = true;
              EXPECT_EQ(Op.CallPreservedGPRs == 0xfffe, Match);
              if (Match) {
                EXPECT_EQ(Op.NumInputs, 2);
                EXPECT_EQ(Op.Output.Size == 0, Unlock);
                EXPECT_FALSE(Source.contains("no recovered")) << Source.str();
              }
            }
        EXPECT_TRUE(Found);
      });
    }
}

TEST(X86LinuxKernelSource, I386ParavirtCalleeSaveKeepsOnlyCX) {
  using llvm::support::endian::write32le;
  for (bool Unlock : {true, false}) {
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x8b, 0x0a, 0xff, 0x15, 0, 0, 0, 0, 0x89, 0xc8, 0xc3});
    auto &T = I.Segments.front();
    // push ebp; mov ebp,esp; push ecx; call native; pop ecx; pop ebp; ret
    T.Data.resize(16);
    T.Data.insert(T.Data.end(), {0x55, 0x89, 0xe5, 0x51, 0xe8, 3, 0, 0, 0, 0x59,
                                 0x5d, 0xc3, 0x31, 0xc0, 0xc3});
    if (Unlock) {
      T.Data.resize(28);
      T.Data.insert(T.Data.end(), {0xc6, 0x00, 0, 0xc3});
    }
    T.Data.resize(72);
    T.Size = T.FileSz = T.Data.size();
    write32le(T.Data.data() + 4, Entry + 48);
    write32le(T.Data.data() + 48, Entry + 16);
    write32le(T.Data.data() + 64, Entry + 2);
    T.Data[69] = 6;
    T.Data[70] = 5; // CLBR_EAX | CLBR_EDX, not the x64 register mask.
    I.Symbols.front().Size = 11;
    std::string Name =
        Unlock ? "__native_queued_spin_unlock" : "__native_vcpu_is_preempted";
    I.addSymbol("__raw_callee_save_" + Name, Entry + 16, 12, true).Origin =
        NameOrigin::Stated;
    I.addSymbol(Name, Entry + 28, Unlock ? 4 : 3, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("pv_ops", Entry + 48, 4, false).Origin = NameOrigin::Stated;
    Section Record;
    Record.Name = ".parainstructions";
    Record.VA = Entry + 64;
    Record.Size = Record.FileSz = 8;
    I.Sections.push_back(Record);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            Found = true;
            ASSERT_TRUE(Op.IntegerCallSignature);
            const auto &Args = Op.IntegerCallSignature->Parameters;
            ASSERT_EQ(Args.size(), 1u);
            EXPECT_EQ(Args[0].Register, x86reg::RAX);
            EXPECT_EQ(Args[0].Bytes, 4);
            EXPECT_EQ(Op.CallPreservedGPRs, 1u << (x86reg::RCX / 8));
            EXPECT_EQ(Op.Output.Size == 0, Unlock);
          }
      EXPECT_TRUE(Found);
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
    if (Unlock) {
      // Ending on the void slot cannot return the pre-call value of EAX.
      I.Segments.front().Data[8] = I.Segments.front().Data[9] = 0x90;
      checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
        EXPECT_TRUE(C.contains("void virtualization_test(")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
    I.Segments.front().Data[70] = 7;
    EXPECT_TRUE(x86LinuxCalls(I)->ParavirtSites.empty());
    I.Segments.front().Data[70] = 5;
    I.Segments.front().Data[25] = 0x5a; // restores DX instead of CX
    EXPECT_TRUE(x86LinuxCalls(I)->ParavirtSites.empty());
  }
}

TEST(X86LinuxKernelSource, I386PatRangeKeepsTwoStackWordsAndMutableSlot) {
  using llvm::support::endian::write32le;
  for (bool Thunk : {false, true}) {
    for (bool Match : {true, false}) {
      SCOPED_TRACE(Thunk);
      SCOPED_TRACE(Match);
      // EDX:EAX holds start. Both halves of end must stay on the stack,
      // even though the compiler has flattened these u64s to four words.
      std::vector<uint8_t> Code{0x6a, 4, 0x6a, 3, 0x8b, 0x0d, 0, 0, 0, 0};
      write32le(Code.data() + 6, SiteData + 4);
      if (Thunk)
        Code.insert(Code.end(), {0xe8, 5, 0, 0, 0});
      else
        Code.insert(Code.end(), {0xff, 0xd1});
      Code.insert(Code.end(), {0x83, 0xc4, 8, 0xc3});
      const auto Size = Code.size();
      Code.push_back(0xc3);
      if (Thunk)
        Code.insert(Code.end(),
                    {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x0c, 0x24, 0xc3});
      auto I = linkedSiteImage(Arch::X86, std::move(Code), ".data", 4);
      I.Symbols.front().Size = Size;
      I.addSymbol("x86_platform", SiteData, 12).Origin = NameOrigin::Stated;
      I.addSymbol("is_ISA_range", Entry + Size, 1, true).Origin =
          NameOrigin::Stated;
      if (Thunk)
        I.addSymbol("__x86_indirect_thunk_ecx", Entry + Size + 1, 10, true)
            .Origin = NameOrigin::Stated;
      auto *Table = I.Segments.back().Data.data() + 0x100;
      write32le(Table + (Match ? 4 : 8), Entry + Size);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &Call = F.CallInfos.front();
        EXPECT_TRUE(Call.IsIndirect);
        EXPECT_EQ(C.contains("regparm(2)"), Match) << C.str();
        if (!Match)
          return;
        ASSERT_EQ(Call.Args.size(), 4u) << C.str();
        const auto &Op = F.Blocks[Call.BlockId].Ops[Call.OpIdx];
        ASSERT_TRUE(Op.IntegerCallSignature);
        const auto &Args = Op.IntegerCallSignature->Parameters;
        ASSERT_EQ(Args.size(), 4u);
        EXPECT_EQ(Args[0].Register, x86reg::RAX);
        EXPECT_EQ(Args[1].Register, x86reg::RDX);
        EXPECT_EQ(Args[2].StackOffset, 4);
        EXPECT_EQ(Args[3].StackOffset, 8);
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
  }
}

TEST(X86LinuxKernelSource, I386ApicMethodKeepsTheRegisterAndValue) {
  using llvm::support::endian::write32le;
  for (bool Thunk : {false, true}) {
    for (bool Match : {true, false}) {
      SCOPED_TRACE(Thunk);
      SCOPED_TRACE(Match);
      // mov edx,value; mov eax,[apic]; mov ecx,[eax+8]; mov eax,reg
      // A plain indirect call and a retpoline use the same member.
      std::vector<uint8_t> Code{0xba, 37,   0,    0, 0,    0xa1, 0, 0, 0,
                                0,    0x8b, 0x48, 8, 0xb8, 17,   0, 0, 0};
      if (Thunk)
        Code.insert(Code.end(), {0xe8, 2, 0, 0, 0});
      else
        Code.insert(Code.end(), {0xff, 0xd1});
      Code.push_back(0xc3);
      const auto Size = Code.size();
      Code.push_back(0xc3);
      if (Thunk)
        Code.insert(Code.end(),
                    {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x0c, 0x24, 0xc3});
      auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 4);
      I.Symbols.front().Size = Size;
      write32le(I.Segments.front().Data.data() + 6, SiteData);
      auto *Data = I.Segments.back().Data.data() + 0x100;
      write32le(Data, SiteData + 4);
      write32le(Data + 4,
                Entry + Size); // EOI and write may share their initializer.
      if (Match)
        write32le(Data + 12, Entry + Size);
      I.addSymbol("apic", SiteData, 4).Origin = NameOrigin::Stated;
      I.addSymbol("apic_default", SiteData + 4, 12).Origin = NameOrigin::Stated;
      I.addSymbol("native_apic_mem_write", Entry + Size, 1, true).Origin =
          NameOrigin::Stated;
      if (Thunk)
        I.addSymbol("__x86_indirect_thunk_ecx", Entry + Size + 1, 10, true)
            .Origin = NameOrigin::Stated;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
        const auto &CI = F.CallInfos.front();
        const auto &Call = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
        EXPECT_EQ(Call.Opcode, NdOp::INDIR_CALL);
        EXPECT_EQ(bool(CI.SourceCalleeType && CI.SourceCalleeType->RetType &&
                       CI.SourceCalleeType->RetType->Kind == NdTypeKind::Void),
                  Match)
            << C.str();
        if (Match) {
          EXPECT_EQ(CI.Args.size(), 2u) << C.str();
          EXPECT_EQ(Call.Output.Size, 0u);
          EXPECT_FALSE(C.contains("no recovered semantics")) << C.str();
          EXPECT_FALSE(C.contains("native_apic_mem_write(")) << C.str();
        }
      });
    }
  }
}

TEST(X86LinuxKernelSource, IcrReadRetainsBothLoadsAndHighResult) {
  using llvm::support::endian::write32le;
  for (bool Match : {true, false}) {
    // mov eax,[apic]; mov eax,[eax+8]; call eax; mov eax,edx; ret
    auto I = linkedSiteImage(Arch::X86,
                             {0xa1, 0, 0, 0, 0, 0x8b, 0x40, 8, 0xff, 0xd0, 0x89,
                              0xd0, 0xc3, 0x31, 0xc0, 0x31, 0xd2, 0xc3},
                             ".rodata", 4);
    I.Symbols.front().Size = 13;
    write32le(I.Segments.front().Data.data() + 1, SiteData);
    auto *Data = I.Segments.back().Data.data() + 0x100;
    write32le(Data, SiteData + 4);
    write32le(Data + (Match ? 12 : 8), Entry + 13);
    I.addSymbol("apic", SiteData, 4).Origin = NameOrigin::Stated;
    I.addSymbol("apic_default", SiteData + 4, 12).Origin = NameOrigin::Stated;
    I.addSymbol("native_apic_icr_read", Entry + 13, 5, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Source) {
      bool Found = false;
      unsigned Loads = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops) {
          if (!Op.Dead && Op.Opcode == NdOp::LOAD)
            ++Loads;
          if (Op.Opcode == NdOp::INDIR_CALL) {
            Found = true;
            EXPECT_EQ(Op.Output.Size == 8, Match) << Source.str();
            if (Match) {
              EXPECT_EQ(Op.NumInputs, 1);
              EXPECT_FALSE(Source.contains("no recovered")) << Source.str();
            }
          }
        }
      EXPECT_TRUE(Found);
      EXPECT_GE(Loads, 2u);
    });
  }
}

TEST(X86LinuxKernelSource, VoidFpuReturnDoesNotInferTaskPointerAfterWarn) {
  for (bool Known : {true, false}) {
    auto I = linkedSiteImage(Arch::X86, {0x0f, 0x0b, 0xb8, 1, 0, 0, 0, 0xc3},
                             "__bug_table", 12);
    I.Symbols.front().Name = Known ? "switch_fpu_return" : "unrelated";
    I.Symbols.front().Origin = NameOrigin::Stated;
    bugRecord(I, 0, Entry, true, 1);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 1u);
      EXPECT_TRUE(Text.contains("__bug_table"));
      EXPECT_FALSE(Text.contains("no recovered"));
      bool Returns = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::RETURN) {
            EXPECT_EQ(Op.NumInputs, Known ? 0 : 1) << Text.str();
            Returns = true;
          }
      EXPECT_TRUE(Returns);
    });
  }
}

TEST(X86LinuxKernelSource, LegacySaveSkipsFwaitOnlyOnFault) {
  // Incoming AX is not the predicate: even if it is nonzero on entry,
  // FNSAVE success must still reach FWAIT.
  auto I = linkedSiteImage(
      Arch::X86, {0xb8, 7, 0, 0, 0, 0xdd, 0x37, 0x9b, 0xc3}, ".rodata", 4);
  stateFixup(I, Entry + 5, Entry + 8, 15);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_EQ(countSites(F, Intrinsic::X86LinuxFnsaveFault), 1u);
    EXPECT_TRUE(Text.contains("661: fnsave")) << Text.str();
    EXPECT_TRUE(Text.contains("__ex_table"));
    EXPECT_TRUE(Text.contains("fwait") || Text.contains("wait")) << Text.str();
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    bool Conditional = false;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        Conditional |= Op.Opcode == NdOp::COND_BR && Op.Addr == Entry + 5;
    EXPECT_TRUE(Conditional);
  });
}

TEST(X86LinuxKernelSource, BalancedLoopReadsAnIncomingStackWord) {
  for (bool Balanced : {false, true}) {
    SCOPED_TRACE(Balanced);
    // mov rax,r9; add rax,[rsp+16]; loop: push rdx; add rax,[rsp+16];
    // add rsp,8/16; dec edi; jnz loop; ret. The second load reads
    // argument 6 every iteration only if the backedge restores SP.
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x4c, 0x89, 0xc8, 0x48, 3,    0x44,
                    0x24, 16,   0x52, 0x48, 3,    0x44,
                    0x24, 16,   0x48, 0x83, 0xc4, uint8_t(Balanced ? 8 : 16),
                    0xff, 0xcf, 0x75, 0xf2, 0xc3});
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool UsesFirstWord = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            UsesFirstWord |=
                Op.Inputs[K].Kind == MedVar::Param && Op.Inputs[K].Id == 6;
      EXPECT_EQ(UsesFirstWord, Balanced) << C.str();
      if (Balanced) {
        EXPECT_EQ(F.Params.size(), 8u) << C.str();
        EXPECT_FALSE(C.contains("var_8")) << C.str();
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, BalancedNestedJoinsReadIncomingStackWords) {
  // Outer and inner SP PHIs feed each other through the shared latch.
  // The inner backedge also has a push. A different pop invalidates both
  // loop-based reads, not the incoming word read before either loop.
  for (bool Balanced : {false, true}) {
    SCOPED_TRACE(Balanced);
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0x4c, 0x89, 0xc8, // mov rax,r9
               0x48, 3,    0x44, 0x24,
               16,                   // add rax,[rsp+16]
               0xff, 0xcf, 0x74, 27, // outer: dec edi; jz exit
               0x48, 3,    0x44, 0x24,
               8,                    // inner: add rax,[rsp+8]
               0x85, 0xf6, 0x74, 14, // test esi,esi; je latch
               0x52,                 // push rdx
               0x48, 3,    0x44, 0x24,
               32,                                           // add rax,[rsp+32]
               0x48, 0x83, 0xc4, uint8_t(Balanced ? 8 : 16), // add rsp,8/16
               0xff, 0xca, 0x75, 0xe9, // dec edx; jne inner
               0x85, 0xc9, 0x75, 0xe1, // latch: test ecx,ecx; jne outer
               0xc3});                 // exit: ret
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.Params.size(), Balanced ? 9u : 8u) << C.str();
      bool First = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            First |= Op.Inputs[K].Kind == MedVar::Param && Op.Inputs[K].Id == 6;
      EXPECT_EQ(First, Balanced) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, LoopPushesAfterEpilogueFitInFrame) {
  // A conditional arm below RET pushes three words on the existing
  // 72-byte frame, then rejoins the loop. The third push needs 96 bytes
  // on the first pass, whatever the arm restores. Restoring four words
  // instead leaves the backedge offset unknown: the word read above the
  // pushes is then no stack parameter.
  for (bool Balanced : {false, true}) {
    SCOPED_TRACE(Balanced);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x4c, 0x89, 0xc8, 0x48, 0x83, 0xec,
                    72,   0x48, 0x89, 0x3c, 0x24, 0x85,
                    0xf6, 0x75, 9,    0xff, 0xcf, 0x75,
                    0xf8, 0x48, 0x83, 0xc4, 72,   0xc3,
                    0x52, 0x56, 0x51, 0x48, 3,    0x44,
                    0x24, 104,  0x48, 0x83, 0xc4, uint8_t(Balanced ? 24 : 32),
                    0xeb, 0xe9});
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_GE(F.FrameSize, 96) << C.str();
      EXPECT_EQ(F.Params.size(), Balanced ? 7u : 6u) << C.str();
      if (Balanced)
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386PatColdPushReservesTheDeepestWord) {
  // Five pushes on top of a 60-byte frame, after the hot RET in address
  // order. A switch to a different stack must not grow the original one.
  for (bool Pivot : {false, true}) {
    SCOPED_TRACE(Pivot);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x83, 0xec, 60,   0x89, 0x04, 0x24,
                    0x85, 0xc0, 0x75, 4,    0x83, 0xc4,
                    60,   0xc3, 0x89, 0xe7, 0x89, uint8_t(Pivot ? 0xcc : 0xc9),
                    0x51, 0x52, 0x50, 0x51, 0x52, 0xe8,
                    7,    0,    0,    0,    0x83, 0xc4,
                    20,   0x89, 0xfc, 0xeb, 0xe7, 0xc3});
    I.Symbols.front().Size = 35;
    I.addSymbol("callee", Entry + 35, 1, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.FrameSize >= 80, !Pivot) << C.str();
      EXPECT_TRUE(C.contains("callee(")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, RestoreTransferReadsCurrentFrameAfterHandler) {
  // mov rsp,rdi; call handler; jmp error_return. A real handler can
  // change the frame. Reload its words only after the call.
  for (bool Matches : {false, true}) {
    SCOPED_TRACE(Matches);
    std::vector<uint8_t> Code = {
        0x48, 0x89, 0xfc, 0xe8, 5, 0, 0, 0, 0xe9, 1, 0, 0, 0, 0xc3,
        // testb $3,CS(%rsp); jz kernel; jmp user
        0xf6, 0x84, 0x24, 0x88, 0, 0, 0, 3, 0x0f, 0x84, 5, 0, 0, 0, 0xe9, 29, 0,
        0, 0, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5d, 0x5b, 0x41,
        0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x58, 0x59, 0x5a, 0x5e, 0x5f,
        0x48, 0x83, 0xc4, 8, 0x0f, 0x0b,
        // Read SS, then stop at a real trap.
        0x48, 0x8b, 0x84, 0x24, 0xa0, 0, 0, 0, 0x0f, 0x0b};
    if (!Matches)
      Code[17] = 0x80; // Tests IP, not CS.
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = 13;
    I.addSymbol("handler", Entry + 13, 1, true).Origin = NameOrigin::Stated;
    I.addSymbol("error_return", Entry + 14, 19, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("restore_regs_and_return_to_kernel", Entry + 33, 29, false)
        .Origin = NameOrigin::Stated;
    I.addSymbol("swapgs_restore_regs_and_return_to_usermode", Entry + 62, 10,
                false)
        .Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          bool Found = false;
          for (auto &B : F.Blocks)
            for (auto &Op : B.Ops)
              if (Op.Opcode == NdOp::CALL && Op.Addr == Entry + 8) {
                Found = true;
                EXPECT_EQ(bool(Op.IntegerCallSignature), Matches) << C.str();
                if (Matches && Op.IntegerCallSignature) {
                  const auto &P = Op.IntegerCallSignature->Parameters;
                  ASSERT_EQ(P.size(), 21u);
                  for (size_t N = 0; N < P.size(); ++N) {
                    EXPECT_EQ(P[N].Kind, SourceABICarrierKind::Stack);
                    EXPECT_EQ(P[N].StackOffset, int64_t(N * 8));
                  }
                }
              }
          EXPECT_TRUE(Found) << C.str();
          EXPECT_TRUE(C.contains("handler(")) << C.str();
          EXPECT_TRUE(C.contains("__builtin_trap")) << C.str();
          if (Matches)
            EXPECT_FALSE(C.contains("no recovered")) << C.str();
        },
        Entry + 14);
  }
}

TEST(X86LinuxKernelSource, InterruptedWordsAreNotMissingOutgoingStores) {
  for (bool HasCode : {false, true}) {
    SCOPED_TRACE(HasCode);
    // cld; [push -1]; call save; mov rsp,rax; mov rdi,rsp; ud2.
    // With a hardware error code, the interrupted IP is one slot higher.
    std::vector<uint8_t> Code = {0xfc};
    if (!HasCode)
      Code.insert(Code.end(), {0x6a, 0xff});
    Code.insert(Code.end(), {0xe8, 8, 0, 0, 0, 0x48, 0x89, 0xc4, 0x48, 0x89,
                             0xe7, 0x0f, 0x0b});
    const size_t Start = Code.size();
    // PUSH_AND_CLEAR_REGS save_ret=1; test CS; lea rax,[rsp+8]; ret.
    Code.insert(
        Code.end(),
        {0x56, 0x48, 0x8b, 0x74, 0x24, 8,    0x48, 0x89, 0x7c, 0x24, 8,    0x52,
         0x51, 0x50, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x53, 0x55,
         0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x56, 0x31, 0xf6, 0x31,
         0xd2, 0x31, 0xc9, 0x45, 0x31, 0xc0, 0x45, 0x31, 0xc9, 0x45, 0x31, 0xd2,
         0x45, 0x31, 0xdb, 0x31, 0xdb, 0x31, 0xed, 0x45, 0x31, 0xe4, 0x45, 0x31,
         0xed, 0x45, 0x31, 0xf6, 0x45, 0x31, 0xff, 0xf6, 0x84, 0x24, 0x90, 0,
         0,    0,    3,    0x48, 0x8d, 0x44, 0x24, 8,    0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name = "asm_vector";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = Start;
    // SYM_CODE_START_LOCAL defines a sized STT_NOTYPE symbol.
    I.addSymbol("error_entry", Entry + Start, I.Segments.front().Size - Start,
                false)
        .Origin = NameOrigin::Stated;
    auto Check = [](BinaryImage &I, bool Matched, bool Gap = false) {
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        // HighC can discard the unused call result along with its
        // CallInfo; the arguments must still reach the emitted call.
        if (!F.CallInfos.empty()) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          EXPECT_EQ(bool(Op.IntegerCallSignature), Matched) << Text.str();
          if (Matched) {
            ASSERT_EQ(CI.Args.size(), 9u) << Text.str();
            for (const auto &V : CI.Args)
              EXPECT_NE(V.Kind, MedVar::Unspecified) << Text.str();
          }
        }
        if (Matched) {
          EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
          if (Gap) {
            EXPECT_EQ(F.Params.size(), 11u);
            // The user edge still points at the original frame; the
            // gap edge has copies. Both IP and CS need initialized homes.
            for (int64_t Offset : {0, 8})
              EXPECT_TRUE(llvm::any_of(F.MutableStackParamHomes, [=](auto H) {
                return H.second == Offset;
              })) << Text.str();
          } else {
            EXPECT_FALSE(Text.contains("var_0")) << Text.str();
          }
          EXPECT_FALSE(Text.contains("return_address")) << Text.str();
          EXPECT_TRUE(Text.contains("arg7")) << Text.str();
        }
        EXPECT_TRUE(Text.contains("__builtin_trap")) << Text.str();
      });
    };
    Check(I, true);
    // The user path jumps directly to error_entry. Kernel INT3 pushes
    // the six words in reverse order to open a gap on the same stack.
    if (!HasCode) {
      auto Gap = I;
      std::vector<uint8_t> Prefix = {0xf6, 0x44, 0x24, 16, 3, 0x75, 24};
      for (unsigned J = 0; J < 6; ++J)
        Prefix.insert(Prefix.end(), {0xff, 0x74, 0x24, 40});
      auto &Segment = Gap.Segments.front();
      Segment.Data.insert(Segment.Data.begin() + 3, Prefix.begin(),
                          Prefix.end());
      Segment.Size = Segment.FileSz = Segment.Data.size();
      Gap.Symbols.front().Size += Prefix.size();
      Gap.Symbols.back().Addr += Prefix.size();
      Check(Gap, true, true);
      checkKernelProjection(
          Gap,
          [](const MedFunc &F, llvm::StringRef C) {
            EXPECT_EQ(F.Params.size(), 11u) << C.str();
            EXPECT_FALSE(C.contains("no recovered")) << C.str();
            EXPECT_TRUE(C.contains("arg8) {")) << C.str();
          },
          Gap.Symbols.back().Addr);
      Segment.Data[3 + Prefix.size() - 1] = 32;
      Check(Gap, false);
    }
    // A split IST entry has a distinct kernel arm. Its exit jump
    // must reach paranoid_exit, not merely the end of the CS guard.
    for (bool Match : {true, false}) {
      auto Split = I;
      auto &S = Split.Segments.front();
      const unsigned At = HasCode ? 1 : 3;
      std::vector<uint8_t> Prefix = {0xf6, 0x44, 0x24, 16, 3, 0x75, 0};
      auto Transfer = [&](uint8_t Opcode, unsigned Target) {
        Prefix.insert(Prefix.end(), {Opcode, 0, 0, 0, 0});
        llvm::support::endian::write32le(Prefix.data() + Prefix.size() - 4,
                                         Target - At - Prefix.size());
      };
      const auto Helpers = S.Data.size() + 7 + (HasCode ? 43 : 18);
      Transfer(0xe8, Helpers);
      Prefix.insert(Prefix.end(), {0x48, 0x89, 0xe7});
      if (HasCode) {
        Transfer(0xe8, Helpers + 1);
        Prefix.insert(Prefix.end(), {0x48, 0x89, 0xc4, 0x48, 0x8b, 0x74, 0x24,
                                     120,  0x48, 0xc7, 0x44, 0x24, 120,  0xff,
                                     0xff, 0xff, 0xff, 0x48, 0x89, 0xe7});
      }
      Transfer(0xe8, Helpers + 2);
      Transfer(0xe9, Helpers + (Match ? 3 : 2));
      Prefix[6] = Prefix.size() - 7;
      S.Data.insert(S.Data.begin() + At, Prefix.begin(), Prefix.end());
      ASSERT_EQ(S.Data.size(), Helpers);
      S.Data.insert(S.Data.end(), {0xc3, 0xc3, 0xc3, 0xc3});
      S.Size = S.FileSz = S.Data.size();
      Split.Symbols.front().Size += Prefix.size();
      Split.Symbols.back().Addr += Prefix.size();
      unsigned Index = 0;
      for (const auto *Name :
           {"paranoid_entry", "vc_switch_off_ist", "handler", "paranoid_exit"})
        Split.addSymbol(Name, Entry + Helpers + Index++, 1, true).Origin =
            NameOrigin::Stated;
      auto Calls = x86LinuxCalls(Split);
      ASSERT_TRUE(Calls);
      EXPECT_EQ(Calls->ExceptionFrames.contains(Entry), Match);
    }
    // Xen: pop rcx; pop r11; jmp asm_vector. The restored RCX is
    // incoming word zero and the hardware frame starts two words later.
    auto Xen = I;
    auto &Text = Xen.Segments.front();
    Text.Data.insert(Text.Data.begin(), {0x59, 0x41, 0x5b, 0xe9, 0, 0, 0, 0});
    Text.Size = Text.FileSz = Text.Data.size();
    for (auto &S : Xen.Symbols)
      S.Addr += 8;
    Xen.addSymbol("xen_asm_vector", Entry, 8, true).Origin = NameOrigin::Stated;
    auto CheckFrame = [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
      EXPECT_FALSE(C.contains("return_address")) << C.str();
      EXPECT_EQ(F.Params.size(), HasCode ? 11u : 10u) << C.str();
      EXPECT_TRUE(C.contains("arg9")) << C.str();
      EXPECT_EQ(C.contains("arg10"), HasCode) << C.str();
    };
    checkKernelProjection(Xen, CheckFrame, Entry + 8);
    if (HasCode) {
      auto IRQ = Xen;
      auto &Bytes = IRQ.Segments.front().Data;
      // push -12; jmp asm_vector; int3 (alignment, not executed).
      constexpr uint8_t Stub[] = {0x6a, 0xf4, 0xe9, 1, 0, 0, 0, 0xcc};
      std::copy(std::begin(Stub), std::end(Stub), Bytes.begin());
      for (auto &S : IRQ.Symbols)
        if (S.Addr == Entry)
          S.Name = "irq_entries_start";
      checkKernelProjection(
          IRQ,
          [&](const MedFunc &F, llvm::StringRef C) {
            EXPECT_FALSE(C.contains("no recovered")) << C.str();
            EXPECT_FALSE(C.contains("return_address")) << C.str();
            EXPECT_EQ(F.Params.size(), 8u) << C.str();
            EXPECT_TRUE(C.contains("arg7")) << C.str();
          },
          Entry + 8);
    }
    // An unselected assembly label can stay in the same function. The
    // verified helper must see the same interrupted words on this path.
    auto Joined = Xen;
    Joined.Symbols.front().IsFunc = false;
    checkKernelProjection(Joined, [&](const MedFunc &F, llvm::StringRef C) {
      CheckFrame(F, C);
      EXPECT_TRUE(C.contains("error_entry(")) << C.str();
      EXPECT_TRUE(C.contains("__builtin_trap")) << C.str();
    });
    auto Other = I;
    Other.Segments.front().Data[Start + 5] = 16; // unrelated save area
    Check(Other, false);
    I.Segments.front().Data[Start - 6] = 0xc3; // mov rbx,rax, not rsp
    Check(I, false);
  }
}

TEST(X86LinuxKernelSource, SharedPreemptRestoreIsNotATailCall) {
  // The restore is a separate symbol. The thunk jumps over a gap to it;
  // it does not pass the saved GPRs as arguments. Its last JMP reaches RET.
  for (bool Match : {true, false}) {
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x55, 0x48, 0x89, 0xe5, 0x57, 0x56, 0x52, 0x51, 0x50, 0x41,
                    0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0xe8, 23,   0,
                    0,    0,    0xeb, 1,    0xcc, 0x41, 0x5b, 0x41, 0x5a, 0x41,
                    0x59, 0x41, 0x58, 0x58, 0x59, 0x5a, 0x5e, 0x5f, 0x5d, 0xe9,
                    0,    0,    0,    0,    0xc3, 0xc3});
    I.Symbols.front().Name = "preempt_schedule_thunk";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 24;
    I.addSymbol("restore", Entry + 25, 19, true).Origin = NameOrigin::Stated;
    I.addSymbol("preempt_schedule", Entry + 45, 1, true).Origin =
        NameOrigin::Stated;
    if (!Match)
      I.Segments.front().Data[33] = 0x59; // pop RCX instead of RAX
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(C.contains("no_caller_saved_registers"), Match) << C.str();
      EXPECT_EQ(C.contains("disable_tail_calls"), Match) << C.str();
      bool HasRestore = false;
      for (const auto &B : F.Blocks)
        HasRestore |= B.StartAddr == Entry + 25;
      EXPECT_EQ(HasRestore, Match);
      if (!Match)
        return;
      EXPECT_TRUE(F.Params.empty()) << C.str();
      EXPECT_TRUE(F.ReturnsNoValue) << C.str();
      // HighC can drop the CallInfo for a void call. Check the emitted
      // statement, not how many unused return records survive.
      EXPECT_TRUE(C.contains("    preempt_schedule();")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
      EXPECT_FALSE(C.contains("restore(")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386PreemptThunkRestoresEvenTheAccumulator) {
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x50, 0x51, 0x52, 0xe8, 4, 0, 0, 0, 0x5a, 0x59, 0x58, 0xc3, 0xc3});
  I.Symbols.front().IsFunc = false;
  I.Symbols.front().Name = "preempt_schedule_notrace_thunk";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = 12;
  I.addSymbol("preempt_schedule_notrace", Entry + 12, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_TRUE(F.Params.empty()) << C.str();
    EXPECT_TRUE(F.ReturnsNoValue) << C.str();
    EXPECT_TRUE(C.contains("no_caller_saved_registers, disable_tail_calls"))
        << C.str();
    EXPECT_TRUE(C.contains("    preempt_schedule_notrace();")) << C.str();
  });
  I.Segments.front().Data[9] = 0x5a;
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
    EXPECT_FALSE(C.contains("no_caller_saved_registers")) << C.str();
  });
}

TEST(X86LinuxKernelSource, ForwardedRegparmPrefixPrecedesPushedArguments) {
  // Leave EDX and ECX untouched. The pushed words are not the whole call.
  for (auto Name : {"genlmsg_put", "__nlmsg_put", "access_remote_vm"}) {
    SCOPED_TRACE(Name);
    const bool Five = llvm::StringRef(Name) == "access_remote_vm";
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55, 0x89, 0xe5, 0x8b, 0x45, 12,   0x6a, 1,    0x6a,
                    2,    0x6a, 3,    0xe8, 5,    0,    0,    0,    0x83,
                    0xc4, 12,   0x5d, 0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
    if (Five) {
      I.Segments.front().Data[10] = 0x66;
      I.Segments.front().Data[11] = 0x90;
      I.Segments.front().Data[19] = 8;
    }
    I.Symbols.front().Size = 22;
    I.addSymbol(Name, Entry + 22, 5, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_EQ(CI.Args.size(), Five ? 5u : 6u) << C.str();
      const auto &Call = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      ASSERT_TRUE(Call.IntegerCallSignature);
      const auto &Params = Call.IntegerCallSignature->Parameters;
      ASSERT_EQ(Params.size(), CI.Args.size());
      EXPECT_EQ(Params[1].Register, x86reg::RDX);
      EXPECT_EQ(Params[2].Register, x86reg::RCX);
      for (size_t J = 3; J < Params.size(); ++J) {
        EXPECT_EQ(Params[J].Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Params[J].StackOffset, int64_t(4 * (J - 2)));
      }
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, BitmapRetryKeepsTheEntryStartAndTheStackSuffix) {
  // Only the backedge writes ECX. The first call receives entry ECX.
  // The three later stack loads must not slide into that register.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xe5, 0x53, 0x56, 0x89, 0xc3, 0x89, 0xd6,
                  0xeb, 3,    0x8d, 0x48, 1,    0x89, 0xf2, 0x89, 0xd8,
                  0xe8, 17,   0,    0,    0,    0x39, 0xf0, 0x72, 0xf0,
                  0x03, 0x45, 8,    0x03, 0x45, 12,   0x03, 0x45, 16,
                  0x5e, 0x5b, 0x5d, 0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  I.Symbols.front().Name = "bitmap_find_next_zero_area_off";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = 40;
  I.addSymbol("_find_next_zero_bit", Entry + 40, 5, true).Origin =
      NameOrigin::Stated;
  for (va_t Also : {InvalidVA, Entry + 40})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.Params.size(), 6u) << C.str();
          EXPECT_EQ(F.Params[2].RegOff, x86reg::RCX);
          ASSERT_EQ(F.CallInfos.size(), 1u);
          EXPECT_EQ(F.CallInfos.front().Args.size(), 3u);
          EXPECT_FALSE(C.contains("no recovered")) << C.str();
        },
        Also);
}

TEST(X86LinuxKernelSource, StaticPreemptThunkMustRestoreCallerRegisters) {
  for (bool Match : {false, true}) {
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0xe8, 3,    0,    0,    0,    0x89, 0xf8, 0xc3, 0xe9, 3,
                    0,    0,    0,    0x0f, 0xb9, 0xcc, 0x55, 0x48, 0x89, 0xe5,
                    0x57, 0x56, 0x52, 0x51, 0x50, 0x41, 0x50, 0x41, 0x51, 0x41,
                    0x52, 0x41, 0x53, 0xe8, 17,   0,    0,    0,    0xeb, 0,
                    0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x58, 0x59,
                    0x5a, 0x5e, 0x5f, 0x5d, 0xc3, 0xc3});
    if (!Match)
      I.Segments[0].Data[39] = 1; // skip a byte of the shared epilogue
    I.Symbols.front().Size = 8;
    I.addSymbol("__SCT__preempt_schedule_notrace", Entry + 8, 8, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("preempt_schedule_notrace", Entry + 55, 1, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Addr == Entry) {
            Found = true;
            EXPECT_EQ(Op.CallPreservedGPRs == 0xffffu, Match);
            if (Match) {
              EXPECT_EQ(Op.NumInputs, 1);
              EXPECT_EQ(Op.Output.Size, 0);
              EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
            }
          }
      EXPECT_TRUE(Found);
      if (Match)
        EXPECT_EQ(F.Params.size(), 1u) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, ConditionalColdBranchRetainsTheParentFrame) {
  for (Arch A : {Arch::X64, Arch::X86})
    for (bool Match : {false, true}) {
      // test edi,edi; jz foo.cold; ret; foo.cold: WARN; mfence; ret
      auto I = linkedSiteImage(
          A, {0x85, 0xff, 0x74, 1, 0xc3, 0x0f, 0x0b, 0x0f, 0xae, 0xf0, 0xc3},
          "__bug_table", 12);
      I.Symbols.front().Name = "foo";
      I.Symbols.front().Size = 5;
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.addSymbol(Match ? "foo.cold" : "bar.cold", Entry + 5, 6, true).Origin =
          NameOrigin::Stated;
      bugRecord(I, 0, Entry + 5, true, 1);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), Match ? 1u : 0u)
            << Text.str();
        EXPECT_EQ(Text.contains("__bug_table"), Match);
        if (Match) {
          EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
          EXPECT_TRUE(Text.contains("mfence") ||
                      Text.contains("__atomic_thread_fence"));
        }
      });
    }
}

TEST(X86LinuxKernelSource, PerCpuCursorThroughLoopPhiIsAnOffset) {
  for (const bool Wide : {true, false})
    for (const bool Constant : {true, false})
      for (const bool Flat : {false, true}) {
        SCOPED_TRACE(Wide);
        SCOPED_TRACE(Constant);
        SCOPED_TRACE(Flat);
        // LEA feeds a loop-carried cursor. Only an exclusively segmented
        // cursor can use a raw displacement. A second, flat store through
        // the same PHI must retain the image address.
        std::vector<uint8_t> B;
        if (Constant)
          B.insert(B.end(), {0xb8, 3, 0, 0, 0});
        else if (Wide)
          B.insert(B.end(), {0x89, 0xf8});
        B.insert(B.end(), {0xb9, 2, 0, 0, 0});
        if (Wide)
          B.push_back(0x48);
        B.insert(B.end(), {0x8d, 0x14, 0x85, 0, 0, 0, 0});
        llvm::support::endian::write32le(B.data() + B.size() - 4, SiteTable);
        const auto Loop = B.size();
        if (Flat)
          B.insert(B.end(), {0x89, 0x02});
        B.insert(B.end(), {uint8_t(Wide ? 0x65 : 0x64), 0x89, 0x02});
        if (Wide)
          B.push_back(0x48);
        B.insert(B.end(), {0x83, 0xea, 4, 0xff, 0xc9, 0x75, 0});
        B.back() = uint8_t(Loop - B.size());
        B.insert(B.end(), {0x31, 0xc0, 0xc3});
        auto I = linkedSiteImage(Wide ? Arch::X64 : Arch::X86, std::move(B),
                                 ".data..percpu", 64);
        I.LoadsAtLinkAddress = true;
        I.addSymbol("cpu_words", SiteTable, 64, false).Origin =
            NameOrigin::Stated;
        auto Check = [&](const MedFunc &F) {
          bool Seen = false;
          auto Inspect = [&](const MedVar &V) {
            if (!V.isConst() || V.ConstVal != SiteTable + (Constant ? 12 : 0))
              return;
            EXPECT_EQ(V.Provenance, Flat
                                        ? ConstantAddressProvenance::DataAddress
                                        : ConstantAddressProvenance::Scalar);
            Seen = true;
          };
          for (const auto &Block : F.Blocks) {
            for (const auto &Phi : Block.Phis)
              for (const auto &[Pred, V] : Phi.Args)
                Inspect(V);
            for (const auto &Op : Block.Ops)
              if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2)
                Inspect(Op.Inputs[1]);
          }
          EXPECT_TRUE(Seen);
        };
        if (Flat) {
          // This mixed-address PHI must not be authorized for raw LLVM
          // emission. Check the shared representation before that refusal.
          llvm::LLVMContext Ctx;
          PipelineOptions O;
          O.EmitDumpOutput = false;
          O.SourceProjection = true;
          O.OnlyFunctionEntries.insert(I.Entry);
          auto R = Pipeline().run(I, Ctx, O);
          ASSERT_TRUE(R.Success) << R.Error;
          ASSERT_EQ(R.MedFuncs.size(), 1u);
          Check(R.MedFuncs.front());
          continue;
        }
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
          Check(F);
          EXPECT_TRUE(C.contains(Wide ? "gs" : "fs")) << C.str();
          EXPECT_FALSE(C.contains("&cpu_words")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        });
      }
}

TEST(X86LinuxKernelSource, RetpolineTailPreservesCallerContinuation) {
  for (auto A : {Arch::X64, Arch::X86})
    for (const bool ViaThunk : {false, true})
      for (const bool Overwrite : {true, false}) {
        SCOPED_TRACE(A == Arch::X64 ? "amd64" : "i386");
        SCOPED_TRACE(ViaThunk);
        SCOPED_TRACE(Overwrite);
        // Call a wrapper that tail-jumps to a dispatch stub. The local
        // call only comes back into the pause loop if its PC is intact.
        std::vector<uint8_t> Code = {
            0xe8, 6,    0,    0,    0,    0xb8, 42,   0,    0,   0,
            0xc3, 0xe9, 1,    0,    0,    0,    0xcc, 0xe8, 7,   0,
            0,    0,    0xf3, 0x90, 0x0f, 0xae, 0xe8, 0xeb, 0xf9};
        if (Overwrite) {
          if (A == Arch::X64)
            Code.push_back(0x4c); // mov [rsp],r8
          Code.insert(Code.end(), {0x89, 4, 0x24});
        } else
          Code.push_back(0x90);
        if (ViaThunk)
          Code.insert(Code.end(), {0xe9, 1, 0, 0, 0, 0xcc});
        Code.push_back(0xc3);
        // A register label in the linked array may have no STT_FUNC
        // extent. The wrapper's preceding call is not part of the thunk.
        const bool Unsized = ViaThunk && Overwrite;
        if (Unsized) {
          Code.insert(Code.begin() + 11, {0xe8, 0, 0, 0, 0});
          llvm::support::endian::write32le(Code.data() + 12, Code.size() - 17);
        }
        const auto End = Code.size();
        auto I = image(A, BinaryFormat::ELF, std::move(Code));
        I.Symbols.front().Size = 11;
        I.addSymbol("wrapper", Entry + 11, Unsized ? 10 : 5, true);
        if (Unsized) {
          I.addSymbol("dispatch", Entry + 22, 0, false);
          I.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
        } else
          I.addSymbol("dispatch", Entry + 17, End - 17 - (ViaThunk ? 2 : 0),
                      true);
        if (ViaThunk)
          I.addSymbol("plain_return", Entry + End - 1, 1, true);
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_NE(F.ReturnsNoValue, Overwrite) << C.str();
          EXPECT_NE(C.contains_insensitive("noreturn") ||
                        C.contains("__builtin_unreachable"),
                    Overwrite)
              << C.str();
          EXPECT_EQ(C.contains_insensitive("0x2a") || C.contains("42"),
                    Overwrite)
              << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        });
      }
}

TEST(X86LinuxKernelSource, I386SchedulerBalanceDetachesTheLoadedNode) {
  for (bool Clear : {false, true}) {
    SCOPED_TRACE(Clear);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x89, 0xf0,    // eax = current
                    0x8b, 0x56, 4, // edx = current->func
                    0x8b, 0x36,    // esi = current->next
                    0xc7, 0, uint8_t(!Clear), 0, 0, 0, 0x89, 0xd8, // eax = rq
                    0xff, 0xd2, 0xc3});
    I.Symbols.front().Name = "rt_mutex_setprio";
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Clear) << C.str();
      if (Clear) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_FALSE(Op.Output.Size);
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386SchedulerRequiresMatchingLinkedMethods) {
  // The class layout varies with the configuration. Neither the
  // caller nor a field displacement alone determines the callback.
  for (bool Agree : {false, true}) {
    SCOPED_TRACE(Agree);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x8b, 0x78, 0x0c,       // edi = [eax+12]
                    0x89, 0xf2, 0x89, 0xd8, // edx = esi; eax = ebx
                    0xff, 0xd7, 0xc3, 0xc3, 0xc3, 0xc3});
    I.Symbols.front().Size = 10;
    I.Symbols.front().Name = "rt_mutex_setprio";
    I.Symbols.front().Origin = NameOrigin::Stated;
    Segment Classes;
    Classes.VA = Entry + 0x400;
    Classes.Flags = SegmentFlags::Readable;
    Classes.Size = Classes.FileSz = 48;
    Classes.Data.resize(Classes.Size);
    unsigned N = 0;
    for (std::string Name : {"fair", "rt", "dl"}) {
      auto Address = Entry + 10 + N;
      I.addSymbol(Name + "_sched_class", Classes.VA + N * 16, 16, false)
          .Origin = NameOrigin::Stated;
      I.addSymbol((!Agree && N == 2 ? "switched_to_" : "put_prev_task_") + Name,
                  Address, 1, true)
          .Origin = NameOrigin::Stated;
      llvm::support::endian::write32le(Classes.Data.data() + 16 * N + 12,
                                       Address);
      ++N;
    }
    I.Segments.push_back(std::move(Classes));
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Agree) << C.str();
      if (Agree) {
        EXPECT_EQ(CI.Args.size(), 2u);
        EXPECT_FALSE(Op.Output.Size);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LockArgumentMustAgreeAcrossTheJoin) {
  for (bool Same : {true, false}) {
    SCOPED_TRACE(Same);
    std::vector<uint8_t> Code = {
        0x85, 0xc0, 0x74, 7,                // test eax, eax; jz second
        0xb8, 0,    0,    0,    0, 0xeb, 5, // mov eax, lock; jmp join
        0xb8, 0,    0,    0,    0,          // second: mov eax, lock or other
        0xe8, 3,    0,    0,    0,          // join: call up_read
        0x31, 0xc0, 0xc3, 0xff, 0, 0xc3};
    llvm::support::endian::write32le(Code.data() + 5, SiteTable);
    llvm::support::endian::write32le(Code.data() + 12,
                                     Same ? SiteTable : SiteData);
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".data.lock", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = 24;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("up_read", Entry + 24, 3, true).Origin = NameOrigin::Stated;
    I.addSymbol("key", SiteTable, 0, false).Origin = NameOrigin::Stated;
    I.addSymbol("guard", SiteTable, 8, false).Origin = NameOrigin::Stated;
    I.addSymbol("other", SiteData, 8, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_EQ(CI.Args.size(), 1u);
      const auto &Arg = CI.Args.front();
      EXPECT_EQ(Arg.isConst(), Same) << C.str();
      if (Same && Arg.isConst()) {
        EXPECT_EQ(Arg.ConstVal, SiteTable);
        EXPECT_EQ(Arg.Provenance, ConstantAddressProvenance::DataAddress)
            << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, PathComparisonUsesOnlyTheTwoStringOperands) {
  for (auto A : {Arch::X86, Arch::X64}) {
    auto I = image(A, BinaryFormat::ELF, {0x31, 0xc0, 0xc3, 0x31, 0xc0, 0xc3});
    I.Symbols.front().Name = "strncmp";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 3;
    I.addSymbol("strcmp", Entry + 3, 3, true).Origin = NameOrigin::Stated;
    I.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
    for (unsigned Index : {0u, 1u, 2u}) {
      EXPECT_EQ(isX86LinuxPathArgument(I, Entry, 3, Index), Index < 2);
      EXPECT_EQ(isX86LinuxPathArgument(I, Entry + 3, 2, Index), Index < 2);
      EXPECT_FALSE(isX86LinuxPathArgument(I, Entry, 2, Index));
      EXPECT_FALSE(isX86LinuxPathArgument(I, Entry + 3, 3, Index));
    }
    I.Symbols.front().IsBoundaryGuess = true;
    EXPECT_FALSE(isX86LinuxPathArgument(I, Entry, 3, 1));
  }
}

TEST(X86LinuxKernelSource, LockArgumentRequiresTheStatedPointer) {
  enum Case {
    Spin,
    LockIrq,
    UnlockIrq,
    Semaphore,
    Mutex,
    Unlock,
    Member,
    Short,
    OnePast,
    CrossSection,
    OtherCallee,
    Guessed
  };
  for (auto A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    for (auto K : {Spin, LockIrq, UnlockIrq, Semaphore, Mutex, Unlock, Member,
                   Short, OnePast, CrossSection, OtherCallee, Guessed}) {
      SCOPED_TRACE(K);
      const bool Exact = K == Spin || K == LockIrq || K == UnlockIrq ||
                         K == Semaphore || K == Mutex || K == Unlock ||
                         K == OtherCallee || K == Guessed;
      const bool Relocated = K == Spin || K == LockIrq || K == UnlockIrq ||
                             K == Semaphore || K == Mutex || K == Unlock ||
                             K == Member;
      const va_t Address = SiteTable + (Exact ? 0 : 4);
      const bool Wide = A == Arch::X64;
      std::vector<uint8_t> Code;
      if (Wide)
        Code = {0x48, 0xc7, 0xc7}; // mov rdi, lock
      else
        Code = {0xb8}; // mov eax, lock
      const auto Off = Code.size();
      Code.resize(Off + 4);
      llvm::support::endian::write32le(Code.data() + Off, Address);
      Code.insert(Code.end(),
                  {0xe8, uint8_t(16 - Off - 9), 0, 0, 0, 0x31, 0xc0, 0xc3});
      const auto Size = Code.size();
      Code.resize(16, 0x90);
      Code.insert(Code.end(),
                  {0xff, uint8_t(Wide ? 7 : 0), 0xc3}); // incl (*lock)
      auto I = linkedSiteImage(A, std::move(Code), ".data.lock", 8);
      I.LoadsAtLinkAddress = true;
      I.Symbols.front().Size = Size;
      I.Symbols.front().Origin = NameOrigin::Stated;
      const char *Name = K == LockIrq       ? "_raw_spin_lock_irq"
                         : K == UnlockIrq   ? "_raw_spin_unlock_irq"
                         : K == Semaphore   ? "down_read"
                         : K == Mutex       ? "mutex_lock"
                         : K == Unlock      ? "mutex_unlock"
                         : K == OtherCallee ? "take_value"
                                            : "_raw_spin_lock";
      I.addSymbol(Name, Entry + 16, 3, true).Origin = NameOrigin::Stated;
      // The pointer must cover the complete lock word inside its owner.
      // A section or a zero-sized lockdep key alone proves no extent.
      if (!Exact)
        I.addSymbol("key", SiteTable, 0, false).Origin = NameOrigin::Stated;
      const unsigned Bytes = K == Short          ? 7
                             : K == OnePast      ? 4
                             : K == CrossSection ? 12
                                                 : 8;
      auto &Lock = I.addSymbol("guard", SiteTable, Bytes, false);
      Lock.Origin = NameOrigin::Stated;
      Lock.IsBoundaryGuess = K == Guessed;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        // HighC can consume the final call record when lowering a
        // direct call. Check the emitted argument in that case.
        if (F.CallInfos.empty()) {
          if (Exact) {
            EXPECT_TRUE(
                Text.contains(std::string(Name) + "((uintptr_t)&guard)"))
                << Text.str();
          } else {
            // Either alias may name the same storage. Neither a label
            // alone nor an incomplete extent may authorize the addend.
            EXPECT_EQ(Text.contains("&guard[4]") || Text.contains("&key[4]"),
                      K == Member)
                << Text.str();
            if (K == Member)
              EXPECT_TRUE(Text.contains("0x2000 .. 0x2008")) << Text.str();
          }
          return;
        }
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &CI = F.CallInfos.front();
        ASSERT_EQ(CI.Args.size(), 1u) << Text.str();
        if (Relocated)
          EXPECT_FALSE(Text.contains(std::string(Name) +
                                     (Exact ? "(0x2000)" : "(0x2004)")))
              << Text.str();
        EXPECT_EQ(CI.Args[0].Provenance ==
                      ConstantAddressProvenance::DataAddress,
                  Relocated)
            << Text.str();
      });
    }
  }
}

TEST(X86LinuxKernelSource, LockArgumentKeepsSequenceWordRecheck) {
  for (auto A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    const bool Wide = A == Arch::X64;
    // mov eax, [counter]; cmp eax, [counter]; je done
    std::vector<uint8_t> Code = {
        0x8b, 0x04, 0x25, 0, 0, 0, 0,    0x3b,
        0x04, 0x25, 0,    0, 0, 0, 0x74, uint8_t(Wide ? 12 : 10)};
    llvm::support::endian::write32le(Code.data() + 3, SiteTable);
    llvm::support::endian::write32le(Code.data() + 10, SiteTable);
    if (Wide)
      Code.insert(Code.end(), {0x48, 0xc7, 0xc7}); // mov rdi, &guard.lock
    else
      Code.push_back(0xb8); // mov eax, &guard.lock
    const auto Off = Code.size();
    Code.resize(Off + 4);
    llvm::support::endian::write32le(Code.data() + Off, SiteTable + 4);
    Code.insert(Code.end(), {0xe8, 3, 0, 0, 0, 0x31, 0xc0, 0xc3});
    const auto Size = Code.size();
    Code.insert(Code.end(), {0xff, uint8_t(Wide ? 7 : 0), 0xc3});
    auto I = linkedSiteImage(A, std::move(Code), ".data.lock", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = Size;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("_raw_spin_lock", Entry + Size, 3, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("guard", SiteTable, 8, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      unsigned Observed = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.SourceObserved)
            ++Observed;
      EXPECT_EQ(Observed, 2u) << Text.str();
      EXPECT_EQ(Text.count("const volatile "), 2u) << Text.str();
      // Sharing the sequence word with the lock must not reduce the
      // alignment of the volatile word to that of a byte array.
      if (Text.contains("unsigned char guard["))
        EXPECT_TRUE(Text.contains("_Alignas(4) unsigned char guard[8]"))
            << Text.str();
      EXPECT_FALSE(Text.contains("image_byte")) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386GuardedGlobalCallbackTakesTheLiveNetwork) {
  enum Case { Match, OtherSlot, WrongSize, Overwrite };
  for (auto K : {Match, OtherSlot, WrongSize, Overwrite}) {
    SCOPED_TRACE(K);
    // The mutable function pointer is tested in the predecessor. EAX
    // receives the network *after* the branch, not the tested pointer.
    std::vector<uint8_t> Code = {0x53, 0x89, 0xc3, // push ebx; mov ebx,eax
                                 0x8b, 0x15, 0,    0, 0, 0, // mov edx,[slot]
                                 0x85, 0xd2,                // test edx,edx
                                 0x74, 0,                   // je done
                                 0x89, 0xd8};               // mov eax,ebx
    if (K == Overwrite)
      Code.insert(Code.end(), {0x89, 0xca});           // mov edx,ecx
    Code.insert(Code.end(), {0xff, 0xd2, 0x5b, 0xc3}); // call edx; pop ebx; ret
    Code[12] = uint8_t(Code.size() - 15);
    llvm::support::endian::write32le(Code.data() + 5,
                                     K == OtherSlot ? SiteData : SiteTable);
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".bss", 8);
    I.LoadsAtLinkAddress = true;
    I.addSymbol("__fib6_flush_trees", SiteTable, K == WrongSize ? 8 : 4, false)
        .Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), K == Match) << Text.str();
      if (K == Match) {
        EXPECT_TRUE(CI.IsIndirect);
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_FALSE(Op.Output.Size);
        EXPECT_TRUE(Text.contains("void (*)(")) << Text.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386PadataForwardsTheReloadedReceiver) {
  enum Case { Reload, Memory, OtherBase, Replaced, OtherOwner };
  for (auto K : {Reload, Memory, OtherBase, Replaced, OtherOwner}) {
    SCOPED_TRACE(K);
    std::vector<uint8_t> Code = {0x55, 0x89, 0xe5,  // push ebp; mov ebp,esp
                                 0x52,              // save the second parameter
                                 0x8b, 0x45, 0xfc}; // eax = [ebp-4]
    if (K == Memory)
      Code.insert(Code.end(), {0xff, 0x50, 0x2c}); // call [eax+44]
    else {
      Code.insert(Code.end(),
                  {0x8b, uint8_t(K == OtherBase ? 0x51 : 0x50), 0x2c});
      if (K == Replaced)
        Code.insert(Code.end(), {0x89, 0xc8}); // replace eax after the load
      Code.insert(Code.end(), {0xff, 0xd2});   // call edx
    }
    Code.insert(Code.end(), {0xc9, 0xc3}); // leave; ret
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name =
        K == OtherOwner ? "other_work" : "padata_do_parallel";
    I.Symbols.front().Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), (K == Reload || K == Memory))
          << C.str();
      if ((K == Reload || K == Memory)) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_FALSE(Op.Output.Size);
        EXPECT_TRUE(C.contains("void (*)(")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386IRQMethodDoesNotRequireARetpolineOrAPIC) {
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x8b, 0x50, 0x30, 0x8b, 0x52, 0x20, // chip and method
                  0x8d, 0x40, 0x18, 0xff, 0xd2, 0xc3});
  I.Symbols.front().Name = "handle_level_irq";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
    ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
    EXPECT_EQ(CI.Args.size(), 1u);
    EXPECT_FALSE(Op.Output.Size);
    EXPECT_TRUE(C.contains("void (*)(")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386IRQMethodsTakeThePreparedDescriptorWord) {
  // A method loaded before a lock and one reloaded afterwards need
  // the same ABI. The saved receiver is a spill, not a stack argument.
  for (unsigned Kind : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Kind);
    const bool Saved = Kind == 1;
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5, 0x53,
                              0x83, 0xec, 4,     // frame, save ebx
                              0x89, 0xc3,        // ebx = desc
                              0x8b, 0x50, 0x40}; // edx = [eax+64]
    if (Kind != 2)
      Code.insert(Code.end(), {0x8b, 0x52, 0x18}); // method, not a single load
    Code.insert(Code.end(), {0x8d, 0x43, 0x28});   // lea eax,[ebx+40]
    if (Saved)
      Code.insert(Code.end(), {0x89, 0x45, 0xf8});
    const auto Call = Code.size();
    Code.insert(Code.end(), {0xe8, 0, 0, 0, 0});
    if (Saved)
      Code.insert(Code.end(),
                  {0x8b, 0x53, 0x40, 0x8b, 0x52, 0x20, // reload method
                   0x85, 0xd2, 0x74, 8,                // skip null
                   0x8b, 0x45, 0xf8, 0xe8, 7, 0, 0, 0});
    Code.insert(Code.end(), {0x31, 0xc0, 0x8b, 0x5d, 0xfc, 0xc9, 0xc3});
    const auto Stub = Code.size();
    Code[Call + 1] = Stub - Call - 5;
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x14, 0x24, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.Symbols.front().Origin = NameOrigin::Stated;
    if (Kind != 3)
      I.Symbols.front().Name =
          Saved ? "handle_fasteoi_irq" : "handle_level_irq";
    I.addSymbol("dispatch", Entry + Stub, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), Saved ? 2u : 1u) << C.str();
      for (const auto &CI : F.CallInfos) {
        ASSERT_TRUE(CI.IsIndirect);
        const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
        EXPECT_EQ(bool(Op.IntegerCallSignature), Kind < 2) << C.str();
        if (Kind >= 2)
          continue;
        ASSERT_EQ(CI.Args.size(), 1u) << C.str();
        EXPECT_EQ(CI.IntegerRegisterArgCount, 1);
        EXPECT_FALSE(Op.Output.Size);
        EXPECT_FALSE(C.contains("(*)()")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, RetpolineFrameOutputUsesTheRegparmPrefix) {
  // Pass an initialized local to a callback. The dispatch register is
  // outside the argument prefix. A literal in its place proves nothing.
  for (unsigned Words : {2u, 3u, 5u, 0u}) {
    SCOPED_TRACE(Words);
    const bool Two = Words == 2;
    std::vector<uint8_t> Code{
        0x55, 0x89,
        0xe5, 0x57,
        0x83, 0xec,
        4,                                // frame, save EDI
        0x89, uint8_t(Two ? 0xc1 : 0xc7), // callback = EAX
        0xc7, 0x45,
        0xf8, 0,
        0,    0,
        0}; // local = 0
    if (Words == 5)
      Code.insert(Code.end(), {0x6a, 5});
    if (Words)
      Code.insert(Code.end(), {0x8d, uint8_t(Two ? 0x55 : 0x4d), 0xf8});
    else
      Code.insert(Code.end(), {0xb9, 3, 0, 0, 0});
    if (!Two)
      Code.insert(Code.end(), {0xba, 2, 0, 0, 0});
    Code.insert(Code.end(), {0xb8, 1, 0, 0, 0});
    if (Words == 5)
      Code.insert(Code.end(), {0x6a, 4});
    Code.insert(Code.end(), {0xe8, 8, 0, 0, 0, 0x8b, 0x45, 0xf8, 0x8b, 0x7d,
                             0xfc, 0xc9, 0xc3});
    const auto Stub = Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc, 0x89,
                             uint8_t(Two ? 0x0c : 0x3c), 0x24, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.addSymbol("dispatch", Entry + Stub, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      EXPECT_EQ(CI.IntegerRegisterArgCount, int(std::min(Words, 3u)))
          << C.str();
      if (Words) {
        EXPECT_EQ(CI.Args.size(), Words) << C.str();
        EXPECT_FALSE(C.contains("(*)()")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386ModuleQueryKeepsArgumentsWithoutTheWrapper) {
  // The selected caller sets all three words. A two-argument descriptor
  // query does not consume ECX; a page query forwards it to the socket.
  for (bool Info : {false, true}) {
    SCOPED_TRACE(Info);
    auto I =
        image(Arch::X86, BinaryFormat::ELF,
              {0xb8, 7,    0,    0,    0,    0xba, 11,   0,    0,    0,
               0xb9, 13,   0,    0,    0,    0xe8, 1,    0,    0,    0,
               0xc3,                                     // call wrapper; ret
               0x53, 0x8b, 0x58, 0x30, 0x8b, 0x5b, 0x20, // method
               0x8b, 0x40, 0x34,                         // endpoint
               0xe8, 2,    0,    0,    0,    0x5b, 0xc3, // call through EBX
               0xe8, 1,    0,    0,    0,    0xcc, 0x89, 0x1c, 0x24, 0xc3});
    I.Symbols.front().Size = 21;
    I.addSymbol(Info ? "sfp_get_module_info" : "sfp_get_module_eeprom_by_page",
                Entry + 21, 17, true);
    I.addSymbol("dispatch", Entry + 38, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), Info ? 2u : 3u) << C.str();
      EXPECT_EQ(Args[1].ConstVal, 11u);
      if (!Info)
        EXPECT_EQ(Args[2].ConstVal, 13u);
    });
  }
}

TEST(X86LinuxKernelSource, I386ModuleQueryKeepsOnlyProvedForwardedWords) {
  // A device method can receive the device or its PHY. The socket
  // operation receives the bus's endpoint, not the bus itself.
  for (unsigned Kind : {0u, 1u, 2u, 3u, 4u}) {
    SCOPED_TRACE(Kind);
    const bool Bus = Kind < 2, Info = Kind == 2, PHY = Kind >= 3;
    std::vector<uint8_t> Code{0x53, 0x8b, 0x58, 0x30}; // ebx = [eax+48]
    if (PHY)
      Code.insert(Code.end(), {0x8b, 0x5b, 0x10});
    Code.insert(Code.end(), {0x8b, 0x5b, 0x20}); // method
    if (Bus || PHY)
      Code.insert(Code.end(), {0x8b, 0x40, uint8_t(Kind == 3 ? 0x30 : 0x34)});
    if (Kind == 1)
      Code.insert(Code.end(), {0x31, 0xc9}); // not forwarded
    Code.insert(Code.end(), {0xe8, 2, 0, 0, 0, 0x5b, 0xc3});
    const auto Stub = Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x1c, 0x24, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.Symbols.front().Name = Bus    ? "sfp_get_module_eeprom_by_page"
                             : Info ? "ethtool_get_module_info_call"
                                    : "ethtool_get_module_eeprom_call";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("dispatch", Entry + Stub, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      if (Kind == 1 || Kind == 4) {
        EXPECT_TRUE(CI.Args.empty()) << C.str();
        return;
      }
      EXPECT_EQ(CI.Args.size(), Info ? 2u : 3u) << C.str();
      EXPECT_EQ(F.Params.size(), Info ? 2u : 3u) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386ConsoleCallbacksSeparatePushesFromFrameSpills) {
  // con_getxy: restore the second word and pass one more on the stack.
  // con_putcs: EDX is already live, and there are two real pushes. An
  // adjacent saved word is not an argument of either callback.
  for (unsigned Words : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Words);
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5, 0x53, // frame, save EBX
                              0x83, 0xec, 12,         // fixed frame
                              0x89, 0x55, 0xf0, // save EDX at the frame bottom
                              0x8b, 0x18,       // mov ebx,[eax]
                              0x85, 0xdb, 0x74, 0}; // test ebx,ebx; jz done
    const auto Branch = Code.size();
    if (Words == 1)
      Code.insert(Code.end(), {0x8d, 0x4d, 0xf8, 0x8b, 0x55, 0xf0});
    else
      Code.insert(Code.end(), {0xb9, 3, 0, 0, 0});
    for (unsigned I = Words; I; --I)
      Code.insert(Code.end(), {0x6a, uint8_t(3 + I)});
    Code.insert(Code.end(), {0xb8, 1, 0, 0, 0, 0xe8, 7, 0, 0, 0});
    Code[Branch - 1] = Code.size() - Branch;
    Code.insert(Code.end(), {0x31, 0xc0, 0x8b, 0x5d, 0xfc, 0xc9, 0xc3});
    const auto Stub = Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x1c, 0x24, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.Symbols.front().Name = "do_update_region";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("dispatch", Entry + Stub, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &Call = F.CallInfos.front();
      ASSERT_TRUE(Call.IsIndirect);
      if (!Words || Words > 2) {
        EXPECT_FALSE(Call.SourceCalleeType) << C.str();
        return;
      }
      ASSERT_TRUE(Call.SourceCalleeType) << C.str();
      ASSERT_EQ(Call.IntegerRegisterArgCount, 3) << C.str();
      ASSERT_EQ(Call.Args.size(), 3u + Words) << C.str();
      ASSERT_EQ(Call.StackArgumentOffsets.size(), Words);
      EXPECT_EQ(Call.StackArgumentOffsets.front(), 0);
      EXPECT_EQ(Call.Args[3].ConstVal, 4u);
      if (Words == 2) {
        EXPECT_EQ(Call.StackArgumentOffsets.back(), 4);
        EXPECT_TRUE(C.contains("((void (*)(uint32_t,")) << C.str();
        // At O0 the older push may reach the call through a frame load.
        if (!C.contains(", 4, 5)")) {
          const auto Store = C.find(" = 5;");
          ASSERT_NE(Store, llvm::StringRef::npos) << C.str();
          const auto Slot = C.take_front(Store).rsplit(' ').second;
          ASSERT_FALSE(Slot.empty());
          EXPECT_TRUE(C.drop_front(Store).contains(Slot)) << C.str();
        }
      }
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, RetpolineFrameOutputSeparatesDispatchSpillFromPush) {
  // The dispatch pointer is saved to the bottom of the fixed frame
  // before the null test and reloaded for the call. Another word
  // actually pushed below it is a fourth argument.
  for (bool Push : {false, true}) {
    SCOPED_TRACE(Push);
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5, 0x57,
                              0x83, 0xec, 8,        // fixed frame
                              0x8b, 0x00,           // mov eax,[eax]
                              0x89, 0x45, 0xf4,     // mov [ebp-12],eax
                              0x85, 0xc0, 0x74, 0}; // test eax,eax; jz done
    const auto Branch = Code.size();
    if (Push)
      Code.insert(Code.end(), {0x6a, 11});
    Code.insert(Code.end(), {0xb9, 3,    0,    0, 0, // mov ecx,3
                             0x8d, 0x55, 0xf8,       // lea edx,[ebp-8]
                             0x8b, 0x7d, 0xf4,       // mov edi,[ebp-12]
                             0xb8, 1,    0,    0, 0, // mov eax,1
                             0xe8, 5,    0,    0, 0});
    Code[Branch - 1] = Code.size() - Branch;
    Code.insert(Code.end(), {0x8b, 0x7d, 0xfc, 0xc9, 0xc3});
    const auto Stub = Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x3c, 0x24, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.addSymbol("dispatch", Entry + Stub, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      EXPECT_EQ(CI.IntegerRegisterArgCount, 3) << C.str();
      EXPECT_EQ(CI.Args.size(), Push ? 4u : 3u) << C.str();
      if (Push && !CI.Args.empty())
        EXPECT_EQ(CI.Args.back().ConstVal, 11u);
    });
  }
}

TEST(X86LinuxKernelSource, RetpolineFrameOutputDistinguishesCLFromECX) {
  // A successor shifts by CL. Its low-byte view also gets synchronized
  // after the incoming ECX copy. Only a real byte write breaks the setup.
  for (bool Partial : {false, true}) {
    SCOPED_TRACE(Partial);
    std::vector<uint8_t> Code{0x55, 0x89, 0xe5, 0x57,
                              0x83, 0xec, 4,    // frame, save EDI
                              0x89, 0xc7,       // function pointer
                              0x8d, 0x45, 0xf8, // eax = &local
                              0x89, 0xd1};      // ecx = incoming edx
    if (Partial)
      Code.insert(Code.end(), {0xb1, 0x02}); // mov cl, 2
    Code.insert(Code.end(),
                {0xba, 2,    0,    0,    0,    0xe8, 16,
                 0,    0,    0,    0x85, 0xc0, 0x74, 7, // zero skips the shift
                 0x8b, 0x4d, 0xf8, 0xeb, 0,    0xd3, 0xe0,
                 0x8b, 0x7d, 0xfc, 0xc9, 0xc3});
    const auto Stub = Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc, 0x89, 0x3c, 0x24, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.addSymbol("dispatch", Entry + Stub, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      EXPECT_EQ(CI.Args.size(), Partial ? 0u : 3u) << C.str();
      if (!Partial) {
        ASSERT_EQ(CI.IntegerRegisterArgCount, 3);
        EXPECT_EQ(CI.Args[2].Size, 4u);
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, RawPciRetpolineForwardsSixPhysicalArguments) {
  for (Arch A : {Arch::X64, Arch::X86})
    for (bool Read : {true, false})
      for (bool Match : {true, false}) {
        const bool X64 = A == Arch::X64;
        const unsigned Word = X64 ? 8 : 4;
        SCOPED_TRACE(X64 ? "amd64" : "i386");
        SCOPED_TRACE(Read);
        SCOPED_TRACE(Match);
        // Choose between two independently loaded, writable ops pointers.
        // The common dispatch uses slot 0 for read and slot 1 for write.
        // An unknown alternate or a load of the wrong member must fail.
        const uint8_t Member = Read || !Match ? 0 : Word;
        std::vector<uint8_t> B;
        if (X64) {
          B = {0x48, 0x8b, 0x05,   0,    0,    0, 0, 0x48, 0x85, 0xc0,
               0x75, 7,    0x48,   0x8b, 0x05, 0, 0, 0,    0,    0x48,
               0x8b, 0x40, Member, 0xe9, 0,    0, 0, 0};
          llvm::support::endian::write32le(B.data() + 3,
                                           SiteData - (Entry + 7));
          llvm::support::endian::write32le(B.data() + 15,
                                           SiteData + Word - (Entry + 19));
        } else {
          // Save EBX, then forward the three stack words in reverse order.
          B = {0x53, 0x8b, 0x1d, 0,    0,      0,    0,  0x85, 0xdb,
               0x75, 6,    0x8b, 0x1d, 0,      0,    0,  0,    0xff,
               0x74, 0x24, 16,   0xff, 0x74,   0x24, 16, 0xff, 0x74,
               0x24, 16,   0x8b, 0x5b, Member, 0xe8, 5,  0,    0,
               0,    0x83, 0xc4, 12,   0x5b,   0xc3};
          llvm::support::endian::write32le(B.data() + 3, SiteData);
          llvm::support::endian::write32le(B.data() + 13, SiteData + Word);
        }
        const auto Size = B.size();
        B.insert(B.end(), {0xe8, 1, 0, 0, 0, 0xcc});
        if (X64)
          B.push_back(0x48);
        B.insert(B.end(), {0x89, uint8_t(X64 ? 4 : 0x1c), 0x24, 0xc3});
        auto I = linkedSiteImage(A, std::move(B), ".rodata", 16);
        I.Symbols.front().Name = Read ? "raw_pci_read" : "raw_pci_write";
        I.Symbols.front().Origin = NameOrigin::Stated;
        I.Symbols.front().Size = Size;
        I.addSymbol("dispatch", Entry + Size, X64 ? 11 : 10, true);
        I.addSymbol("raw_pci_ops", SiteData, Word, false).Origin =
            NameOrigin::Stated;
        I.addSymbol(Read && !Match ? "other_ops" : "raw_pci_ext_ops",
                    SiteData + Word, Word, false)
            .Origin = NameOrigin::Stated;
        readX86LinuxPatchSites(I);
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
          const auto &CI = F.CallInfos.front();
          ASSERT_TRUE(CI.IsIndirect) << C.str();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          EXPECT_EQ(bool(Op.IntegerCallSignature), Match) << C.str();
          if (!Match)
            return;
          ASSERT_EQ(CI.Args.size(), 6u) << C.str();
          EXPECT_EQ(CI.IntegerRegisterArgCount, X64 ? 6 : 3);
          EXPECT_EQ(CI.Args.back().Size, Read ? Word : 4u);
          EXPECT_EQ(Op.Output.Size, 4u);
          ASSERT_TRUE(F.ReturnType);
          EXPECT_EQ(F.ReturnType->Size, 4u) << C.str();
          EXPECT_TRUE(C.contains("arg5")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        });
      }
}

TEST(X86LinuxKernelSource, RawPciStackForwarderBindsIncomingECXBeforeReuse) {
  // push [ebp+12]; push [ebp+8]; push ecx; mov ecx,edx; mov edx,eax;
  // mov eax,[eax]; call raw_pci_read. ECX is used only in the push.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x55, 0x89, 0xe5, 0xff, 0x75, 12,   0xff, 0x75,
                  8,    0x51, 0x89, 0xd1, 0x89, 0xc2, 0x8b, 0x00,
                  0xe8, 2,    0,    0,    0,    0xc9, 0xc3, 0xc3});
  I.Symbols.front().Size = 23;
  I.addSymbol("raw_pci_read", Entry + 23, 1, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 5u) << C.str();
    EXPECT_EQ(F.Params[2].RegOff, x86reg::RCX);
    EXPECT_NE(F.Params[3].Id, F.Params[4].Id);
    EXPECT_FALSE(C.contains("regparm(")) << C.str();
    EXPECT_TRUE(C.contains("arg2")) << C.str();
    EXPECT_FALSE(C.contains("__entry")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, RawPciSiblingCallKeepsLengthAndOutputPointer) {
  // mov r9,r8; mov r8d,ecx; mov ecx,edx; mov edx,esi; xor esi,esi;
  // mov edi,[rdi]; jmp raw_pci_read
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x4d, 0x89, 0xc1, 0x41, 0x89, 0xc8, 0x89, 0xd1, 0x89, 0xf2,
                  0x31, 0xf6, 0x8b, 0x3f, 0xe9, 0,    0,    0,    0,    0xc3});
  I.Symbols.front().Size = 19;
  I.addSymbol("raw_pci_read", Entry + 19, 1, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    // HighC can consume CallInfos. The pre-SSA signature stays on the op.
    const MedOp *Sibling = nullptr;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL && Op.IsTailCall) {
          ASSERT_FALSE(Sibling);
          Sibling = &Op;
        }
    ASSERT_TRUE(Sibling) << C.str();
    ASSERT_TRUE(Sibling->IntegerCallSignature);
    EXPECT_EQ(Sibling->IntegerCallSignature->Parameters.size(), 6u);
    EXPECT_EQ(Sibling->IntegerCallSignature->Parameters.back().Bytes, 8u);
    auto Call = C.rsplit("raw_pci_read(").second.split(';').first;
    EXPECT_TRUE(Call.contains("arg4")) << C.str();
    EXPECT_TRUE(Call.contains("arg3")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386SeekForwardsOffsetAndStackWhenceThroughThunk) {
  // file->f_op->llseek(file, loff_t, whence). EDX and ECX are both
  // incoming, the pushed fourth word is read above the saved EDI.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x57, 0x8b, 0x78, 0x14, 0x8b, 0x7f, 4,    0xff, 0x74, 0x24,
                  8,    0xe8, 3,    0,    0,    0,    0x59, 0x5f, 0xc3, 0xe8,
                  1,    0,    0,    0,    0xcc, 0x89, 0x3c, 0x24, 0xc3});
  I.Symbols.front().Size = 19;
  I.Symbols.front().Name = "vfs_llseek";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.addSymbol("dispatch", Entry + 19, 10, true);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
    const auto &CI = F.CallInfos.front();
    EXPECT_TRUE(CI.IsIndirect);
    ASSERT_EQ(CI.Args.size(), 4u) << C.str();
    EXPECT_EQ(CI.IntegerRegisterArgCount, 3);
    EXPECT_EQ(F.Blocks[CI.BlockId].Ops[CI.OpIdx].Output.Size, 8u);
    EXPECT_TRUE(C.contains("arg3")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, I386TimestampCallbackReturnsBothWords) {
  enum Case { Match, Moved, WrongDevice, WrongSlot, WrongLookup, WrongFlag };
  for (Case K :
       {Match, Moved, WrongDevice, WrongSlot, WrongLookup, WrongFlag}) {
    SCOPED_TRACE(K);
    const uint8_t Slot = K == Moved ? 0xf4 : 0xf8;
    // clang-format off
    auto I = image(Arch::X86, BinaryFormat::ELF, {
        0x55, 0x89, 0xe5, 0x83, 0xec, 16,           // private frame
        0xe8, 0, 0, 0, 0,                           // dev_get_by_napi_id
        0x85, 0xc0, 0x74, 0,                        // if (!dev) return
        0x8b, uint8_t(K == WrongDevice ? 0x53 : 0x50), 20,
        0x8b, 0x4a, uint8_t(K == Moved ? 28 : 8),   // dev->ops->method
        0x89, 0x4d, Slot, 0x85, 0xc9, 0x74, 0,      // spill, test
        0x8d, 0x56, 4,                              // hwtstamps
        0x8b, 0x7d, uint8_t(K == WrongSlot ? 0xf0 : Slot),
        0x89, 0xd9, 0xc1, 0xe9, uint8_t(K == WrongFlag ? 30 : 31),
        0xff, 0xd7, 0x89, 0xd0,                     // call edi; use high half
        0xc9, 0xc3, 0xc3});
    // clang-format on
    auto &Text = I.Segments.front().Data;
    const size_t End = Text.size() - 1;
    Text[7] = End - 11;
    Text[14] = End - 2 - 15;
    Text[27] = End - 2 - 28;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "__sock_recv_timestamp";
    I.Symbols.front().Size = End;
    I.addSymbol(K == WrongLookup ? "other" : "dev_get_by_napi_id", Entry + End,
                1, true)
        .Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const auto It = llvm::find_if(
          F.CallInfos, [](const auto &CI) { return CI.IsIndirect; });
      ASSERT_NE(It, F.CallInfos.end()) << C.str();
      const auto &Op = F.Blocks[It->BlockId].Ops[It->OpIdx];
      const bool Bound = K == Match || K == Moved;
      EXPECT_EQ(Op.Output.Size == 8, Bound) << C.str();
      if (Bound) {
        EXPECT_EQ(It->IntegerRegisterArgCount, 3);
        EXPECT_EQ(It->Args.size(), 3u);
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386NetpollDispatchForwardsPacketAndDevice) {
  for (bool Matching : {true, false}) {
    SCOPED_TRACE(Matching);
    // dev->ops->xmit(skb, dev). Loading the table from skb instead
    // must not establish the contract, even under the same symbol.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x8b, uint8_t(Matching ? 0x4a : 0x48),
                    0x30, 0x8b,
                    0x49, 0x14,
                    0xe8, 1,
                    0,    0,
                    0,    0xc3,
                    0xe8, 1,
                    0,    0,
                    0,    0xcc,
                    0x89, 0x0c,
                    0x24, 0xc3});
    I.Symbols.front().Size = 12;
    I.Symbols.front().Name = "netpoll_start_xmit";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("dispatch", Entry + 12, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      EXPECT_EQ(CI.Args.size(), Matching ? 2u : 0u) << C.str();
      if (Matching) {
        EXPECT_EQ(CI.IntegerRegisterArgCount, 2);
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386ContainerCallbackRequiresTheOriginalReceiver) {
  // The method precedes an embedded base. Neither a positive displacement
  // nor a table reached from a different pointer establishes this ABI.
  for (unsigned Case : {0, 1, 2}) {
    SCOPED_TRACE(Case);
    const uint8_t Base = Case == 1 ? 0x72 : 0x70;
    const uint8_t Method = Case == 2 ? 12 : -12;
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x56, 0x8b, Base, 0x24, 0x8b, 0x76, Method, 0xe8,
                    2,    0,    0,    0,    0x5e, 0xc3, 0xe8,   1,
                    0,    0,    0,    0xcc, 0x89, 0x34, 0x24,   0xc3});
    I.Symbols.front().Size = 14;
    I.Symbols.front().Name = "crypto_rng_reset";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("dispatch", Entry + 14, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      EXPECT_EQ(CI.Args.size(), Case == 0 ? 3u : 0u) << C.str();
      if (Case == 0) {
        EXPECT_EQ(CI.IntegerRegisterArgCount, 3);
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386ParamCallbackUsesBufferAndParameter) {
  for (bool Store : {false, true})
    for (bool Matching : {false, true}) {
      SCOPED_TRACE(Store);
      SCOPED_TRACE(Matching);
      // Save the buffer. Load param, param->ops and the get/set member.
      // The other member does not prove the wrapper's callback contract.
      auto I = image(
          Arch::X86, BinaryFormat::ELF,
          {0x53, 0x89, 0xcb, 0x8b, 0x50, 0x1c,
           0x8b, 0x42, 8,    0x8b, 0x48, uint8_t(Store == Matching ? 4 : 8),
           0x89, 0xd8, 0xe8, 2,    0,    0,
           0,    0x5b, 0xc3, 0xe8, 1,    0,
           0,    0,    0xcc, 0x89, 0x0c, 0x24,
           0xc3});
      I.Symbols.front().Size = 21;
      I.Symbols.front().Name = Store ? "param_attr_store" : "param_attr_show";
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.addSymbol("dispatch", Entry + 21, 10, true);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
        const auto &CI = F.CallInfos.front();
        ASSERT_TRUE(CI.IsIndirect);
        EXPECT_EQ(CI.Args.size(), Matching ? 2u : 0u) << C.str();
        if (Matching) {
          EXPECT_EQ(CI.IntegerRegisterArgCount, 2) << C.str();
          EXPECT_FALSE(C.contains("(*)(void)")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        }
      });
    }
}

TEST(X86LinuxKernelSource, RetpolineForwardsAnUnreadOutputPointer) {
  // The temperature output in EDX reaches the dispatch without a move.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x8b, 0x08, 0x55, 0x89, 0xe5, 0xe8, 2,    0,    0,    0,    0x5d,
             0xc3, 0xe8, 1,    0,    0,    0,    0xcc, 0x89, 0x0c, 0x24, 0xc3});
  I.Symbols.front().Size = 12;
  I.Symbols.front().Name = "__thermal_zone_get_temp";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.addSymbol("dispatch", Entry + 12, 10, true);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.Params.size(), 2u) << C.str();
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    EXPECT_TRUE(CI.IsIndirect);
    EXPECT_EQ(CI.Args.size(), 2u) << C.str();
    EXPECT_FALSE(C.contains("(*)()")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, RetpolineSeparatesLoopScratchFromCallbackWords) {
  // At the loop header RSI is the incoming pointer or a call kill.
  // RDX supplies the method table, ECX guards the call. Neither is
  // fresh argument setup. A later independent ECX write is different.
  for (bool Fresh : {false, true}) {
    SCOPED_TRACE(Fresh);
    std::vector<uint8_t> Code{
        0x53, 0x55, 0x51,                      // preserve rbx, rbp and align
        0x48, 0x89, 0xfb, 0x48, 0x89, 0xf5,    // rbx = rdi, rbp = rsi
        0x48, 0x8b, 0x13,                      // loop: rdx = [rbx]
        0x8b, 0x4b, 8,    0x85, 0xc9, 0x74, 0, // test [rbx+8]
        0x48, 0x8b, 0x42, 8,    0x48, 0x89, 0xef}; // rax = [rdx+8], rdi = rbp
    if (Fresh)
      Code.insert(Code.end(), {0xb9, 7, 0, 0, 0});
    Code.insert(Code.end(),
                {0xe8, 6, 0, 0, 0, 0xeb, 0, 0x59, 0x5d, 0x5b, 0xc3});
    const auto Stub = Code.size();
    Code[18] = Stub - 4 - 19;
    Code[Stub - 5] = uint8_t(9 - (Stub - 4));
    Code.insert(Code.end(),
                {0xe8, 1, 0, 0, 0, 0xcc, 0x48, 0x89, 4, 0x24, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.addSymbol("dispatch", Entry + Stub, 11, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      EXPECT_EQ(CI.Args.size(), Fresh ? 4u : 1u) << C.str();
      if (!Fresh)
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, RetpolineRecognizesTheSavedTrailingRegister) {
  // R9 is live across the call. A save/reload through the call SP
  // is not a sixth argument followed by a seventh copy of that word.
  for (bool Restore : {true, false}) {
    SCOPED_TRACE(Restore);
    std::vector<uint8_t> Code{0x53, 0x55, 0x51, 0x48,
                              0x89, 0xfb, 0x48, 0x89,
                              0xf5, 0x48, 0x89, 0xf2,
                              0x48, 0x89, 0xf1, 0x49,
                              0x89, 0xf0, 0x4c, 0x8b,
                              0x4b, 8, // loop: r9=[rbx+8]
                              0x4d, 0x85, 0xc9, 0x74,
                              0x15, 0x48, 0x8b, 0x03,
                              0x48, 0x89, 0xef,       // rax=[rbx], rdi=rbp
                              0x4c, 0x89, 0x0c, 0x24, // [rsp]=r9
                              0xe8, 10,   0,    0,
                              0,    0x4c, 0x8b, uint8_t(Restore ? 0x0c : 0x14),
                              0x24, // r9 or r10=[rsp]
                              0xeb, 0xe2, 0x59, 0x5d,
                              0x5b, 0xc3};
    const auto Stub = Code.size();
    Code.insert(Code.end(),
                {0xe8, 1, 0, 0, 0, 0xcc, 0x48, 0x89, 4, 0x24, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Stub;
    I.addSymbol("dispatch", Entry + Stub, 11, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      if (Restore) {
        EXPECT_EQ(CI.Args.size(), 1u) << C.str();
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      } else {
        EXPECT_GE(CI.Args.size(), 6u) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, RetpolineReadsTheEncodedTargetBeforeSSA) {
  for (auto A : {Arch::X64, Arch::X86})
    for (bool Tail : {true, false}) {
      SCOPED_TRACE(A == Arch::X64 ? "amd64" : "i386");
      SCOPED_TRACE(Tail);
      // AMD64 uses R8 (REX.R), i386 EAX. The thunk consumes the original
      // argument even though it is not passed as a C parameter to the stub.
      const bool Wide = A == Arch::X64;
      std::vector<uint8_t> Code;
      if (Wide)
        Code.insert(Code.end(), {0x49, 0x89, 0xf8}); // mov r8,rdi
      Code.insert(Code.end(), {uint8_t(Tail ? 0xe9 : 0xe8), 1, 0, 0, 0, 0xc3});
      const auto Stub = Code.size();
      Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc});
      if (Wide)
        Code.push_back(0x4c);
      Code.insert(Code.end(), {0x89, 4, 0x24, 0xc3});
      const auto End = Code.size();
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Size = Stub;
      I.addSymbol("dispatch", Entry + Stub, End - Stub, true);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        unsigned Calls = 0;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::INDIR_CALL) {
              ASSERT_GE(Op.NumInputs, 1);
              EXPECT_FALSE(Op.Inputs[0].isConst());
              EXPECT_EQ(Op.IsTailCall, Tail);
              ++Calls;
            }
        EXPECT_EQ(Calls, 1u) << C.str();
        EXPECT_FALSE(C.contains("dispatch(")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, I386ReadAndReleaseHaveDifferentCarriers) {
  auto I = image(Arch::X86, BinaryFormat::ELF, {0xc3, 0xc3, 0xc3});
  markLinkedKernel(I);
  I.Symbols.front().Size = 1;
  I.addSymbol("atomic64_read_cx8", Entry + 1, 1, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("devres_release", Entry + 2, 1, true).Origin = NameOrigin::Stated;
  const auto ABI = x86LinuxCalls(I);
  ASSERT_TRUE(ABI);
  const auto Read = ABI->Direct.find(Entry + 1);
  ASSERT_NE(Read, ABI->Direct.end());
  ASSERT_EQ(Read->second.Arguments.Parameters.size(), 1u);
  EXPECT_EQ(Read->second.Arguments.Parameters[0].Register, x86reg::RCX);
  EXPECT_TRUE(ABI->Pairs.contains(Entry + 1));
  const auto Release = ABI->Direct.find(Entry + 2);
  ASSERT_NE(Release, ABI->Direct.end());
  const auto &Args = Release->second.Arguments.Parameters;
  ASSERT_EQ(Args.size(), 4u);
  EXPECT_EQ(Args[3].Kind, SourceABICarrierKind::Stack);
  EXPECT_EQ(Args[3].StackOffset, 4);
  EXPECT_FALSE(ABI->Pairs.contains(Entry + 2));
}

TEST(X86LinuxKernelSource, Atomic64SetHasNoAccumulatorInputOrResult) {
  // ESI = address, EBX = low, ECX = high. EAX and EDX are clobbered.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xbe, 11,   0, 0, 0, 0xbb, 22,   0, 0, 0, 0xb9, 33,   0,   0,
                  0,    0xe8, 6, 0, 0, 0,    0xb8, 9, 0, 0, 0,    0xc3, 0xc3});
  I.Symbols.front().Size = 26;
  I.addSymbol("atomic64_set_cx8", Entry + 26, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), 3u) << C.str();
    for (unsigned K = 0; K < 3; ++K) {
      EXPECT_TRUE(Args[K].isConst());
      EXPECT_EQ(Args[K].ConstVal, (K + 1) * 11);
    }
    auto At = C.rfind("atomic64_set_cx8(");
    ASSERT_NE(At, llvm::StringRef::npos) << C.str();
    EXPECT_EQ(C.substr(At).split(';').first.count(','), 2u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, Atomic64ResultsFollowTheAsmOutputs) {
  for (const char *Suffix : {"_cx8", "_386"}) {
    auto I = image(Arch::X86, BinaryFormat::ELF, std::vector<uint8_t>(9, 0xc3));
    markLinkedKernel(I);
    I.Symbols.front().Size = 1;
    const char *Names[] = {"set",
                           "xchg",
                           "add_return",
                           "sub_return",
                           "dec_if_positive",
                           "inc_not_zero",
                           "add_unless",
                           "other"};
    for (size_t K = 0; K < std::size(Names); ++K)
      I.addSymbol(std::string("atomic64_") + Names[K] + Suffix, Entry + 1 + K,
                  1, true)
          .Origin = NameOrigin::Stated;
    const auto ABI = x86LinuxCalls(I);
    ASSERT_TRUE(ABI);
    const size_t Sizes[] = {3, 3, 3, 3, 1, 1, 5};
    for (size_t K = 0; K < std::size(Sizes); ++K) {
      SCOPED_TRACE(Names[K]);
      const auto VA = Entry + 1 + K;
      const auto It = ABI->Direct.find(VA);
      ASSERT_NE(It, ABI->Direct.end());
      const auto &Call = It->second;
      EXPECT_EQ(Call.Arguments.Parameters.size(), Sizes[K]);
      EXPECT_EQ(Call.Result.has_value(), K != 0);
      EXPECT_EQ(ABI->Pairs.contains(VA), K >= 1 && K <= 4);
    }
    EXPECT_FALSE(ABI->Direct.contains(Entry + 8));
    EXPECT_FALSE(ABI->Pairs.contains(Entry + 8));
  }
}

TEST(X86LinuxKernelSource, TypedDispatchSlotForwardsTheFourthWord) {
  for (auto A : {Arch::X64, Arch::X86}) {
    const bool Wide = A == Arch::X64;
    SCOPED_TRACE(Wide);
    // Load the callback into RAX/EBX, then tail-jump through its
    // retpoline. The mutable slot, not its initial value, owns the ABI.
    std::vector<uint8_t> Code;
    if (Wide)
      Code.push_back(0x48);
    Code.insert(Code.end(), {0x8b, uint8_t(Wide ? 5 : 0x1d), 0, 0, 0, 0});
    llvm::support::endian::write32le(Code.data() + Code.size() - 4,
                                     Wide ? SiteTable - Entry - Code.size()
                                          : SiteTable);
    Code.insert(Code.end(), {0xe9, 1, 0, 0, 0, 0xcc});
    const auto Stub = Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xcc});
    if (Wide)
      Code.push_back(0x48);
    Code.insert(Code.end(), {0x89, uint8_t(Wide ? 4 : 0x1c), 0x24, 0xc3});
    const auto End = Code.size();
    auto I = linkedSiteImage(A, std::move(Code), ".data.mutable", Wide ? 8 : 4);
    I.Symbols.front().Size = Stub - 1;
    I.Symbols.front().Name = "acpi_register_gsi";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("dispatch", Entry + Stub, End - Stub, true);
    I.addSymbol("__acpi_register_gsi", SiteTable, Wide ? 8 : 4, false).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            Found = true;
            ASSERT_TRUE(Op.IntegerCallSignature) << Text.str();
            const auto &Args = Op.IntegerCallSignature->Parameters;
            ASSERT_EQ(Args.size(), 4u);
            EXPECT_EQ(Args[3].Kind, Wide ? SourceABICarrierKind::IntegerRegister
                                         : SourceABICarrierKind::Stack);
            if (!Wide)
              EXPECT_EQ(Args[3].StackOffset, 4);
          }
      EXPECT_TRUE(Found) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, TailLoggerKeepsTheCalleeResultContract) {
  for (const bool Warn : {true, false}) {
    // mov edi, fmt; jmp log. The caller has no return instruction of its own.
    auto I = linkedSiteImage(Arch::X64,
                             {0xbf, 0, 0, 0, 0, 0xe9, 1, 0, 0, 0, 0xcc, 0xc3},
                             ".rodata", 4);
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 1,
                                     SiteTable);
    I.Segments.back().Flags = SegmentFlags::Readable;
    I.Segments.back().Data[0] = '!';
    I.Symbols.front().Size = 10;
    const char *Name = Warn ? "__warn_printk" : "_printk";
    I.addSymbol(Name, Entry + 11, 1, true).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.ReturnsNoValue, Warn) << C.str();
      EXPECT_TRUE(C.contains(Name)) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      if (Warn) {
        EXPECT_FALSE(C.contains(")__warn_printk(")) << C.str();
        EXPECT_FALSE(C.contains("return __warn_printk(")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, LoggerResultAndClobberReachTheSharedReturn) {
  for (auto A : {Arch::X86, Arch::X64}) {
    for (auto [Warn, Rewritten] :
         {std::pair{true, false}, {true, true}, {false, false}}) {
      SCOPED_TRACE(A == Arch::X86 ? "i386" : "amd64");
      // xor eax,eax; test edx,edx; je done; pass fmt; call log;
      // [mov eax,37]; done: ret. Only a void call reaching the join
      // without a later EAX definition leaves no result.
      std::vector<uint8_t> Code = {0x31,
                                   0xc0,
                                   0x85,
                                   0xd2,
                                   0x74,
                                   0,
                                   uint8_t(A == Arch::X86 ? 0x68 : 0xbf),
                                   0,
                                   0,
                                   0,
                                   0};
      llvm::support::endian::write32le(Code.data() + 7, SiteTable);
      const auto Call = Code.size();
      Code.insert(Code.end(), {0xe8, 0, 0, 0, 0});
      if (A == Arch::X86)
        Code.insert(Code.end(), {0x83, 0xc4, 4});
      if (Rewritten)
        Code.insert(Code.end(), {0xb8, 37, 0, 0, 0});
      Code[5] = static_cast<uint8_t>(Code.size() - 6);
      Code.push_back(0xc3);
      const auto Target = Code.size();
      llvm::support::endian::write32le(Code.data() + Call + 1,
                                       Target - Call - 5);
      Code.insert(Code.end(), {0xb8, 1, 0, 0, 0, 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), ".rodata", 4);
      I.Symbols.front().Size = Target;
      const char *Name = Warn ? "__warn_printk" : "_printk";
      I.addSymbol(Name, Entry + Target, 6, true).Origin = NameOrigin::Stated;
      I.Segments.back().Flags = SegmentFlags::Readable;
      I.Segments.back().Data[0] = '!';
      readX86LinuxPatchSites(I);
      ASSERT_TRUE(I.X86LinuxSites);
      EXPECT_EQ(I.X86LinuxSites->isVoidLogger(Entry + Target), Warn);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        bool Found = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::CALL && Op.Addr == Entry + Call) {
              Found = true;
              EXPECT_EQ(Op.Output.Size == 0, Warn) << Text.str();
            }
        EXPECT_TRUE(Found);
        EXPECT_TRUE(Text.contains(Name)) << Text.str();
        if (F.CallInfos.empty()) {
          // HighC can consume the register operands directly without
          // running the module call-ABI pass.
          ASSERT_EQ(A, Arch::X64);
          for (const auto &B : F.Blocks)
            for (const auto &Op : B.Ops)
              if (Op.Opcode == NdOp::CALL) {
                EXPECT_TRUE(Op.ExactArguments);
                EXPECT_EQ(Op.NumInputs, 2u);
              }
        } else {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          EXPECT_EQ(F.CallInfos.front().Args.size(), 1u) << Text.str();
        }
        if (Warn)
          EXPECT_TRUE(Text.contains("void __warn_printk(")) << Text.str();
        EXPECT_FALSE(Text.contains("= __warn_printk(")) << Text.str();
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
        EXPECT_EQ(F.ReturnsNoValue, Warn && !Rewritten) << Text.str();
        if (Rewritten)
          EXPECT_TRUE(Text.contains("37") || Text.contains("0x25"))
              << Text.str();
      });
    }
  }
}

TEST(X86LinuxKernelSource, SwapgsHasANativeVoidGNUForm) {
  // mov rax,rdi; swapgs; mov [rsi],rax; ret
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x89, 0xf8, 0x0f, 0x01, 0xf8, 0x48, 0x89, 0x06, 0xc3});
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_EQ(Text.count("__asm__ volatile(\"swapgs\" ::: \"memory\");"), 1u)
        << Text.str();
    EXPECT_FALSE(Text.contains("__swapgs("));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, HweightRetainsTheOtherRegisterInputs) {
  for (auto A : {Arch::X64, Arch::X86})
    for (bool Wide : {false, true}) {
      SCOPED_TRACE(A == Arch::X64 ? "amd64" : "i386");
      SCOPED_TRACE(Wide);
      // The low byte of EDX after the call is a use of the caller's
      // value, not a narrow second result of the helper.
      std::vector<uint8_t> Code = {0xba, 7, 0,    0,    0,    0xe8, 6,    0,
                                   0,    0, 0x0f, 0xb6, 0xd2, 0x01, 0xd0, 0xc3};
      const auto Target = Entry + Code.size();
      if (Wide && A == Arch::X64)
        Code.insert(Code.end(),
                    {0x57, 0x52, 0x48, 0x89, 0xf8, 0x5a, 0x5f, 0xc3});
      else if (Wide)
        Code.insert(Code.end(), {0x51, 0x01, 0xd0, 0x59, 0xc3});
      else {
        if (A == Arch::X64)
          Code.insert(Code.end(), {0x89, 0xf8});
        Code.insert(Code.end(), {0x52, 0x31, 0xd2, 0x5a, 0xc3});
      }
      const auto Size = Entry + Code.size() - Target;
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Size = Target - Entry;
      const char *Name = Wide ? "__sw_hweight64" : "__sw_hweight32";
      I.addSymbol(Name, Target, Size, true).Origin = NameOrigin::Stated;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        bool Seen = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::CALL) {
              Seen = true;
              EXPECT_EQ(Op.NumInputs, A == Arch::X86 && Wide ? 3u : 2u)
                  << Text.str();
              EXPECT_TRUE(callPreservesRegisterBytes(A, Op.CallPreservedGPRs,
                                                     x86reg::RDX, 4));
              EXPECT_FALSE(Op.RegisterReturnFields);
              EXPECT_EQ(Op.Output.Size, A == Arch::X64 && Wide ? 8u : 4u);
            }
        EXPECT_TRUE(Seen);
        EXPECT_TRUE(Text.contains(Name));
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      });
    }
}

TEST(X86LinuxKernelSource, NarrowHelperViewsUseTheSameRegisterPair) {
  // mov rax,rdi; call get; add al,dl; mov [rsi],al;
  // mov rax,rdi; call get; add eax,edx; ret
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x89, 0xf8, 0xe8, 15,   0,    0,    0,    0x00, 0xd0,
                  0x88, 0x06, 0x48, 0x89, 0xf8, 0xe8, 3,    0,    0,    0,
                  0x01, 0xd0, 0xc3, 0x0f, 0xb6, 0x10, 0x31, 0xc0, 0xc3});
  I.Symbols.front().Size = 23;
  I.addSymbol("__get_user_1", Entry + 23, 6, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    unsigned Calls = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ++Calls;
          EXPECT_EQ(Op.NumInputs, 2u) << Text.str();
          EXPECT_EQ(Op.Output.Size, 16u);
        }
    EXPECT_EQ(Calls, 2u);
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, FixedRegisterCallDoesNotConsumeTheSavedStackWord) {
  // A local is stored at the call SP, then the caller reloads it after
  // calling a routine whose two integer inputs are both registers.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x6a, 77,   0xbf, 1,    0,    0, 0,    0xbe, 2,
                  0,    0,    0,    0xe8, 4,    0, 0,    0,    0x59,
                  0x01, 0xc8, 0xc3, 0x89, 0x77, 8, 0x89, 0xf8, 0xc3});
  I.Symbols.front().Size = 21;
  I.addSymbol("two_words", Entry + 21, 6, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    const auto At = C.rfind("two_words(");
    ASSERT_NE(At, llvm::StringRef::npos) << C.str();
    EXPECT_EQ(C.substr(At).split(';').first.count(','), 1u) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL) {
          EXPECT_EQ(Op.CalleeRegisterArgs, 2);
          EXPECT_EQ(Op.CalleeStackArgs, 0);
        }
    if (!F.CallInfos.empty())
      EXPECT_EQ(F.CallInfos.front().Args.size(), 2u);
  });
}

TEST(X86LinuxKernelSource,
     KernelLogDistinguishesWordFromIdenticalStringAddress) {
  // mov rdi,fmt; mov rsi,text; mov rdx,text; call log; ret
  // Only the first occurrence is read as text. The other is a numeric
  // snapshot of the link address, not the address of a new C literal.
  auto I = linkedSiteImage(
      Arch::X64,
      {0x48, 0xc7, 0xc7, 0, 0, 0, 0, 0x48, 0xc7, 0xc6, 0, 0, 0,    0,
       0x48, 0xc7, 0xc2, 0, 0, 0, 0, 0xe8, 1,    0,    0, 0, 0xc3, 0xc3},
      ".rodata", 32);
  auto *Code = I.Segments.front().Data.data();
  llvm::support::endian::write32le(Code + 3, SiteTable);
  llvm::support::endian::write32le(Code + 10, SiteTable + 16);
  llvm::support::endian::write32le(Code + 17, SiteTable + 16);
  I.Symbols.front().Size = 27;
  I.addSymbol("vmcoreinfo_append_str", Entry + 27, 1, true).Origin =
      NameOrigin::Stated;
  I.Segments.back().Flags = SegmentFlags::Readable;
  constexpr char Format[] = "%s=%lx";
  constexpr char Value[] = "data";
  auto Data = I.Segments.back().Data.begin();
  std::copy_n(Format, sizeof(Format), Data);
  std::copy_n(Value, sizeof(Value), Data + 16);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    const auto At = Text.rfind("vmcoreinfo_append_str(");
    ASSERT_NE(At, llvm::StringRef::npos) << Text.str();
    const auto Call = Text.substr(At).split(';').first;
    EXPECT_EQ(Call.count("\"data\""), 1u) << Text.str();
    EXPECT_TRUE(Call.contains("0x" + llvm::utohexstr(SiteTable + 16)))
        << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, VmcoreSymbolWordRequiresMatchingNameAndAddress) {
  // The linker label shares its address with another symbol. An ordinary
  // numeric word with identical bits must not inherit this relocation.
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Matches : {false, true}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(Matches);
      const bool Wide = A == Arch::X64;
      std::vector<uint8_t> Bytes;
      if (Wide)
        Bytes = {0x48, 0xc7, 0xc7, 0, 0, 0, 0, 0x48, 0xc7, 0xc6, 0, 0, 0,   0,
                 0x48, 0xc7, 0xc2, 0, 0, 0, 0, 0xe8, 1,    0,    0, 0, 0xc3};
      else
        Bytes = {0x68, 0, 0, 0,    0, 0x68, 0, 0, 0,    0,    0x68, 0,
                 0,    0, 0, 0xe8, 4, 0,    0, 0, 0x83, 0xc4, 12,   0xc3};
      const auto Callee = Entry + Bytes.size();
      const auto Label = Callee + 1;
      llvm::support::endian::write32le(Bytes.data() + (Wide ? 3 : 11),
                                       SiteTable);
      llvm::support::endian::write32le(Bytes.data() + (Wide ? 10 : 6),
                                       SiteTable + 24);
      llvm::support::endian::write32le(Bytes.data() + (Wide ? 17 : 1), Label);
      Bytes.insert(Bytes.end(), {0xc3, 0x90});
      auto I = linkedSiteImage(A, std::move(Bytes), ".rodata", 48);
      I.LoadsAtLinkAddress = true;
      I.Symbols.front().Size = Callee - Entry;
      I.addSymbol("vmcoreinfo_append_str", Callee, 1, true).Origin =
          NameOrigin::Stated;
      I.addSymbol("text_alias", Label, 0, false).Origin = NameOrigin::Stated;
      I.addSymbol("text_begin", Matches ? Label : Entry, 0, false).Origin =
          NameOrigin::Stated;
      I.Segments.back().Flags = SegmentFlags::Readable;
      for (auto &Section : I.Sections)
        if (Section.Name == ".rodata")
          Section.Flags = SegmentFlags::Readable;
      constexpr char Format[] = "SYMBOL(%s)=%lx\n";
      constexpr char Value[] = "text_begin";
      auto Data = I.Segments.back().Data.begin();
      std::copy_n(Format, sizeof(Format), Data);
      std::copy_n(Value, sizeof(Value), Data + 24);
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef Text) {
        const auto At = Text.rfind("vmcoreinfo_append_str(");
        ASSERT_NE(At, llvm::StringRef::npos);
        const auto Value = Text.substr(At).split(';').first.rsplit(',').second;
        EXPECT_EQ(Value.contains("text_") || Value.contains("unk_"), Matches)
            << Text.str();
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      });
    }
}

TEST(X86LinuxKernelSource, VariadicClonesKeepTheOriginalFormatSlot) {
  // Fill a spare register too. The saved register bank is not an
  // argument list, even when GCC makes the callee's format a constant.
  for (const bool Device : {false, true}) {
    std::vector<uint8_t> Code;
    if (Device)
      Code = {0xbf, 1, 0, 0, 0, 0xbe, 2, 0, 0, 0};
    const auto Format = Code.size() + 1;
    Code.insert(Code.end(), {uint8_t(Device ? 0xba : 0xbf), 0, 0, 0, 0,
                             uint8_t(Device ? 0xb9 : 0xbe), 7, 0, 0, 0});
    if (Device)
      Code.insert(Code.end(), {0x41, 0xb8, 9, 0, 0, 0});
    else
      Code.insert(Code.end(), {0xba, 9, 0, 0, 0});
    const auto Call = Entry + Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 4);
    I.Symbols.front().Size = Call + 6 - Entry;
    I.addSymbol(Device ? "devkmsg_emit.constprop.7"
                       : "test_can_verify_check.constprop.13",
                Call + 6, 1, true)
        .Origin = NameOrigin::Stated;
    auto &RO = I.Segments.back();
    RO.Flags = SegmentFlags::Readable;
    RO.Data[0] = '%';
    RO.Data[1] = 'd';
    llvm::support::endian::write32le(I.Segments.front().Data.data() + Format,
                                     SiteTable);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Addr == Call) {
            Found = true;
            EXPECT_TRUE(Op.ExactArguments);
            EXPECT_EQ(Op.NumInputs, Device ? 5u : 3u);
            EXPECT_EQ(Op.ExactPointerInputs, Device ? 4u : 1u);
            EXPECT_NE(Op.Output.Size, 0u);
          }
      EXPECT_TRUE(Found) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386EventWrapperChangesRegisterPrefixAtCall) {
  // BPF_CALL_5 uses two registers and eight stack words. The ordinary
  // function takes three registers and seven stack words. Its last
  // word is a callback, the preceding one is a numeric high half.
  for (bool Callback : {false, true}) {
    SCOPED_TRACE(Callback);
    // clang-format off
    std::vector<uint8_t> Code{
        0x68, 0, 0, 0, 0, 0x68, 0, 0, 0, 0,
        0x6a, 5, 0x6a, 4, 0x6a, 3, 0x6a, 2, 0x6a, 1,
        0x8b, 0x4c, 0x24, 44, // flags high word above the seven pushes
        0xe8, 4, 0, 0, 0, 0x83, 0xc4, 28, 0xc3};
    // clang-format on
    const auto Target = Entry + Code.size();
    llvm::support::endian::write32le(Code.data() + 1,
                                     Callback ? Target + 1 : 0);
    llvm::support::endian::write32le(Code.data() + 6, Target + 1);
    Code.insert(Code.end(), {0xc3, 0xc3});
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    auto &Owner = I.Symbols.front();
    Owner.Name = Callback ? "bpf_skb_event_output" : "bpf_event_output_data";
    Owner.Size = Target - Entry;
    Owner.Origin = NameOrigin::Stated;
    I.addSymbol("bpf_event_output", Target, 1, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("copy_context", Target + 1, 1, true).Origin =
        NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.I386Regparm, 2u);
      EXPECT_EQ(F.Params.size(), 10u);
      ASSERT_TRUE(F.ReturnType);
      EXPECT_EQ(F.ReturnType->Size, 8u) << C.str();
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), 10u) << C.str();
      unsigned Addresses = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::STORE && Op.Inputs[1].isConst() &&
              Op.Inputs[1].ConstVal == Target + 1 &&
              Op.Inputs[1].Provenance == ConstantAddressProvenance::CodeAddress)
            ++Addresses;
      EXPECT_EQ(Addresses, unsigned(Callback)) << C.str();
      EXPECT_EQ(C.contains("copy_context"), Callback) << C.str();
      EXPECT_TRUE(C.contains("regparm(2)")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, SmpCallRelocatesOnlyStatedCallbacks) {
  for (const bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    const auto A = Wide ? Arch::X64 : Arch::X86;
    // regparm: set up all three register arguments between the pushes.
    std::vector<uint8_t> Code;
    if (Wide)
      Code = {0x31, 0xff, 0xbe, 0,  0, 0, 0, 0x31, 0xd2, 0xb9, 1, 0, 0,
              0,    0x41, 0xb8, 17, 0, 0, 0, 0xe8, 1,    0,    0, 0, 0xc3};
    else {
      Code = {0x68, 0, 0, 0,    0,    0x31, 0xc0, 0xba, 0,
              0,    0, 0, 0x31, 0xc9, 0x6a, 1,    0xe8, 4,
              0,    0, 0, 0x83, 0xc4, 8,    0xc3};
      llvm::support::endian::write32le(Code.data() + 1, SiteData);
    }
    const auto Target = Entry + Code.size();
    llvm::support::endian::write32le(Code.data() + (Wide ? 3 : 8), Target + 1);
    Code.insert(Code.end(), {0xc3, 0xc3});
    auto I = linkedSiteImage(A, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = Target - Entry;
    I.addSymbol("on_each_cpu_cond_mask", Target, 1, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("per_cpu_work", Target + 1, 1, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("active_cpus", SiteData, 16, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      const auto At = Text.rfind("on_each_cpu_cond_mask(");
      ASSERT_NE(At, llvm::StringRef::npos) << Text.str();
      const auto Call = Text.substr(At).split(';').first;
      EXPECT_TRUE(Call.contains("per_cpu_work")) << Text.str();
      if (!Wide) {
        bool Stored = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::STORE && Op.Inputs[1].isConst() &&
                Op.Inputs[1].ConstVal == SiteData) {
              Stored = true;
              EXPECT_EQ(Op.Inputs[1].Provenance,
                        ConstantAddressProvenance::DataAddress);
            }
        EXPECT_TRUE(Stored) << Text.str();
      }
      EXPECT_EQ(Call.count(','), 4u) << Text.str();
      EXPECT_FALSE(Text.contains("no recovered"));
    });
  }
}

TEST(X86LinuxKernelSource, I386BitmapSearchRelocatesOnlyTheBuffer) {
  // lib/find_bit.c: only the first argument is a pointer. The bit
  // count in EDX may have the exact same bits.
  for (const auto *Name : {"_find_next_bit", "_find_next_zero_bit"}) {
    std::vector<uint8_t> Code = {0xb8, 0,    0,    0,    0, 0xba, 0, 0, 0,
                                 0,    0x31, 0xc9, 0xe8, 1, 0,    0, 0, 0xc3};
    llvm::support::endian::write32le(Code.data() + 1, SiteData);
    llvm::support::endian::write32le(Code.data() + 6, SiteData);
    const auto Target = Entry + Code.size();
    Code.push_back(0xc3);
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = Target - Entry;
    I.addSymbol(Name, Target, 1, true).Origin = NameOrigin::Stated;
    I.addSymbol("search_words", SiteData, 8, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.Opcode == NdOp::CALL) {
            Found = true;
            ASSERT_EQ(Op.NumInputs, 4u);
            EXPECT_EQ(Op.Inputs[1].Provenance,
                      ConstantAddressProvenance::DataAddress);
            EXPECT_NE(Op.Inputs[2].Provenance,
                      ConstantAddressProvenance::DataAddress);
          }
      EXPECT_TRUE(Found) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, AtomicNotifierHeadIsNotTheEvent) {
  for (auto A : {Arch::X86, Arch::X64}) {
    // Pass identical bits for the chain pointer and the event number.
    const bool Wide = A == Arch::X64;
    // clang-format off
    std::vector<uint8_t> Code{
        uint8_t(Wide ? 0xbf : 0xb8), 0, 0, 0, 0,
        uint8_t(Wide ? 0xbe : 0xba), 0, 0, 0, 0,
        0x31, uint8_t(Wide ? 0xd2 : 0xc9), 0xe8, 1, 0, 0, 0, 0xc3};
    // clang-format on
    llvm::support::endian::write32le(Code.data() + 1, SiteData);
    llvm::support::endian::write32le(Code.data() + 6, SiteData);
    const auto Target = Entry + Code.size();
    if (Wide)
      Code.insert(Code.end(),
                  {0x48, 0x8b, 0x07, 0x48, 0x01, 0xf0, 0x48, 0x01, 0xd0, 0xc3});
    else
      Code.insert(Code.end(), {0x8b, 0x00, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
    const auto Size = Entry + Code.size() - Target;
    auto I = linkedSiteImage(A, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = Target - Entry;
    I.addSymbol("atomic_notifier_call_chain", Target, Size, true).Origin =
        NameOrigin::Stated;
    // A zero-sized alias may precede the actual head in the symbol table.
    I.addSymbol("key", SiteData, 0, false).Origin = NameOrigin::Stated;
    I.addSymbol("chain", SiteData, 16, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.Opcode == NdOp::CALL) {
            Found = true;
            ASSERT_EQ(Op.NumInputs, 4u) << C.str();
            EXPECT_EQ(Op.Inputs[1].Provenance,
                      ConstantAddressProvenance::DataAddress)
                << C.str();
            EXPECT_NE(Op.Inputs[2].Provenance,
                      ConstantAddressProvenance::DataAddress);
          }
      EXPECT_TRUE(Found) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386SmpCleanupDoesNotReturnWait) {
  // The caller discards wait and mask with pop eax; pop edx. This is
  // not a result of the Xen hooks. Do not guess for an untyped caller.
  for (const auto *Name :
       {"xen_arch_suspend", "xen_arch_resume", "return_wait"}) {
    std::vector<uint8_t> Code = {0x68, 0, 0, 0, 0,    0x31, 0xc0, 0xba,
                                 0,    0, 0, 0, 0x31, 0xc9, 0x6a, 1,
                                 0xe8, 3, 0, 0, 0,    0x58, 0x5a, 0xc3};
    const auto Target = Entry + Code.size();
    llvm::support::endian::write32le(Code.data() + 1, SiteData);
    llvm::support::endian::write32le(Code.data() + 8, Target + 1);
    Code.insert(Code.end(), {0xc3, 0xc3});
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Name = Name;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = Target - Entry;
    I.addSymbol("on_each_cpu_cond_mask", Target, 1, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("notify", Target + 1, 1, true).Origin = NameOrigin::Stated;
    I.addSymbol("active_cpus", SiteData, 16, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef Text) {
      EXPECT_EQ(Text.contains("void " + std::string(Name) + "("),
                llvm::StringRef(Name) != "return_wait")
          << Text.str();
      EXPECT_TRUE(Text.contains("on_each_cpu_cond_mask("));
    });
  }
}

TEST(X86LinuxKernelSource, MachineLogCloneRequiresAnUnusedInput) {
  for (bool Forward : {false, true}) {
    // The clone reads a fixed input via RIP. Only a full overwrite of
    // RDI before any read proves that the original pointer was elided.
    std::vector<uint8_t> Code = {0xbf, 7, 0, 0, 0, 0xe8, 1, 0, 0, 0, 0xc3};
    const auto Target = Entry + Code.size();
    Code.insert(Code.end(), {0x8b, 0x35, 0, 0, 0, 0});
    llvm::support::endian::write32le(Code.data() + 13, SiteData - Target - 6);
    if (Forward)
      Code.insert(Code.end(), {0x89, 0xfa}); // mov edx, edi
    Code.insert(Code.end(), {0x48, 0x89, 0xe7, 0x89, 0xf0, 0xc3});
    const auto Bytes = Entry + Code.size() - Target;
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = Target - Entry;
    I.addSymbol("convert_log.constprop.7", Target, Bytes, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("g_mi", SiteData, 16, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Addr == Entry + 5) {
            Found = true;
            EXPECT_EQ(bool(Op.IntegerCallSignature), !Forward);
            if (!Forward) {
              EXPECT_EQ(Op.NumInputs, 1u);
              EXPECT_EQ(Op.Output.Size, 4u);
            }
          }
      EXPECT_TRUE(Found) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, IpFormatterExcludesScratchRegister) {
  for (const char *Name : {"ip4_addr_string_sa", "ip6_addr_string_sa"}) {
    // Set all six SysV argument registers, including a nonzero R9.
    std::vector<uint8_t> Code = {0xbf, 1, 0, 0, 0,    0xbe, 2, 0, 0, 0,    0xba,
                                 3,    0, 0, 0, 0xb9, 4,    0, 0, 0, 0x41, 0xb8,
                                 5,    0, 0, 0, 0x41, 0xb9, 6, 0, 0, 0};
    const auto Call = Entry + Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Size = Call + 6 - Entry;
    I.addSymbol(Name, Call + 6, 1, true).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Addr == Call) {
            Found = true;
            EXPECT_EQ(Op.NumInputs, 6u);
            EXPECT_EQ(Op.Output.Size, 8u);
          }
      EXPECT_TRUE(Found) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, StackFormatKeepsTheWholeArgumentList) {
  // One pointer and six conversions: the last is a stack argument.
  auto I = linkedSiteImage(Arch::X64,
                           {0x6a, 6,    0xbf, 0, 0, 0, 0,    0xbe, 1,   0, 0,
                            0,    0xba, 2,    0, 0, 0, 0xb9, 3,    0,   0, 0,
                            0x41, 0xb8, 4,    0, 0, 0, 0x41, 0xb9, 5,   0, 0,
                            0,    0xe8, 2,    0, 0, 0, 0x59, 0xc3, 0xc3},
                           ".rodata", 16);
  llvm::support::endian::write32le(I.Segments.front().Data.data() + 3,
                                   SiteTable);
  I.Symbols.front().Size = 41;
  I.addSymbol("_printk", Entry + 41, 1, true).Origin = NameOrigin::Stated;
  I.Segments.back().Flags = SegmentFlags::Readable;
  constexpr char Format[] = "%u%u%u%u%u%u";
  std::copy_n(Format, sizeof(Format), I.Segments.back().Data.begin());
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    const auto At = Text.rfind("_printk(");
    ASSERT_NE(At, llvm::StringRef::npos) << Text.str();
    auto Call = Text.substr(At).split(';').first;
    EXPECT_EQ(Call.count(','), 6u) << Text.str();
    EXPECT_TRUE(Call.contains("%u%u%u%u%u%u")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ColdLoopKeepsUnrelatedPreservedEntryRegisters) {
  // Only a preserved ESI feeds the message. The synthetic preheader
  // must not insert a new formal before the inherited frame.
  auto I = linkedSiteImage(
      Arch::X86, {0x55, 0x89, 0xe5, 0x56, 0x89, 0xc6, 0xeb, 0,    0x56, 0x68,
                  0,    0,    0,    0, // push esi; push format
                  0xe8, 13,   0,    0,    0,    0x83, 0xc4, 8,    0x8b, 0x75,
                  0xfc, 0x85, 0xc0, 0x75, 0xeb, 0x5e, 0xc9, 0xc3, 0xc3},
      ".rodata", 8);
  llvm::support::endian::write32le(I.Segments.front().Data.data() + 10,
                                   SiteTable);
  I.Symbols.front().Name = "owner";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = 8;
  I.Entry = Entry + 8;
  I.addSymbol("owner.cold", I.Entry, 24, true).Origin = NameOrigin::Stated;
  I.addSymbol("_printk", Entry + 32, 1, true).Origin = NameOrigin::Stated;
  I.Segments.back().Flags = SegmentFlags::Readable;
  constexpr char Format[] = "%s";
  std::copy_n(Format, sizeof(Format), I.Segments.back().Data.begin());
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    ASSERT_EQ(F.CallInfos.front().Args.size(), 2u);
    EXPECT_FALSE(C.contains("no recovered")) << C.str();
    ASSERT_EQ(F.Params.size(), 1u) << C.str();
    EXPECT_EQ(F.Params.back().RegOff, x86reg::RBP);
  });
}

TEST(X86LinuxKernelSource, I386LoggerOnlyConsumesProvedIncomingWords) {
  // The wrapper gets three regparm inputs and a stack word. It passes
  // that word, ECX, EDX and a field of *EAX to a cdecl logger. With the
  // shorter format the register pushes are outside the argument list.
  for (bool Full : {true, false}) {
    SCOPED_TRACE(Full);
    auto I = linkedSiteImage(Arch::X86,
                             {0xff, 0x30, 0x52, 0x51, 0xff, 0x74, 0x24, 0x10,
                              0x68, 0,    0,    0,    0,    0xe8, 4,    0,
                              0,    0,    0x83, 0xc4, 0x14, 0xc3, 0xc3},
                             ".rodata", 16);
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 9,
                                     SiteTable);
    I.Symbols.front().Size = 22;
    I.addSymbol("_printk", Entry + 22, 1, true).Origin = NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    llvm::StringRef Format = Full ? "%s%px%u%u" : "%s";
    std::copy(Format.begin(), Format.end(), I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      auto Has = [&](uint64_t R) {
        return llvm::any_of(F.Params, [=](const MedVar &P) {
          return P.RegOff == R && P.Id >= 0;
        });
      };
      EXPECT_EQ(Has(x86reg::RDX), Full) << C.str();
      EXPECT_EQ(Has(x86reg::RCX), Full) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), Full ? 5u : 2u) << C.str();
      if (Full) {
        EXPECT_EQ(Args[2].RegOff, x86reg::RCX) << C.str();
        EXPECT_EQ(Args[3].RegOff, x86reg::RDX) << C.str();
        EXPECT_FALSE(C.contains("__entry")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, ScheduledSystemReadKeepsPushedCdeclArguments) {
  // push 37; push fmt; mov %dr2,%ebx; mov %cr3,%ecx; call _printk.
  auto I = linkedSiteImage(
      Arch::X86, {0x6a, 37,   0x68, 0, 0, 0, 0,    0x0f, 0x21, 0xd3, 0x0f, 0x20,
                  0xd9, 0xe8, 4,    0, 0, 0, 0x83, 0xc4, 8,    0xc3, 0xc3},
      ".rodata", 4);
  I.Symbols.front().Size = 22;
  I.addSymbol("_printk", Entry + 22, 1, true).Origin = NameOrigin::Stated;
  llvm::support::endian::write32le(I.Segments.front().Data.data() + 3,
                                   SiteTable);
  I.Segments.back().Flags = SegmentFlags::Readable;
  I.Segments.back().Data[0] = '%';
  I.Segments.back().Data[1] = 'd';
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    ASSERT_EQ(CI.Args.size(), 2u) << Text.str();
    EXPECT_EQ(CI.Args[0].ConstVal, SiteTable);
    EXPECT_EQ(CI.Args[1].ConstVal, 37u);
    EXPECT_TRUE(Text.contains("%%dr2")) << Text.str();
    EXPECT_TRUE(Text.contains("%%cr3")) << Text.str();
    EXPECT_FALSE(Text.contains("_printk()")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, I386LinkedDescriptorRelocatesOnlyThePointer) {
  // The same word is a descriptor and the value printed as %x.
  auto I = linkedSiteImage(
      Arch::X86, {0x68, 0, 0,    0, 0, 0x68, 0, 0,    0,    0,  0x68, 0,   0,
                  0,    0, 0xe8, 4, 0, 0,    0, 0x83, 0xc4, 12, 0xc3, 0xc3},
      ".rodata", 16);
  auto *Code = I.Segments.front().Data.data();
  llvm::support::endian::write32le(Code + 1, SiteData);
  llvm::support::endian::write32le(Code + 6, SiteTable);
  llvm::support::endian::write32le(Code + 11, SiteData);
  I.Symbols.front().Size = 24;
  I.addSymbol("__dynamic_pr_debug", Entry + 24, 1, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("descriptor", SiteData, 16, false).Origin = NameOrigin::Stated;
  for (auto &S : I.Sections)
    if (S.Name == ".rodata")
      S.Flags = SegmentFlags::Readable;
  llvm::copy(llvm::StringRef("%x"), I.Segments.back().Data.begin());
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos[0].Args;
    ASSERT_EQ(Args.size(), 3u) << C.str();
    EXPECT_EQ(Args[0].Provenance, ConstantAddressProvenance::DataAddress);
    EXPECT_NE(Args[2].Provenance, ConstantAddressProvenance::DataAddress);
    EXPECT_TRUE(C.contains("descriptor") || C.contains("(uintptr_t)(unk_"))
        << C.str();
  });
}

TEST(X86LinuxKernelSource, I386SelectedLoggerKeepsStackCursorAndWideTail) {
  for (bool FirstAnonymous : {false, true}) {
    SCOPED_TRACE(FirstAnonymous);
    // Caller pushes a high word, a low word and the format. The wrapper
    // passes &stack[2] to vprintk. An address of the named word is not
    // the start of a va_list, even at a known logger.
    auto I = linkedSiteImage(
        Arch::X86,
        {0x6a, 2,    0x6a, 1,    0x68, 0,
         0,    0,    0,    0xe8, 4,    0,
         0,    0,    0x83, 0xc4, 12,   0xc3,
         0x55, 0x89, 0xe5, 0x8d, 0x45, uint8_t(FirstAnonymous ? 12 : 8),
         0x50, 0xff, 0x75, 8,    0xe8, 2,
         0,    0,    0,    0xc9, 0xc3, 0x8b,
         0x44, 0x24, 4,    0x03, 0x44, 0x24,
         8,    0xc3},
        ".rodata", 16);
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 5,
                                     SiteTable);
    I.Symbols.front().Size = 18;
    I.addSymbol("_printk", Entry + 18, 17, true).Origin = NameOrigin::Stated;
    I.addSymbol("vprintk", Entry + 35, 9, true).Origin = NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    llvm::copy(llvm::StringRef("%llx"), I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_EQ(C.contains("__builtin_va_start("), FirstAnonymous)
              << C.str();
          EXPECT_EQ(C.contains("__builtin_va_end("), FirstAnonymous) << C.str();
          if (!FirstAnonymous)
            return;
          ASSERT_EQ(F.CallInfos.size(), 1u);
          ASSERT_EQ(F.CallInfos[0].Args.size(), 3u) << C.str();
          EXPECT_TRUE(C.contains("regparm(0)")) << C.str();
          EXPECT_TRUE(C.contains("...")) << C.str();
          EXPECT_TRUE(C.contains("%llx")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Entry + 18);
  }
}

TEST(X86LinuxKernelSource, I386RegparmFormatterTakesThePushedListByValue) {
  enum class Input { First, Second, Other, WrongFormat };
  for (auto P :
       {Input::First, Input::Second, Input::Other, Input::WrongFormat}) {
    SCOPED_TRACE(static_cast<int>(P));
    // The caller passes two cdecl words. The wrapper pushes &stack[2],
    // then calls the regparm(3) formatter with buf, size, fmt, args.
    const uint8_t Cursor = P == Input::Second ? 16 : 12;
    const uint8_t Format = P == Input::WrongFormat ? 12 : 8;
    std::vector<uint8_t> Bytes = {
        0x68, 0,    0,      0,    0,    0x68,
        0,    0,    0,      0, // push detail; push fmt
        0xe8, 4,    0,      0,    0,    0x83,
        0xc4, 8,    0xc3,                       // call; add esp,8; ret
        0x55, 0x89, 0xe5,   0x8d, 0x45, Cursor, // lea eax,[ebp+cursor]
        0xba, 16,   0,      0,    0,    0x50,
        0x8b, 0x4d, Format, // size, list, format
        0xb8, 0,    0,      0,    0,    0xe8,
        23,   0,    0,      0,    0x5a, // buffer; call; pop
        0x85, 0xc0, 0x74,   16,         // skip trim on empty
        0x80, 0xb8, 0,      0,    0,    0,
        10,   0x75, 7, // cmp [eax+buf-1],10; jne
        0xc6, 0x80, 0,      0,    0,    0,
        0,    0xc9, 0xc3, // clear; leave; ret
        0x01, 0xd0, 0x01,   0xc8, 0x03, 0x44,
        0x24, 4,    0xc3}; // four inputs
    auto I = linkedSiteImage(Arch::X86, std::move(Bytes), ".rodata", 16);
    auto *Code = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Code + 1, SiteTable + 3);
    llvm::support::endian::write32le(Code + 6, SiteTable);
    llvm::support::endian::write32le(Code + 35, SiteData);
    llvm::support::endian::write32le(Code + 51, SiteData - 1);
    llvm::support::endian::write32le(Code + 60, SiteData - 1);
    I.Symbols.front().Size = 19;
    I.addSymbol("_printk", Entry + 19, 48, true).Origin = NameOrigin::Stated;
    I.addSymbol(P == Input::Other ? "other" : "vscnprintf", Entry + 67, 9, true)
        .Origin = NameOrigin::Stated;
    I.addSymbol("message", SiteData, 16, false).Origin = NameOrigin::Stated;
    auto &Strings = I.Segments.back();
    Strings.Flags = SegmentFlags::Readable;
    Strings.Size = Strings.FileSz = 16;
    Strings.Data.resize(16);
    llvm::copy(llvm::StringRef("%s\0detail", 9), Strings.Data.begin());
    // Separate objects: buf - 1 must not anchor the byte access at a
    // different object after relocation.
    Segment Message;
    Message.VA = SiteData - 16;
    Message.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Message.Size = Message.FileSz = 32;
    Message.Data.resize(32);
    I.Segments.push_back(std::move(Message));
    I.addSymbol("previous_data", SiteData - 16, 16, false).Origin =
        NameOrigin::Stated;
    for (auto &S : I.Sections) {
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
      if (S.Name == ".data") {
        S.VA = SiteData - 16;
        S.Size = S.FileSz = 32;
      }
    }
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &, llvm::StringRef C) {
          const bool Valid = P == Input::First;
          EXPECT_EQ(C.contains("__builtin_va_start("), Valid) << C.str();
          EXPECT_EQ(C.contains("__builtin_va_end("), Valid) << C.str();
          if (!Valid)
            return;
          EXPECT_TRUE(C.contains("...")) << C.str();
          EXPECT_TRUE(C.contains("detail")) << C.str();
          EXPECT_FALSE(C.contains("previous_data")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Entry + 19);
  }
}

TEST(X86LinuxKernelSource, I386CallbackPrefixPrecedesPushedTail) {
  for (bool HasWord : {false, true}) {
    SCOPED_TRACE(HasWord);
    // A nonvolatile dispatch register is not an argument. The saved
    // owner above the one pushed word must not be appended after it.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55,
                    0x89,
                    0xe5,
                    0x53,
                    0x83,
                    0xec,
                    4,
                    0x8b,
                    0x58,
                    4,
                    0x8b,
                    0x40,
                    8,
                    0xba,
                    2,
                    0,
                    0,
                    0,
                    uint8_t(HasWord ? 0x6a : 0x66),
                    uint8_t(HasWord ? 4 : 0x90),
                    0xb9,
                    3,
                    0,
                    0,
                    0,
                    0x89,
                    0x5d,
                    0xf8,
                    0xe8,
                    6,
                    0,
                    0,
                    0,
                    0x8b,
                    0x5d,
                    0xfc,
                    0xc9,
                    0xc3,
                    0x90,
                    0xe8,
                    1,
                    0,
                    0,
                    0,
                    0xcc,
                    0x89,
                    0x1c,
                    0x24,
                    0xc3});
    I.Symbols.front().Size = 38;
    I.Symbols.front().Name = "nvmem_access_with_keepouts";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("dispatch", Entry + 39, 10, true);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &Call = F.CallInfos.front();
      ASSERT_TRUE(Call.IsIndirect);
      EXPECT_EQ(Call.IntegerRegisterArgCount == 3, HasWord) << C.str();
      if (!HasWord)
        return;
      ASSERT_EQ(Call.Args.size(), 4u) << C.str();
      ASSERT_TRUE(Call.SourceCalleeType);
      ASSERT_EQ(Call.StackArgumentOffsets.size(), 1u);
      EXPECT_EQ(Call.StackArgumentOffsets.front(), 0);
      EXPECT_FALSE(C.contains("(*)()")) << C.str();
      EXPECT_TRUE(C.contains(", 2, 3, ")) << C.str();
      EXPECT_TRUE(C.contains(", 3, 4)") || C.contains(" = 4;")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, CdeclWideFormatExcludesAdjacentSpill) {
  // The final argument doubles as a spill above the pushed words.
  // Each ll conversion consumes *two* words without i386 padding.
  for (bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    auto I = linkedSiteImage(
        Arch::X86,
        {0x6a, 5, 0x6a, 5,    0x6a, 4, 0x6a, 3, 0x6a, 2,    0x6a, 1,    0x68, 0,
         0,    0, 0,    0xe8, 4,    0, 0,    0, 0x83, 0xc4, 28,   0xc3, 0xc3},
        ".rodata", 16);
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 13,
                                     SiteTable);
    I.Symbols.front().Size = 26;
    I.addSymbol("_printk", Entry + 26, 1, true).Origin = NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    const llvm::StringRef Format = Wide ? "%llx%llx%d" : "%lx%lx%d";
    llvm::copy(Format, I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), Wide ? 6u : 4u) << C.str();
      for (size_t K = 1; K != Args.size(); ++K) {
        ASSERT_TRUE(Args[K].isConst()) << C.str();
        EXPECT_EQ(Args[K].ConstVal, K) << C.str();
      }
      const auto At = C.rfind("_printk(");
      ASSERT_NE(At, llvm::StringRef::npos) << C.str();
      EXPECT_EQ(C.substr(At).split(';').first.count(','), Args.size() - 1)
          << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, CdeclFormatJoinRequiresEqualArity) {
  for (bool More : {false, true}) {
    // Push one word above the conditional format. Only if *both*
    // literals take no extra arguments can it be excluded as a local.
    std::vector<uint8_t> Code{0x6a, 0x17, 0x85, 0xc0, 0x74, 7,    0x68,
                              0,    0,    0,    0,    0xeb, 5,    0x68,
                              0,    0,    0,    0,    0xe8, 4,    0,
                              0,    0,    0x83, 0xc4, 8,    0xc3, 0xc3};
    llvm::support::endian::write32le(Code.data() + 7, SiteTable);
    llvm::support::endian::write32le(Code.data() + 14, SiteTable + 2);
    const auto Target = Code.size() - 1;
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    I.Symbols.front().Size = Target;
    I.addSymbol("acpi_info", Entry + Target, 1, true).Origin =
        NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    auto &Data = I.Segments.back().Data;
    Data[0] = 'a';
    Data[2] = More ? '%' : 'b';
    Data[3] = 'u';
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      ASSERT_EQ(Call.Args.size(), More ? 2u : 1u) << C.str();
      EXPECT_FALSE(Call.Args.front().isConst());
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, CdeclFormatProvesIncomingAndJoinedWords) {
  for (bool Split : {false, true}) {
    SCOPED_TRACE(Split);
    // Either push an inherited ESI or choose the first anonymous argument
    // on two distinct incoming edges before the common format push.
    std::vector<uint8_t> B;
    if (Split)
      B = {0x85, 0xc0, 0x74, 4, 0x6a, 7, 0xeb, 2, 0x6a, 11};
    else
      B = {0x56};
    const auto Format = B.size();
    B.insert(B.end(),
             {0x68, 0, 0, 0, 0, 0xe8, 4, 0, 0, 0, 0x83, 0xc4, 8, 0xc3, 0xc3});
    llvm::support::endian::write32le(B.data() + Format + 1, SiteTable);
    const size_t Target = B.size() - 1;
    auto I = linkedSiteImage(Arch::X86, std::move(B), ".rodata", 4);
    I.Symbols.front().Size = Target;
    I.addSymbol("acpi_info", Entry + Target, 1, true).Origin =
        NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    I.Segments.back().Data[0] = '%';
    I.Segments.back().Data[1] = 'u';
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(CI.VarArgFixedCount, 1);
      ASSERT_EQ(CI.Args.size(), 2u) << Text.str();
      EXPECT_EQ(CI.Args[0].ConstVal, SiteTable);
      EXPECT_FALSE(CI.Args[1].isConst());
      EXPECT_NE(CI.Args[1].Kind, MedVar::Unspecified);
      if (!Split)
        EXPECT_EQ(CI.Args[1].RegOff, x86reg::RSI);
      else {
        EXPECT_TRUE(Text.contains("7")) << Text.str();
        EXPECT_TRUE(Text.contains("11") || Text.contains("0xB")) << Text.str();
      }
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, RequiredCdeclWordIsNotAPrologueSave) {
  // Save EBX, then push fmt, the inherited device in ESI, and the
  // descriptor. The caller pops exactly the three cdecl arguments.
  auto I = linkedSiteImage(Arch::X86, {0x53, 0x68, 0,    0,    0,    0,   0x56,
                                       0x6a, 7,    0xe8, 5,    0,    0,   0,
                                       0x83, 0xc4, 12,   0x5b, 0xc3, 0xc3},
                           ".rodata", 4);
  I.Symbols.front().Size = 19;
  I.addSymbol("__dynamic_dev_dbg", Entry + 19, 1, true).Origin =
      NameOrigin::Stated;
  llvm::support::endian::write32le(I.Segments.front().Data.data() + 2,
                                   SiteTable);
  I.Segments.back().Flags = SegmentFlags::Readable;
  I.Segments.back().Data[0] = 'x';
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    ASSERT_EQ(CI.Args.size(), 3u) << Text.str();
    EXPECT_EQ(CI.Args[0].ConstVal, 7u);
    EXPECT_EQ(CI.Args[1].RegOff, x86reg::RSI);
    EXPECT_EQ(CI.Args[2].ConstVal, SiteTable);
    EXPECT_EQ(CI.VarArgFixedCount, 3);
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ELFLeadingUnderscoresDistinguishRoutines) {
  for (auto A : {Arch::X64, Arch::X86}) {
    auto I =
        image(A, BinaryFormat::ELF, {0xe8, 1, 0, 0, 0, 0xc3, 0x31, 0xc0, 0xc3});
    I.Symbols.front().Name = "__sample_lookup";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 6;
    I.addSymbol("_sample_lookup", Entry + 6, 3, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
      // LLVMC also writes a forward declaration for the caller. Only
      // count the distinct, single-underscore callee's declaration and call.
      const auto Caller = Text.count("__sample_lookup(");
      EXPECT_NE(Caller, 0u);
      EXPECT_EQ(Text.count("_sample_lookup(") - Caller, 2u) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, OmittedPairResultKeepsNarrowAndScalarViews) {
  // The helper writes both return registers. The first call stores only
  // RAX, the second both words and the last only the low half of RDX.
  // Their declarations must agree even if the first call reads less.
  std::vector<uint8_t> Code = {0x53, 0x48, 0x89, 0xfb};
  std::vector<size_t> Calls;
  for (uint8_t N : {0, 1, 2}) {
    Code.insert(Code.end(), {0x48, 0x89, 0xdf, 0xbe, 2, 0, 0, 0, 0xe8});
    Calls.push_back(Code.size());
    Code.insert(Code.end(), {0, 0, 0, 0, 0x48, 0x89, 0x43, uint8_t(16 * N)});
    if (N == 1)
      Code.insert(Code.end(), {0x48, 0x89, 0x53, 24});
    if (N == 2)
      Code.insert(Code.end(), {0x89, 0x53, 40});
  }
  Code.insert(Code.end(), {0x5b, 0xc3});
  const size_t Target = Code.size();
  for (size_t At : Calls)
    llvm::support::endian::write32le(Code.data() + At, Target - At - 4);
  // Write through the input so the scalar call cannot be folded away.
  // Write EDX before EAX and return via a separate block: looking for
  // the last return-register assignment alone loses the high word.
  Code.insert(Code.end(),
              {0x89, 0x77, 48, 0x89, 0xf2, 0x89, 0xf8, 0xeb, 1, 0x90, 0xc3});
  auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
  I.Symbols.front().Size = Target;
  I.addSymbol("make_words", Entry + Target, 11, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    unsigned Seen = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ++Seen;
          EXPECT_EQ(Op.Output.Size, 16u) << Text.str();
        }
    EXPECT_EQ(Seen, 3u);
    EXPECT_EQ(Text.count("make_words("), 4u) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, OmittedPairUsesEaxAndRdxThenRdxAlone) {
  // A timespec-like pair: keep just the low half of the seconds, then
  // use only the nanoseconds of a second call. Neither reads all of RAX.
  // clang-format off
  std::vector<uint8_t> Code{
      0x53, 0x48, 0x89, 0xfb, 0xe8, 0, 0, 0, 0, // save pointer; call
      0x48, 0x89, 0x53, 8, 0x0f, 0xc8, 0x89, 0x03, // rdx, bswap eax
      0x48, 0x89, 0xdf, 0xe8, 0, 0, 0, 0,
      0x48, 0x89, 0x53, 16, 0x31, 0xc0, 0x5b, 0xc3}; // rdx; return 0
  const auto Target = Code.size();
  Code.insert(Code.end(), {0x48, 0x8b, 0x07, 0x48, 0x8b, 0x57, 8, 0xc3});
  // clang-format on
  llvm::support::endian::write32le(Code.data() + 5, Target - 9);
  llvm::support::endian::write32le(Code.data() + 21, Target - 25);
  auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
  I.Symbols.front().Size = Target;
  I.addSymbol("read_pair", Entry + Target, 8, true).Origin = NameOrigin::Stated;
  for (va_t Selected : {InvalidVA, Entry + Target})
    checkKernelProjection(
        I,
        [](const MedFunc &F, llvm::StringRef Text) {
          unsigned Seen = 0;
          for (const auto &B : F.Blocks)
            for (const auto &Op : B.Ops)
              if (Op.Opcode == NdOp::CALL) {
                ++Seen;
                EXPECT_EQ(Op.Output.Size, 16u) << Text.str();
              }
          EXPECT_EQ(Seen, 2u);
          EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
        },
        Selected);
}

TEST(X86LinuxKernelSource, OmittedPairRequiresAWriteOnEveryExit) {
  // The first call reads only RAX. The second reads both words, but the
  // callee skips the write of EDX on one path. No pair is proven.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x53, 0x48, 0x89, 0xfb, 0xe8, 16,   0,    0,  0,    0x48,
                  0x89, 0x03, 0x48, 0x89, 0xdf, 0xe8, 5,    0,  0,    0,
                  0x48, 0x01, 0xd0, 0x5b, 0xc3, 0x89, 0x77, 48, 0x89, 0xf8,
                  0x85, 0xf6, 0x74, 2,    0x89, 0xf2, 0xc3});
  I.Symbols.front().Size = 25;
  I.addSymbol("partial_words", Entry + 25, 12, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef) {
    unsigned Calls = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL && Calls++ == 0) {
          EXPECT_FALSE(Op.RegisterReturnFields);
          EXPECT_EQ(Op.Output.Size, 8u);
        }
    EXPECT_EQ(Calls, 2u);
  });
}

TEST(X86LinuxKernelSource, ImageRoutineDoesNotUseHeaderArity) {
  // A three-word image routine shares a name with a two-argument host
  // function. The caller passes a pointer as the third operand.
  auto I =
      image(Arch::X64, BinaryFormat::ELF,
            {0x48, 0x89, 0xfa, 0xbe, 2, 0, 0,    0,    0xbf, 1,    0,    0,
             0,    0xe8, 1,    0,    0, 0, 0xc3, 0x89, 0x32, 0x89, 0xf8, 0xc3});
  I.Symbols.front().Size = 19;
  I.addSymbol("getrusage", Entry + 19, 5, true).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    const auto At = Text.rfind("getrusage_");
    ASSERT_NE(At, llvm::StringRef::npos) << Text.str();
    const auto Call = Text.substr(At).split(';').first;
    EXPECT_EQ(Call.count(','), 2u) << Text.str();
  });
}

TEST(X86LinuxKernelSource, ImageCpuidNameDoesNotExpandTheHeaderMacro) {
  auto I = image(Arch::X64, BinaryFormat::ELF, {0x31, 0xc0, 0x0f, 0xa2, 0xc3});
  I.Symbols.front().Name = "__cpuid";
  I.Symbols.front().Origin = NameOrigin::Stated;
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("__cpuid_" + llvm::utohexstr(Entry) + "("))
        << Text.str();
    EXPECT_FALSE(Text.contains("__cpuid(void)")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, DeviceLoggingBindsOnlyTheLiteralFormatInputs) {
  using llvm::support::endian::write32le;
  struct Example {
    const char *Name;
    unsigned Prefix;
  };
  constexpr Example Cases[] = {{"__warn_printk", 1},
                               {"panic_show_mem", 1},
                               {"_dev_info", 2},
                               {"trace_seq_printf", 2},
                               {"_dev_notice", 2},
                               {"seq_printf", 2},
                               {"__dynamic_pr_debug", 2},
                               {"netdev_err", 2},
                               {"__dynamic_dev_dbg", 3},
                               {"__dynamic_netdev_dbg", 3},
                               {"_dev_printk", 3},
                               {"netdev_printk", 3},
                               {"__acpi_handle_debug", 3},
                               {"acpi_handle_printk", 3},
                               {"trace_event_printf", 2},
                               {"vmcoreinfo_append_str", 1},
                               {"acpi_os_printf", 1},
                               {"audit_log_format", 2},
                               {"bpf_log", 2},
                               {"SEQ_printf", 2},
                               {"rdt_last_cmd_printf", 1},
                               {"early_printk", 1},
                               {"tomoyo_io_printf", 2},
                               {"btf_verifier_log", 2},
                               {"__btf_verifier_log", 2},
                               {"__blk_trace_note_message", 3},
                               {"_ldm_printk", 3}};
  for (const auto &[Name, Prefix] : Cases) {
    SCOPED_TRACE(Name);
    // Fill one more argument register than the literal format consumes.
    // The fixed parameters end in fmt, regardless of the result type.
    std::vector<uint8_t> Code;
    const uint8_t Mov[] = {0xbf, 0xbe, 0xba, 0xb9}; // edi, esi, edx, ecx
    for (unsigned I = 0; I < Prefix - 1; ++I)
      Code.insert(Code.end(), {Mov[I], uint8_t(4 + I), 0, 0, 0});
    const auto Offset = Code.size() + 1;
    Code.insert(Code.end(),
                {Mov[Prefix - 1], 0, 0, 0, 0, Mov[Prefix], 7, 0, 0, 0});
    if (Prefix == 3)
      Code.insert(Code.end(), {0x41, 0xb8, 9, 0, 0, 0});
    else
      Code.insert(Code.end(), {Mov[Prefix + 1], 9, 0, 0, 0});
    const auto Call = Entry + Code.size();
    Code.insert(Code.end(), {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 4);
    I.Symbols.front().Size = Call + 6 - Entry;
    I.addSymbol(Name, Call + 6, 1, true).Origin = NameOrigin::Stated;
    auto &RO = I.Segments.back();
    RO.Flags = SegmentFlags::Readable;
    RO.Data[0] = '%';
    RO.Data[1] = 'd';
    write32le(I.Segments.front().Data.data() + Offset, SiteTable);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Addr == Call) {
            Found = true;
            EXPECT_TRUE(Op.ExactArguments) << Text.str();
            EXPECT_EQ(Op.NumInputs, Prefix + 2) << Text.str();
            EXPECT_EQ(Op.Output.Size, 0u);
            EXPECT_EQ(Op.Output.Id, -1);
          }
      EXPECT_TRUE(Found);
      if (!F.CallInfos.empty()) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        EXPECT_EQ(F.CallInfos.front().TargetAddr, Call + 6);
        EXPECT_EQ(F.CallInfos.front().VarArgFixedCount,
                  static_cast<int>(Prefix));
        EXPECT_EQ(F.CallInfos.front().Args.size(), Prefix + 1) << Text.str();
      }
      EXPECT_FALSE(Text.contains("= " + std::string(Name) + "(")) << Text.str();
      EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, ColdNameDoesNotAuthorizeInliningACall) {
  // Even an exact parent and .cold name pair cannot absorb a CALL.
  auto I = linkedSiteImage(
      Arch::X64, {0xe8, 1, 0, 0, 0, 0xc3, 0x0f, 0x0b, 0xc3}, "__bug_table", 12);
  I.Symbols.front().Name = "foo";
  I.Symbols.front().Size = 6;
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.addSymbol("foo.cold", Entry + 6, 3, true).Origin = NameOrigin::Stated;
  bugRecord(I, 0, Entry + 6, true, 1);
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 0u);
    EXPECT_FALSE(Text.contains("__bug_table"));
    bool Called = false;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        Called |= Op.Opcode == NdOp::CALL && Op.Addr == Entry && Op.NumInputs &&
                  Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Entry + 6;
    EXPECT_TRUE(Called);
  });
}

TEST(X86LinuxKernelSource, SelectedVoidDefinitionUsesTheBoundRegisterPrefix) {
  // A scratch R8 move before WARN is not evidence of five parameters.
  // An optimized-out first argument is still part of the declared ABI.
  for (bool HasArg : {false, true}) {
    auto I = linkedSiteImage(Arch::X64, {0x45, 0x89, 0xc0, 0x0f, 0x0b, 0xc3},
                             "__bug_table", 12);
    auto &S = I.Symbols.front();
    S.Name = HasArg ? "exit_to_user_mode_prepare" : "fpregs_mark_activate";
    S.Origin = NameOrigin::Stated;
    S.Size = 6;
    bugRecord(I, 0, Entry + 3, true, 1);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_TRUE(F.ExactRegisterParameters);
      EXPECT_EQ(F.Params.size(), HasArg ? 1u : 0u) << Text.str();
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxWarn), 1u);
      EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, IncomingParameterComparedWithCallStackBoundary) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Reverse : {false, true})
      for (bool Adjust : {false, true}) {
        SCOPED_TRACE(unsigned(A));
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(Adjust);
        // A push before CMP changes the boundary. Never substitute the
        // original incoming SP for the new version.
        std::vector<uint8_t> Code;
        if (Adjust)
          Code.push_back(0x53);
        if (A == Arch::X64)
          Code.push_back(0x48);
        Code.insert(Code.end(), {uint8_t(Reverse ? 0x3b : 0x39),
                                 uint8_t(A == Arch::X64 ? 0xe7 : 0xe0), 0x19,
                                 0xc0, 0x83, 0xc8, 2});
        if (Adjust)
          Code.push_back(0x5b);
        Code.push_back(0xc3);
        auto I = linkedSiteImage(A, std::move(Code), ".rodata", 8);
        checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef Text) {
          EXPECT_EQ(Text.contains("llvm.addressofreturnaddress"), !Adjust)
              << Text.str();
          if (!Adjust) {
            EXPECT_TRUE(Text.contains("noinline")) << Text.str();
            EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
          }
        });
      }
}

TEST(X86LinuxKernelSource, SysenterReadsTheIncomingStackNotAFrameLocal) {
  for (bool EntryStack : {true, false}) {
    auto I = linkedSiteImage(Arch::X86,
                             {0x9c, 0x50, 0x58, 0x9d, // save and restore
                              0x8b, 0xa4, 0x24, 0x24, 0x12, 0, 0, 0x6a, 0x07,
                              0x0f, 0x0b},
                             "__bug_table", 12);
    I.Symbols.front().Name = EntryStack ? "entry_SYSENTER_32" : "ordinary";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 15;
    bugRecord(I, 0, Entry + 13, true, 0);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef Text) {
      EXPECT_EQ(Text.contains("llvm.addressofreturnaddress"), EntryStack)
          << Text.str();
      if (EntryStack) {
        EXPECT_TRUE(Text.contains("noinline")) << Text.str();
        EXPECT_FALSE(Text.contains("var_1224"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, PoppingReservedStackSpaceIsNotAHighResult) {
  for (bool Initialized : {false, true}) {
    // Give the caller an apparent use for both EDX:EAX. The callee's
    // epilogue releases its local with POP EDX on both paths.
    std::vector<uint8_t> Code = {0xe8, 3,    0, 0,    0, 0x31, 0xd0, 0xc3,
                                 0x83, 0xec, 4, 0xb8, 7, 0,    0,    0};
    if (Initialized)
      Code.insert(Code.end(), {0x89, 0x14, 0x24}); // mov [esp], edx
    Code.insert(Code.end(),
                {0x85, 0xc9, 0x74, 3, 0x89, 0x0c, 0x24, 0x5a, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    markLinkedKernel(I);
    I.Symbols.front().Size = 8;
    I.addSymbol("target", Entry + 8, I.Segments.front().Size - 8, true).Origin =
        NameOrigin::Stated;
    for (unsigned Mode : {0u, 1u, 2u}) {
      SCOPED_TRACE(Mode);
      SCOPED_TRACE(Initialized);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.SourceProjection = true;
      Options.LiftMode = Mode != 0;
      Options.NoOpt = Mode == 2;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Entry, Entry + 8};
      auto R = Pipeline().run(I, Context, Options);
      ASSERT_TRUE(R.Success) << R.Error;
      const auto It = llvm::find_if(
          R.MedFuncs, [](const auto &F) { return F.Entry == Entry + 8; });
      ASSERT_NE(It, R.MedFuncs.end());
      ASSERT_TRUE(It->ReturnType);
      EXPECT_EQ(It->ReturnType->Size, Initialized ? 8u : 4u);
    }
  }
}

TEST(X86LinuxKernelSource, StaticBranchCanReenterItsOwnColdStart) {
  for (Arch A : {Arch::X64, Arch::X86}) {
    // The parent jumps into the middle of foo.cold. The static key
    // there can branch back to the first operation of the same part.
    // A synthetic tail call would discard the MFENCE at that address.
    std::vector<uint8_t> Code{0xeb, 4, 0x0f, 0xae, 0xf0, 0xc3};
    if (A == Arch::X64)
      Code.insert(Code.end(), {0x66, 0x90});
    else
      Code.insert(Code.end(), {0x89, 0xf6});
    Code.insert(Code.end(), {0x0f, 0xae, 0xe8, 0xc3});
    auto I = linkedSiteImage(A, std::move(Code), "__jump_table",
                             A == Arch::X64 ? 16 : 12);
    I.Symbols.front().Name = "foo";
    I.Symbols.front().Size = 2;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("foo.cold", Entry + 2, 10, true).Origin = NameOrigin::Stated;
    jumpRecord(I, 0, Entry + 6, Entry + 2);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_EQ(countSites(F, Intrinsic::X86LinuxJumpLabel), 1u);
      EXPECT_TRUE(Text.contains("mfence") ||
                  Text.contains("__atomic_thread_fence"))
          << Text.str();
      EXPECT_TRUE(Text.contains("lfence")) << Text.str();
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          EXPECT_NE(Op.Opcode, NdOp::CALL);
    });
  }
}

TEST(X86LinuxKernelSource, PollingDelayDoesNotCreateAMixedReturn) {
  // One arm has a live test value in EAX. The other returns from
  // __const_udelay, which does not produce one.
  for (Arch A : {Arch::X64, Arch::X86})
    for (const char *Name :
         {"amd_pmu_check_overflow", "amd_pmu_disable_event", "hfi_disable",
          "hibernation_debug_sleep", "native_io_delay", "run_rebalance_domains",
          "pt_buffer_reset_offsets"}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(static_cast<int>(A));
      auto I = image(A, BinaryFormat::ELF,
                     {0xe8,
                      15,
                      0,
                      0,
                      0, // call predicate
                      0x85,
                      0xc0,
                      0x75,
                      10, // test eax; jne return
                      uint8_t(A == Arch::X64 ? 0xbf : 0xb8),
                      1,
                      0,
                      0,
                      0,
                      0xe8,
                      4,
                      0,
                      0,
                      0,
                      0xc3, // call delay; ret
                      0x31,
                      0xc0,
                      0xc3,
                      0xc3});
      I.Symbols.front().Name = Name;
      I.Symbols.front().Size = 20;
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.addSymbol("predicate", Entry + 20, 3, true).Origin = NameOrigin::Stated;
      I.addSymbol("__const_udelay", Entry + 23, 1, true).Origin =
          NameOrigin::Stated;
      checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
        EXPECT_TRUE(F.ReturnsNoValue) << C.str();
        EXPECT_TRUE(C.contains("__const_udelay(")) << C.str();
        EXPECT_TRUE(C.contains("predicate(")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, TailVoidHelperDoesNotForwardTheScratchBank) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(A == Arch::X86 ? "i386" : "amd64");
    // A returning call kills the argument bank. A sibling transfer to
    // the matching unlock neither consumes those values nor returns AX.
    auto I = image(A, BinaryFormat::ELF,
                   {0xe8, 6, 0, 0, 0, 0xe9, 4, 0, 0, 0, 0xcc, 0x31, 0xc0, 0xc3,
                    0x31, 0xc0, 0xc3});
    I.Symbols.front().Size = 10;
    I.addSymbol("cpus_read_lock", Entry + 11, 3, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("cpus_read_unlock", Entry + 14, 3, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      unsigned Tails = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL && Op.IsTailCall) {
            ++Tails;
            EXPECT_EQ(Op.NumInputs, 1u);
            EXPECT_FALSE(Op.Output.Size);
            ASSERT_TRUE(Op.IntegerCallSignature);
            EXPECT_TRUE(Op.IntegerCallSignature->Parameters.empty());
          }
      EXPECT_EQ(Tails, 1u);
      EXPECT_TRUE(F.ReturnsNoValue) << C.str();
      EXPECT_TRUE(F.Params.empty()) << C.str();
      EXPECT_TRUE(C.contains("cpus_read_unlock()")) << C.str();
      EXPECT_FALSE(C.contains("return cpus_read_unlock")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, NoArgumentHelpersDoNotReadOrReturnScratchState) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (const char *Name :
         {"cpus_read_lock", "cpus_read_unlock", "migrate_disable",
          "migrate_enable", "panic_on_rcu_stall", "kernel_fpu_end",
          "rebuild_sched_domains"}) {
      SCOPED_TRACE(Name);
      auto I = image(A, BinaryFormat::ELF,
                     {0xe8, 1, 0, 0, 0, 0xc3, 0x31, 0xc0, 0xc3});
      I.Symbols.front().Size = 6;
      I.addSymbol(Name, Entry + 6, 3, true).Origin = NameOrigin::Stated;
      checkKernelProjection(I, [Name](const MedFunc &F, llvm::StringRef C) {
        unsigned Seen = 0;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::CALL) {
              ++Seen;
              EXPECT_EQ(Op.NumInputs, 1u) << C.str();
              EXPECT_FALSE(Op.Output.Size);
            }
        EXPECT_EQ(Seen, 1u);
        EXPECT_TRUE(C.contains(std::string("void ") + Name + "(")) << C.str();
        EXPECT_TRUE(C.contains(std::string(Name) + "()")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, StackCheckFailureDoesNotReadTheArgumentBank) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    auto I = image(A, BinaryFormat::ELF, {0xe8, 1, 0, 0, 0, 0xc3, 0x0f, 0x0b});
    markLinkedKernel(I);
    I.Symbols.front().Size = 6;
    I.addSymbol("__stack_chk_fail", Entry + 6, 2, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      unsigned Seen = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Seen;
            ASSERT_TRUE(Op.IntegerCallSignature);
            EXPECT_TRUE(Op.IntegerCallSignature->Parameters.empty());
            EXPECT_FALSE(Op.Output.Size);
          }
      EXPECT_EQ(Seen, 1u);
      EXPECT_TRUE(C.contains("__stack_chk_fail("));
      EXPECT_FALSE(C.contains("noinline, minsize"));
      EXPECT_FALSE(C.contains("noinline, noclone"));
      EXPECT_FALSE(C.contains("no recovered"));
    });
  }
}

TEST(X86LinuxKernelSource, ByteStoreAfterSetccDoesNotReadUpperRegister) {
  for (const bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    // Preserve the address across schedule(), then set DL and shift EDX.
    // A byte store reads just the new bit, a dword store also needs old EDX.
    const uint8_t StoreOpcode = Wide ? 0x89 : 0x88;
    std::vector<uint8_t> B = {
        0x53,        0x48, 0x89, 0xfb,    // push rbx; mov rbx,rdi
        0xe8,        0,    0,    0,    0, // call schedule
        0xf6,        0x03, 1,             // test byte ptr [rbx],1
        0x0f,        0x94, 0xc2,          // sete dl
        0xc1,        0xe2, 6,             // shl edx,6
        StoreOpcode, 0x13,                // mov [rbx],dl/edx
        0x31,        0xc0, 0x5b, 0xc3, 0xc3};
    const auto Target = B.size() - 1;
    llvm::support::endian::write32le(B.data() + 5, Target - 9);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Size = Target;
    I.addSymbol("schedule", Entry + Target, 1, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Merge = false, Store = false;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops) {
          Merge |= Op.Addr == Entry + 12 && Op.Opcode == NdOp::INT_OR;
          Store |= Op.Addr == Entry + 18 && Op.Opcode == NdOp::STORE;
        }
      // HighC can project away unread bytes later in HighIR. Bound
      // call sites must already have the right demand on MedIR.
      if (Wide || !F.CallInfos.empty())
        EXPECT_EQ(Merge, Wide) << Text.str();
      EXPECT_TRUE(Store);
      if (!Wide)
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, ConditionalFormatsRequireMatchingCarriers) {
  for (auto [Match, Forward] :
       {std::pair{true, false}, {false, false}, {true, true}, {false, true}}) {
    SCOPED_TRACE(Match);
    SCOPED_TRACE(Forward);
    // Two read-only formats selected by CMOV, followed by a live conversion
    // and a spare argument. A second conversion on one path needs the spare.
    std::vector<uint8_t> B = {
        0xba, 0,    0,    0,    0,    0xb8, 0, 0, 0,    0,    0x85, 0xff,
        0x48, 0x0f, 0x45, 0xd0, 0xb9, 11,   0, 0, 0,    0x41, 0xb8, 12,
        0,    0,    0,    0xe8, 1,    0,    0, 0, 0xc3, 0xc3};
    llvm::support::endian::write32le(B.data() + 1, SiteTable);
    llvm::support::endian::write32le(B.data() + 6, SiteTable + 4);
    // Forward the conditional format through R10 before the call.
    if (Forward)
      B.insert(B.begin() + 16, {0x49, 0x89, 0xd2, 0x4c, 0x89, 0xd2});
    const auto Target = B.size() - 1;
    auto I = linkedSiteImage(Arch::X64, std::move(B), ".rodata", 12);
    I.Symbols.front().Size = Target;
    I.addSymbol("snprintf", Entry + Target, 1, true).Origin =
        NameOrigin::Stated;
    auto &RO = I.Segments.back();
    RO.Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    RO.Data[0] = RO.Data[4] = '%';
    RO.Data[1] = 'u';
    RO.Data[5] = 'x';
    if (!Match) {
      RO.Data[6] = '%';
      RO.Data[7] = 'u';
    }
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      if (Match && !F.CallInfos.empty()) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &Call = F.CallInfos.front();
        EXPECT_EQ(Call.VarArgFixedCount, 3);
        EXPECT_EQ(Call.Args.size(), 4u) << Text.str();
      }
      if (Match) {
        EXPECT_TRUE(Text.contains("\"%u\"")) << Text.str();
        EXPECT_TRUE(Text.contains("\"%x\"")) << Text.str();
      }
      unsigned Seen = 0;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Seen;
            EXPECT_EQ(Op.ExactArguments && Op.NumInputs == 5, Match)
                << Text.str();
          }
      EXPECT_EQ(Seen, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, VaListDefinitionKeepsTheCallersFormatAddress) {
  // Once the definition is selected with its caller, LLVM may simplify
  // ptrtoint(inttoptr(literal)) to an integer. The format is still a
  // pointer in the recompiled program, not the original image address.
  std::vector<uint8_t> Code{0xbe, 0, 0,    0, 0, 0xba, 9, 0,
                            0,    0, 0xe8, 1, 0, 0,    0, 0xc3};
  llvm::support::endian::write32le(Code.data() + 1, SiteTable);
  const auto Target = Entry + Code.size();
  const auto Logger = sequenceLogger(false);
  Code.insert(Code.end(), Logger.begin(), Logger.end());
  Code.insert(Code.end(), {0x8b, 2, 0x03, 6, 0x03, 7, 0xc3});
  auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 8);
  I.Symbols.front().Size = Target - Entry;
  I.addSymbol("trace_seq_printf", Target, Logger.size(), true).Origin =
      NameOrigin::Stated;
  I.addSymbol("seq_vprintf", Target + Logger.size(), 7, true).Origin =
      NameOrigin::Stated;
  I.Segments.back().Flags = SegmentFlags::Readable;
  for (auto &S : I.Sections)
    if (S.Name == ".rodata")
      S.Flags = SegmentFlags::Readable;
  constexpr char Format[] = "n=%u";
  std::copy_n(Format, sizeof(Format), I.Segments.back().Data.begin());
  readX86LinuxPatchSites(I);
  checkKernelProjection(
      I,
      [](const MedFunc &, llvm::StringRef C) {
        EXPECT_TRUE(C.contains("__builtin_va_start(")) << C.str();
        EXPECT_TRUE(C.contains("\"n=%u\"")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      },
      Target);
}

TEST(X86LinuxKernelSource, SelectedVaListDoesNotBoundTheOverflowArgument) {
  // Four unnamed register arguments and a fifth passed on the stack.
  // RDX is reused after the push. The spill area in the selected logger
  // accounts for the registers only, not the entire call signature.
  // clang-format off
  std::vector<uint8_t> Code{
      0x52,                            // push rdx
      0xbe, 0, 0, 0, 0,                 // mov esi, format
      0xba, 1, 0, 0, 0,                 // mov edx, 1
      0xb9, 2, 0, 0, 0,                 // mov ecx, 2
      0x41, 0xb8, 3, 0, 0, 0,           // mov r8d, 3
      0x41, 0xb9, 4, 0, 0, 0,           // mov r9d, 4
      0xe8, 2, 0, 0, 0, 0x59, 0xc3};    // call; pop rcx; ret
  // clang-format on
  llvm::support::endian::write32le(Code.data() + 2, SiteTable);
  const auto Target = Entry + Code.size();
  const auto Logger = sequenceLogger(false);
  Code.insert(Code.end(), Logger.begin(), Logger.end());
  Code.insert(Code.end(), {0x8b, 2, 0x03, 6, 0x03, 7, 0xc3});
  constexpr char Format[] = "%d %d %d %d %s";
  auto I =
      linkedSiteImage(Arch::X64, std::move(Code), ".rodata", sizeof(Format));
  I.Symbols.front().Size = Target - Entry;
  I.addSymbol("trace_seq_printf", Target, Logger.size(), true).Origin =
      NameOrigin::Stated;
  I.addSymbol("seq_vprintf", Target + Logger.size(), 7, true).Origin =
      NameOrigin::Stated;
  I.Segments.back().Flags = SegmentFlags::Readable;
  for (auto &S : I.Sections)
    if (S.Name == ".rodata")
      S.Flags = SegmentFlags::Readable;
  std::copy_n(Format, sizeof(Format), I.Segments.back().Data.begin());
  readX86LinuxPatchSites(I);
  for (bool Selected : {false, true}) {
    SCOPED_TRACE(Selected);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          if (!F.CallInfos.empty()) {
            ASSERT_EQ(F.CallInfos.size(), 1u);
            const auto &Call = F.CallInfos.front();
            EXPECT_EQ(Call.VarArgFixedCount, 2);
            ASSERT_EQ(Call.Args.size(), 7u) << C.str();
          }
          EXPECT_EQ(C.contains("__builtin_va_start("), Selected) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          const auto Line = C.split(Format).second.split(';').first;
          EXPECT_EQ(Line.count(','), 5u) << C.str();
        },
        Selected ? Target : InvalidVA);
  }
}

TEST(X86LinuxKernelSource, NonliteralKernelFormatUsesOnlyAvailableWords) {
  // A dynamic format is loaded from a record after a call. Its logger
  // saves all four possible variadic registers, but that does not mean
  // the caller supplied them. Preserve a real second unnamed word.
  for (bool Extra : {false, true}) {
    SCOPED_TRACE(Extra);
    std::vector<uint8_t> Code = {
        0x53, 0x48, 0x89, 0xfb, 0xe8, 0,
        0,    0,    0,                      // save context; call prepare
        0x48, 0x8b, 0x33, 0x48, 0x89, 0xdf, // rsi = [rbx]; rdi = rbx
        0xba, 0x45, 0x23, 0,    0};         // edx = 0x2345
    if (Extra)
      Code.insert(Code.end(), {0xb9, 0x67, 0x45, 0, 0});
    Code.insert(Code.end(), {0xe8, 12, 0, 0, 0, 0x5b, 0xc3});
    const unsigned Prep = Code.size();
    llvm::support::endian::write32le(Code.data() + 5, Prep - 9);
    // Clobber RCX/R8/R9 with loads, not known return constants.
    Code.insert(Code.end(),
                {0x48, 0x8b, 0x0f, 0x4c, 0x8b, 0x07, 0x4c, 0x8b, 0x0f, 0xc3});
    const unsigned Target = Code.size();
    Code.insert(Code.end(), {0x48, 0x89, 0x37}); // store format in context
    Code.insert(Code.end(), {0x48, 0x89, 0x54, 0x24, 0xf8, 0x48, 0x89,
                             0x4c, 0x24, 0xf0, 0x4c, 0x89, 0x44, 0x24,
                             0xe8, 0x4c, 0x89, 0x4c, 0x24, 0xe0, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Prep;
    I.addSymbol("prepare", Entry + Prep, Target - Prep, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("seq_printf", Entry + Target, 24, true).Origin =
        NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
      const auto &Info = F.CallInfos.back();
      EXPECT_EQ(Info.VarArgFixedCount, 2);
      EXPECT_EQ(Info.Args.size(), Extra ? 4u : 3u) << C.str();
      const auto Call = C.rsplit("seq_printf(").second.split(';').first;
      EXPECT_EQ(Call.count(','), Extra ? 3u : 2u) << C.str();
      EXPECT_TRUE(Call.contains("0x2345") || Call.contains("9029")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
      EXPECT_EQ(C.contains("0x4567") || C.contains("17767"), Extra) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, TraceStringNeedsBothIncomingFormats) {
  enum Case { Plain, DifferentConversion, ExtraArgument, ReversedGuard };
  for (auto K : {Plain, DifferentConversion, ExtraArgument, ReversedGuard}) {
    SCOPED_TRACE(K);
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x48, 0x89, 0xfd,               // save iterator in rbp
        0x85, 0xf6, 0x74, 0,                  // jz fallback
        0x48, 0x8b, 0x7d, 8,                  // rdi = iter->fmt
        0xba, 2, 0, 0, 0, 0xe8, 0, 0, 0, 0}; // strncpy(fmt, src, 2)
    const auto Copied = Code.size();
    Code.insert(Code.end(), {
        0x48, 0x8b, 0x45, 8, 0x4c, 0x8b, 0x55, 16, // fmt and str
        0x0f, 0xb6, 0x4d, 24, 0x84, 0xc9,          // test star
        0xc6, 0x40, 2, 0,                          // fmt[2] = 0
        uint8_t(K == ReversedGuard ? 0x74 : 0x75), 0});
    const auto PlainCall = Code.size();
    Code.insert(Code.end(), {
        0x48, 0x8b, 0x75, 8, 0x4c, 0x89, 0xd2, // rsi = fmt; rdx = str
        0x48, 0x8d, 0x7d, 32});                // rdi = &iter->seq
    if (K == ExtraArgument)
      Code.insert(Code.end(), {0x48, 0x89, 0xe9}); // rcx = rbp
    Code.insert(Code.end(), {0xe8, 0, 0, 0, 0});
    const auto Done = Code.size();
    Code.insert(Code.end(), {0x5d, 0xc3});
    const auto Fallback = Code.size();
    Code.insert(Code.end(), {
        0x48, 0x8b, 0x45, 8, 0x41, 0xba, 0, 0, 0, 0, // replacement str
        0x48, 0x8b, 0x4d, 40,                       // scratch rcx
        0x66, 0xc7, 0, '%', uint8_t(K == DifferentConversion ? 'x' : 's'),
        0xc6, 0x40, 2, 0, 0xeb, 0});
    const auto Copy = Code.size();
    Code.insert(Code.end(), {0x48, 0x89, 0xf8, 0x48, 0x01, 0xf0, 0x48,
                             0x01, 0xd0, 0xc3});
    const auto Log = Code.size();
    Code.insert(Code.end(), {0x48,0x89,0xf8,0x48,0x01,0xf0,
        0x48,0x89,0x54,0x24,0xf8,0x48,0x89,0x4c,0x24,0xf0,
        0x4c,0x89,0x44,0x24,0xe8,0x4c,0x89,0x4c,0x24,0xe0,0xc3});
    // clang-format on
    Code[7] = Fallback - 8;
    Code[PlainCall - 1] = Done - PlainCall;
    Code[Copy - 1] = uint8_t(PlainCall - Copy);
    using llvm::support::endian::write32le;
    write32le(Code.data() + Copied - 4, Copy - Copied);
    write32le(Code.data() + Done - 4, Log - Done);
    write32le(Code.data() + Fallback + 6, SiteTable);
    const auto Size = Code.size() - Log;
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Name = "trace_check_vprintf";
    I.Symbols.front().Size = Copy;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("strncpy", Entry + Copy, Log - Copy, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("trace_seq_printf", Entry + Log, Size, true).Origin =
        NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    std::copy_n("unsafe", 7, I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
      auto It = llvm::find_if(F.CallInfos, [&](const auto &Call) {
        return Call.TargetAddr == Entry + Log;
      });
      ASSERT_NE(It, F.CallInfos.end());
      if (K == Plain)
        EXPECT_EQ(It->Args.size(), 3u) << C.str();
      else
        EXPECT_GE(It->Args.size(), 4u) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386RegisterListStartsAfterTheNamedWords) {
  enum Input { First, Second, WrongFormat, OtherConsumer };
  for (const auto P : {First, Second, WrongFormat, OtherConsumer}) {
    SCOPED_TRACE(P);
    // The LEA supplies a va_list *value*, not a pointer into a recreated
    // stack frame. There is no local store of the cursor to rewrite.
    const uint8_t Cursor = P == Second ? 16 : 12;
    const uint8_t Format = P == WrongFormat ? 12 : 8;
    auto I =
        linkedSiteImage(Arch::X86, {0x55,   0x89, 0xe5,   0xb8, 1,
                                    0,      0,    0, // frame, destination
                                    0x8b,   0x55, Format, 0x8d, 0x4d,
                                    Cursor, // mov edx,fmt; lea ecx,args
                                    0xe8,   2,    0,      0,    0,
                                    0xc9,   0xc3, 0xc3}, // call; leave; ret
                        ".rodata", 8);
    auto &Owner = I.Symbols.front();
    Owner.Name = "rdt_last_cmd_printf";
    Owner.Origin = NameOrigin::Stated;
    Owner.Size = 21;
    I.addSymbol(P == OtherConsumer ? "other" : "seq_buf_vprintf", Entry + 21, 1,
                true)
        .Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, P == First) << C.str();
      EXPECT_EQ(C.contains("__builtin_va_start("), P == First);
      EXPECT_EQ(C.contains("__builtin_va_end("), P == First);
      if (P == First) {
        ASSERT_EQ(F.Params.size(), 1u);
        EXPECT_TRUE(F.IsVariadic);
        EXPECT_TRUE(C.contains("..."));
        EXPECT_LT(C.rfind("__builtin_va_start("), C.rfind("seq_buf_vprintf("));
        EXPECT_LT(C.rfind("seq_buf_vprintf("), C.rfind("__builtin_va_end("));
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386ListConsumersHaveSeparateBranchLifetimes) {
  // A non-null stream takes the list in ECX. The fallback instead pushes
  // it for the asmlinkage consumer. Neither call dominates the other.
  auto I = linkedSiteImage(Arch::X86,
                           {0x55, 0x89, 0xe5, 0x8b, 0x45, 8,
                            0x8b, 0x55, 12,       // stream and fmt
                            0x85, 0xc0, 0x74, 10, // test eax,eax; jz fallback
                            0x8d, 0x4d, 16,   0xe8, 16,   0,
                            0,    0,    0xc9, 0xc3, // seq_vprintf
                            0x8d, 0x45, 16,   0x50, 0x52, 0xe8,
                            5,    0,    0,    0, // vprintk
                            0x58, 0x5a, 0xc9, 0xc3, 0xc3, 0xc3},
                           ".rodata", 8);
  auto &Owner = I.Symbols.front();
  Owner.Name = "SEQ_printf";
  Owner.Origin = NameOrigin::Stated;
  Owner.Size = 37;
  I.addSymbol("seq_vprintf", Entry + 37, 1, true).Origin = NameOrigin::Stated;
  I.addSymbol("vprintk", Entry + 38, 1, true).Origin = NameOrigin::Stated;
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    EXPECT_TRUE(F.NativeIntegerVaList) << C.str();
    EXPECT_TRUE(F.IsVariadic);
    ASSERT_EQ(F.Params.size(), 2u);
    EXPECT_EQ(C.count("__builtin_va_start("), 2u);
    EXPECT_EQ(C.count("__builtin_va_end("), 2u);
    EXPECT_TRUE(C.contains("..."));
    EXPECT_FALSE(C.contains("__builtin_trap"));
  });
}

TEST(X86LinuxKernelSource, RelocationWriterSpillNeedsTwoTypedTargets) {
  enum Case { Plain, OtherWriter, Overlap, Unlinked };
  for (auto K : {Plain, OtherWriter, Overlap, Unlinked}) {
    SCOPED_TRACE(K);
    // clang-format off
    std::vector<uint8_t> Code{
        0x48, 0x83, 0xec, 0x18,
        0x48, 0xc7, 0x04, 0x24, 0, 0, 0, 0, // default writer
        0x85, 0xd2, 0x74, 8,
        0x48, 0xc7, 0x04, 0x24, 0, 0, 0, 0, // alternate writer
        0xc6, 0x44, 0x24, uint8_t(K == Overlap ? 7 : 16), 0,
        0x48, 0x8b, 0x04, 0x24,
        0x48, 0x8d, 0x74, 0x24, 8,
        0x48, 0x89, 0x7c, 0x24, 8,
        0xba, 4, 0, 0, 0,
        0xb9, 7, 0, 0, 0, // not part of the writer's signature
        0xff, 0xd0, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0xc3, 0xc3};
    // clang-format on
    const auto First = Code.size() - 2;
    llvm::support::endian::write32le(Code.data() + 8, Entry + First);
    llvm::support::endian::write32le(Code.data() + 20, Entry + First + 1);
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = K != Unlinked;
    auto &Owner = I.Symbols.front();
    Owner.Name = "apply_relocate_add";
    Owner.Size = First;
    Owner.Origin = NameOrigin::Stated;
    I.addSymbol("memcpy", Entry + First, 1, true).Origin = NameOrigin::Stated;
    I.addSymbol(K == OtherWriter ? "other" : "text_poke", Entry + First + 1, 1,
                true)
        .Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Bound = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::STORE && Op.Inputs[1].isConst() &&
              Op.Inputs[1].Provenance == ConstantAddressProvenance::CodeAddress)
            ++Bound;
      EXPECT_EQ(Bound, K == Plain ? 2u : 0u) << C.str();
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      EXPECT_TRUE(Call.IsIndirect);
      if (K == Plain) {
        EXPECT_TRUE(Call.ArgumentsFromPrototype);
        if (C.contains("(void*)memcpy"))
          EXPECT_TRUE(C.contains("#include <string.h>")) << C.str();
        ASSERT_EQ(Call.Args.size(), 3u) << C.str();
        EXPECT_TRUE(Call.Args.back().isConst());
        EXPECT_EQ(Call.Args.back().ConstVal, 4u);
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386VerifierPassesFirstAnonymousWordToVlog) {
  for (bool First : {false, true}) {
    SCOPED_TRACE(First);
    // The fourth cdecl word is fmt; ECX carries the list by value.
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x89, 0xe5,
        0x8b, 0x45, 8, 0x03, 0x45, 12, 0x03, 0x45, 16,
        0x8b, 0x55, 20, 0x8d, 0x4d, uint8_t(First ? 24 : 28),
        0xe8, 2, 0, 0, 0, 0xc9, 0xc3, 0xc3};
    // clang-format on
    const auto Size = Code.size() - 1;
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 16);
    auto &Owner = I.Symbols.front();
    Owner.Name = "__btf_verifier_log_type";
    Owner.Size = Size;
    Owner.Origin = NameOrigin::Stated;
    I.addSymbol("bpf_verifier_vlog", Entry + Size, 1, true).Origin =
        NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_EQ(F.NativeIntegerVaList, First) << C.str();
      EXPECT_EQ(C.count("__builtin_va_start("), unsigned(First));
      EXPECT_EQ(C.count("__builtin_va_end("), unsigned(First));
      if (!First)
        return;
      ASSERT_EQ(F.Params.size(), 4u);
      EXPECT_TRUE(F.IsVariadic);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), 3u);
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386MessageListRequiresBothFieldsAndCursorHome) {
  enum Case { Match, SkippedWord, WrongHome, WrongSink };
  for (auto K : {Match, SkippedWord, WrongHome, WrongSink}) {
    SCOPED_TRACE(K);
    // Build {fmt, &ap} before setting ap. The %pV argument is the
    // address of the pair, not the first element of the list.
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x89, 0xe5, 0x83, 0xec, 16,
        0x8b, 0x45, 20, 0x89, 0x45, 0xf8,
        0x8d, 0x45, uint8_t(K == WrongHome ? 0xf0 : 0xf4), 0x89, 0x45, 0xfc,
        0x8d, 0x45, uint8_t(K == SkippedWord ? 28 : 24), 0x89, 0x45, 0xf4,
        0x8d, 0x45, 0xf8, 0x50, 0x68, 0, 0, 0, 0,
        0xe8, 5, 0, 0, 0, 0x83, 0xc4, 8, 0xc9, 0xc3, 0xc3};
    // clang-format on
    llvm::support::endian::write32le(Code.data() + 29, SiteTable);
    const auto Size = Code.size() - 1;
    const auto Caller = Code.size();
    if (K == Match) {
      // Joint selection gives the logger an integer format carrier.
      // The caller pushes one anonymous word and selects a format.
      // clang-format off
      Code.insert(Code.end(), {
          0x6a, 42, 0x85, 0xc0, 0x74, 7,       // push value; test; jz
          0x68, 0, 0, 0, 0, 0xeb, 5,           // first format; jmp
          0x68, 0, 0, 0, 0,                    // second format
          0x6a, 101, 0x6a, 0, 0x50,            // level, prefix, log
          0xe8, 0, 0, 0, 0, 0x83, 0xc4, 20, 0xc3});
      // clang-format on
      auto *Start = Code.data() + Caller;
      llvm::support::endian::write32le(Start + 7, SiteTable + 4);
      llvm::support::endian::write32le(Start + 14, SiteTable + 8);
      llvm::support::endian::write32le(Start + 24, 0u - uint32_t(Caller + 28));
    }
    const auto CallerSize = Code.size() - Caller;
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 16);
    auto &Owner = I.Symbols.front();
    Owner.Name = "logfc";
    Owner.Size = Size;
    Owner.Origin = NameOrigin::Stated;
    I.addSymbol(K == WrongSink ? "other" : "_printk", Entry + Size, 1, true)
        .Origin = NameOrigin::Stated;
    if (CallerSize)
      I.addSymbol("caller", Entry + Caller, CallerSize, true).Origin =
          NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    std::memcpy(I.Segments.back().Data.data(), "%pV\0a%u\0b%u", 12);
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          EXPECT_EQ(F.NativeIntegerVaList, K == Match) << C.str();
          EXPECT_EQ(C.count("__builtin_va_start("), unsigned(K == Match));
          EXPECT_EQ(C.count("__builtin_va_end("), unsigned(K == Match));
          if (K != Match)
            return;
          ASSERT_EQ(F.Params.size(), 4u);
          EXPECT_TRUE(F.IsVariadic);
          EXPECT_TRUE(C.contains("%pV")) << C.str();
          EXPECT_TRUE(C.contains("a%u") && C.contains("b%u")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        CallerSize ? Entry + Caller : InvalidVA);
  }
}

TEST(X86LinuxKernelSource, I386TraceListFollowsTheConvertedNamedFormat) {
  enum Case { Checked, Stream, SkippedWord, WrongInput, OtherAdapter };
  for (auto K : {Checked, Stream, SkippedWord, WrongInput, OtherAdapter}) {
    SCOPED_TRACE(K);
    const bool Output = K == Stream;
    const uint8_t Format = Output ? 16 : 12;
    const uint8_t Cursor = Format + (K == SkippedWord ? 8 : 4);
    // The format changes in EAX. ECX must still point immediately past
    // the original named words, not past a spill of the converted string.
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x89, 0xe5, 0x53,        // establish frame; save ebx
        0x8b, 0x5d, 8, 0x89, 0xd8,     // iter
        0x8b, 0x55, uint8_t(K == WrongInput ? 8 : Format),
        0xe8, 17, 0, 0, 0,             // trace_event_format
        0x8d, 0x4d, Cursor, 0x89, 0xc2, // list; converted format
        0x8d, 0x43, uint8_t(Output ? 32 : 0),
        0xe8, 5, 0, 0, 0,              // consume the list
        0x5b, 0xc9, 0xc3, 0xcc, 0xc3, 0xc3};
    // clang-format on
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    auto &Owner = I.Symbols.front();
    Owner.Name = Output ? "trace_output_call" : "trace_event_printf";
    Owner.Size = 33;
    Owner.Origin = NameOrigin::Stated;
    I.addSymbol(K == OtherAdapter ? "other" : "trace_event_format", Entry + 34,
                1, true)
        .Origin = NameOrigin::Stated;
    const char *Target = Output ? "trace_seq_vprintf" : "trace_check_vprintf";
    I.addSymbol(Target, Entry + 35, 1, true).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const bool Proven = K == Checked || Output;
      EXPECT_EQ(F.NativeIntegerVaList, Proven) << C.str();
      EXPECT_EQ(C.count("__builtin_va_start("), unsigned(Proven));
      EXPECT_EQ(C.count("__builtin_va_end("), unsigned(Proven));
      if (!Proven)
        return;
      ASSERT_EQ(F.Params.size(), Output ? 3u : 2u);
      EXPECT_TRUE(F.IsVariadic);
      ASSERT_EQ(F.CallInfos.size(), 2u);
      EXPECT_EQ(F.CallInfos.back().IntegerRegisterArgCount, 3);
      EXPECT_LT(C.rfind("trace_event_format("), C.rfind(Target));
      EXPECT_LT(C.rfind("__builtin_va_start("), C.rfind(Target));
      EXPECT_LT(C.rfind(Target), C.rfind("__builtin_va_end("));
    });
  }
}

TEST(X86LinuxKernelSource, I386TraceTextUsesTheStringOperandOnly) {
  enum Case { Plain, AnotherCall, NotLinked };
  for (auto K : {Plain, AnotherCall, NotLinked}) {
    SCOPED_TRACE(K);
    std::vector<uint8_t> Code{0xba, 0, 0, 0, 0, 0xe8, 1, 0, 0, 0, 0xc3, 0xc3};
    llvm::support::endian::write32le(Code.data() + 1, SiteTable);
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 16);
    I.LoadsAtLinkAddress = K != NotLinked;
    I.Symbols.front().Size = 11;
    I.addSymbol(K == AnotherCall ? "other" : "trace_seq_puts", Entry + 11, 1,
                true)
        .Origin = NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    std::copy_n("header\n", 8, I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const bool Address =
          !CI.Args.empty() &&
          CI.Args.back().Provenance == ConstantAddressProvenance::DataAddress;
      EXPECT_EQ(Address, K == Plain) << C.str();
      if (K == Plain) {
        ASSERT_EQ(CI.Args.size(), 2u);
        EXPECT_EQ(CI.Args[1].ConstVal, SiteTable);
        EXPECT_FALSE(C.contains("no recovered"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386SelectedFormatSurvivesASpill) {
  enum Case { Plain, Overlap, OtherCall, NotLinked, DifferentArity };
  for (auto K : {Plain, Overlap, OtherCall, NotLinked, DifferentArity}) {
    SCOPED_TRACE(K);
    // clang-format off
    std::vector<uint8_t> Code{
        0x55, 0x89, 0xe5, 0x83, 0xec, 8,
        0xb9, 0, 0, 0, 0, 0xba, 0, 0, 0, 0,
        0x85, 0xc0, 0x0f, 0x44, 0xd1, // choose the format in EDX
        0x89, 0x55, 0xfc,             // spill
        0xc6, 0x45, uint8_t(K == Overlap ? 0xfd : 0xf8), 0,
        0x50, 0x6a, 7, 0xff, 0x75, 0xfc, 0x50, // ptr, width, fmt, seq
        0xe8, 2, 0, 0, 0, 0xc9, 0xc3, 0xc3};
    // clang-format on
    llvm::support::endian::write32le(Code.data() + 7, SiteTable);
    llvm::support::endian::write32le(Code.data() + 12, SiteTable + 8);
    const auto Log = Code.size() - 1;
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 16);
    I.LoadsAtLinkAddress = K != NotLinked;
    I.Symbols.front().Size = Log;
    I.addSymbol(K == OtherCall ? "other" : "trace_seq_printf", Entry + Log, 1,
                true)
        .Origin = NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    auto &Bytes = I.Segments.back().Data;
    std::copy_n("%*ph", 5, Bytes.begin());
    std::copy_n(K == DifferentArity ? "%d" : "%*phN",
                K == DifferentArity ? 3 : 6, Bytes.begin() + 8);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Bound = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::SELECT)
            for (unsigned I : {1u, 2u})
              Bound += Op.Inputs[I].Provenance ==
                       ConstantAddressProvenance::DataAddress;
      EXPECT_EQ(Bound, K == Plain ? 2u : 0u) << C.str();
      if (K == Plain) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        EXPECT_EQ(F.CallInfos.front().Args.size(), 4u);
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386PointerGetterRequiresItsOwnObject) {
  enum Case { Device, Mask, AnotherObject, Numeric, NotLinked };
  for (auto K : {Device, Mask, AnotherObject, Numeric, NotLinked}) {
    SCOPED_TRACE(K);
    std::vector<uint8_t> Code{0xb8, 0, 0, 0, 0, 0xc3};
    llvm::support::endian::write32le(Code.data() + 1, SiteData);
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 8);
    I.LoadsAtLinkAddress = K != NotLinked;
    auto &Owner = I.Symbols.front();
    Owner.Name = K == Numeric ? "read_value"
                 : K == Mask  ? "tick_get_broadcast_mask"
                              : "tick_get_broadcast_device";
    Owner.Origin = NameOrigin::Stated;
    I.addSymbol(K == Mask || K == AnotherObject ? "tick_broadcast_mask"
                                                : "tick_broadcast_device",
                SiteData, 4, false)
        .Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Address = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::RETURN && Op.NumInputs)
            Address |= Op.Inputs[0].Provenance ==
                       ConstantAddressProvenance::DataAddress;
      EXPECT_EQ(Address, K == Device || K == Mask) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource,
     BroadcastChoiceRelocatesTheComparedDeviceAndCpuBase) {
  enum Case { Linked, OtherGetter, OtherTable, OtherScale, Unlinked };
  for (auto K : {Linked, OtherGetter, OtherTable, OtherScale, Unlinked}) {
    SCOPED_TRACE(K);
    // cmp eax,dev; je broadcast; mov eax,template; add eax,[offsets+edx*4]; ret
    std::vector<uint8_t> Code{
        0x3d, 0, 0, 0, 0, 0x74, 13,   0xb8, 0, 0, 0, 0,    0x03, 0x04,
        0x95, 0, 0, 0, 0, 0xc3, 0xe8, 1,    0, 0, 0, 0xc3, 0xc3};
    llvm::support::endian::write32le(Code.data() + 1, SiteData);
    llvm::support::endian::write32le(Code.data() + 8, SiteTable);
    llvm::support::endian::write32le(Code.data() + 15, SiteData + 8);
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".data..percpu", 8);
    if (K == OtherScale)
      I.Segments.front().Data[14] = 0x55; // not a 4-byte offset array
    I.LoadsAtLinkAddress = K != Unlinked;
    I.Symbols.front().Size = 26;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol(K == OtherGetter ? "read_number" : "tick_get_broadcast_device",
                Entry + 26, 1, true)
        .Origin = NameOrigin::Stated;
    I.addSymbol("tick_bc_dev", SiteData, 8, false).Origin = NameOrigin::Stated;
    I.addSymbol("tick_cpu_device", SiteTable, 8, false).Origin =
        NameOrigin::Stated;
    I.addSymbol(K == OtherTable ? "other_values" : "__per_cpu_offset",
                SiteData + 8, 8, false)
        .Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Device = false, Base = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Dead || Op.NumInputs != 2)
            continue;
          for (unsigned J : {0u, 1u}) {
            const auto &V = Op.Inputs[J];
            if (!V.isConst() ||
                V.Provenance != ConstantAddressProvenance::DataAddress)
              continue;
            if (Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_NOTEQUAL)
              Device |= V.ConstVal == SiteData;
            if (Op.Opcode == NdOp::INT_ADD)
              Base |= V.ConstVal == SiteTable;
          }
        }
      EXPECT_EQ(Device, K == Linked || K == OtherTable || K == OtherScale)
          << C.str();
      EXPECT_EQ(Base, K == Linked || K == OtherGetter) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386TraceVaListIsTheThirdRegisterNotVarargs) {
  // The format and list are forwarded in EDX and ECX even though the
  // caller only sets up EAX. The omitted body must not imply cdecl.
  for (const char *Name :
       {"trace_seq_vprintf", "seq_vprintf", "seq_buf_vprintf"}) {
    SCOPED_TRACE(Name);
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x83, 0xc0, 8, 0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    I.Symbols.front().Size = 9;
    I.addSymbol(Name, Entry + 9, 1, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      ASSERT_EQ(Call.Args.size(), 3u) << C.str();
      EXPECT_EQ(Call.VarArgFixedCount, -1);
      EXPECT_EQ(Call.Args[1].RegOff, x86reg::RDX);
      EXPECT_EQ(Call.Args[2].RegOff, x86reg::RCX);
      EXPECT_FALSE(C.contains("...")) << C.str();
      EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386TraceStringRelocatesOnlyTheMatchingSpill) {
  enum Case { Plain, OtherFormat, OtherField, OtherSlot, NotLinked };
  for (auto K : {Plain, OtherFormat, OtherField, OtherSlot, NotLinked}) {
    SCOPED_TRACE(K);
    // clang-format off
    std::vector<uint8_t> Code{
        0x83, 0xec, 8, 0x89, 0x0c, 0x24, // str = ecx
        0x85, 0xd2, 0x74, 2, 0xeb, 0,   // choose fallback or normal
        0x8b, 0x48, uint8_t(K == OtherField ? 12 : 8),
        0xc7, 0x44, 0x24, uint8_t(K == OtherSlot ? 4 : 0), 0, 0, 0, 0,
        0x66, 0xc7, 1, '%', uint8_t(K == OtherFormat ? 'x' : 's'),
        0xc6, 0x41, 2, 0}; // fmt[2] = 0
    Code[11] = Code.size() - 12;
    Code.insert(Code.end(), {
        0xff, 0x34, 0x24, 0xff, 0x70, 8, 0x50, // str, iter->fmt, seq
        0xe8, 4, 0, 0, 0, 0x83, 0xc4, 20, 0xc3, 0xc3});
    // clang-format on
    llvm::support::endian::write32le(Code.data() + 19, SiteTable);
    const auto Log = Code.size() - 1;
    auto I = linkedSiteImage(Arch::X86, std::move(Code), ".rodata", 16);
    I.LoadsAtLinkAddress = K != NotLinked;
    I.Symbols.front().Name = "trace_check_vprintf";
    I.Symbols.front().Size = Log;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("trace_seq_printf", Entry + Log, 1, true).Origin =
        NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    std::copy_n("unsafe", 7, I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      ASSERT_EQ(F.CallInfos.front().Args.size(), 3u) << C.str();
      bool Bound = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::STORE && Op.Inputs[1].isConst() &&
              Op.Inputs[1].ConstVal == SiteTable)
            Bound |= Op.Inputs[1].Provenance ==
                     ConstantAddressProvenance::DataAddress;
      EXPECT_EQ(Bound, K == Plain) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, LoggerNameScanRequiresTheValidatedTemplate) {
  enum Case { Valid, WrongByte, WrongTail, WrongBranch, OtherTemplate };
  for (auto K : {Valid, WrongByte, WrongTail, WrongBranch, OtherTemplate}) {
    SCOPED_TRACE(K);
    // clang-format off
    std::vector<uint8_t> Code{
      0x53,0x55,0x48,0x83,0xec,0x18,0x48,0x89,0xfd,0x48,0x89,0xf3,
      0x48,0x89,0xf7,0xbe,'%',0,0,0,0xe8,0,0,0,0}; // strchr(name,'%')
    const auto First=Code.size();
    Code.insert(Code.end(),{0x48,0x85,0xc0,0x74,0,
      0x80,0x78,1,uint8_t(K==WrongByte?'u':'d'),0x75,0,
      0x48,0x8d,0x78,uint8_t(K==WrongTail?3:2),0xbe,'%',0,0,0,
      0xe8,0,0,0,0}); // strchr(match+2,'%')
    const auto Last=Code.size();
    Code.insert(Code.end(),{0x48,0x85,0xc0,uint8_t(K==WrongBranch?0x74:0x75),0,
      0x48,0x8d,0x54,0x24,0x0c,0x48,0x89,uint8_t(K==OtherTemplate?0xee:0xde),
      0x48,0x89,0xef,0x48,0x89,0xe9, // RCX is not a second destination
      0xe8,0,0,0,0});
    const auto Done=Code.size();
    Code.insert(Code.end(),{0x48,0x83,0xc4,0x18,0x5d,0x5b,0xc3});
    const auto Search=Code.size();
    Code.insert(Code.end(),{0x48,0x89,0xf8,0x48,0x01,0xf0,0xc3});
    const auto Scan=Code.size();
    Code.insert(Code.end(),{0x48,0x89,0xf8,0x48,0x01,0xf0,0x48,0x89,0x54,0x24,0xf8,0x48,0x89,0x4c,0x24,0xf0,
      0x4c,0x89,0x44,0x24,0xe8,0x4c,0x89,0x4c,0x24,0xe0,0x31,0xc0,0xc3});
    // clang-format on
    for (auto Off : {First, Last})
      llvm::support::endian::write32le(Code.data() + Off - 4, Search - Off);
    for (auto Off : {First + 5, First + 11, Last + 5})
      Code[Off - 1] = uint8_t(Done - Off);
    llvm::support::endian::write32le(Code.data() + Done - 4, Scan - Done);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Name = "__dev_alloc_name";
    I.Symbols.front().Size = Search;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("strchr", Entry + Search, Scan - Search, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("sscanf", Entry + Scan, 29, true).Origin = NameOrigin::Stated;
    markLinkedKernel(I);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 3u) << C.str();
      const auto &Call = F.CallInfos.back();
      if (K == Valid)
        EXPECT_EQ(Call.Args.size(), 3u) << C.str();
      else
        EXPECT_GE(Call.Args.size(), 4u) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, LoggerLoopNeedsEveryStackFormatToAgree) {
  enum Case { Same, More, Writable };
  for (auto K : {Same, More, Writable}) {
    SCOPED_TRACE(K);
    // The original context, the names and the loop count survive the
    // call. RCX carries a value on entry but is clobbered on a backedge.
    // clang-format off
    std::vector<uint8_t> Code{
        0x53, 0x55, 0x41, 0x54, 0x48, 0x83, 0xec, 0x10,
        0x48, 0x89, 0xfb, 0x48, 0x89, 0xf5, 0x41, 0x89, 0xd4,
        0x48, 0x89, 0xd1,                       // mov rcx,rdx
        0x48, 0xc7, 0x04, 0x24, 0,0,0,0};       // mov [rsp],first
    llvm::support::endian::write32le(Code.data()+Code.size()-4, SiteTable);
    const auto Loop = Code.size();
    Code.insert(Code.end(), {
        0x48, 0x8b, 0x55, 0,                     // mov rdx,[rbp]
        0x48, 0x8b, 0x34, 0x24,                  // mov rsi,[rsp]
        0x48, 0x89, 0xdf,                        // mov rdi,rbx
        0xe8, 0,0,0,0});
    const auto Next = Code.size();
    // Bypass the update in some iterations; the loop can also
    // see the previous value on a path with no intervening store.
    Code.insert(Code.end(), {0x41,0x83,0xfc,2,0x74,8});
    Code.insert(Code.end(), {0x48,0xc7,0x04,0x24,0,0,0,0});
    llvm::support::endian::write32le(Code.data()+Code.size()-4, SiteTable+4);
    Code.insert(Code.end(), {0x48,0x83,0xc5,8,0x41,0xff,0xcc,0x75,0});
    Code.back()=uint8_t(Loop-Code.size());
    Code.insert(Code.end(),{0x48,0x83,0xc4,0x10,0x41,0x5c,0x5d,0x5b,0xc3});
    const auto Target = Code.size();
    llvm::support::endian::write32le(Code.data()+Next-4,Target-Next);
    Code.insert(Code.end(), {
        0x48,0x89,0xf8,0x48,0x01,0xf0, // read context and format
        0x48,0x89,0x54,0x24,0xf8,0x48,0x89,0x4c,0x24,0xf0,
        0x4c,0x89,0x44,0x24,0xe8,0x4c,0x89,0x4c,0x24,0xe0,0xc3});
    // clang-format on
    auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 12);
    I.Symbols.front().Size = Target;
    I.addSymbol("audit_log_format", Entry + Target, 27, true).Origin =
        NameOrigin::Stated;
    if (K != Writable) {
      I.Segments.back().Flags = SegmentFlags::Readable;
      for (auto &S : I.Sections)
        if (S.Name == ".rodata")
          S.Flags = SegmentFlags::Readable;
    }
    const char Formats[] = "%s\0\0 %s%s";
    auto *Data = I.Segments.back().Data.data();
    std::copy_n(Formats, sizeof(Formats), Data);
    if (K != More)
      Data[7] = 0;
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto N = F.CallInfos.front().Args.size();
      if (K == Same) {
        EXPECT_EQ(N, 3u) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      } else
        EXPECT_GE(N, 4u) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, LoggerSpillsAreNotForwardedParameters) {
  // Only the context is forwarded. The level and a string with no
  // conversions are local. The omitted logger saves RCX, R8 and R9.
  std::vector<uint8_t> Code{0xbe, 1, 0,    0, 0, 0xba, 0, 0,
                            0,    0, 0xe8, 1, 0, 0,    0, 0xc3};
  llvm::support::endian::write32le(Code.data() + 6, SiteTable);
  const size_t Target = Code.size();
  Code.insert(Code.end(), {0x48, 0x89, 0x4c, 0x24, 0xf8, 0x4c, 0x89, 0x44, 0x24,
                           0xf0, 0x4c, 0x89, 0x4c, 0x24, 0xe8, 0xc3});
  auto I = linkedSiteImage(Arch::X64, std::move(Code), ".rodata", 4);
  I.Symbols.front().Size = Target;
  I.addSymbol("fscrypt_msg", Entry + Target, 16, true).Origin =
      NameOrigin::Stated;
  I.Segments.back().Flags = SegmentFlags::Readable;
  for (auto &S : I.Sections)
    if (S.Name == ".rodata")
      S.Flags = SegmentFlags::Readable;
  I.Segments.back().Data[0] = 'x';
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    EXPECT_EQ(F.Params.size(), 1u) << C.str();
    EXPECT_TRUE(C.contains("fscrypt_msg(")) << C.str();
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos.front().Args.size(), 3u);
    }
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, MixedLoggerPrefixesDoNotConsumeSpareRegisters) {
  // The module name is a pointer; a line number and an optional status
  // are unsigned words. Device errors and buffer offsets are signed.
  const struct {
    const char *Name;
    uint8_t Fixed;
    bool Returns;
    bool Signed;
  } Cases[] = {
      {"acpi_info", 1, false, false},
      {"acpi_error", 3, false, false},
      {"acpi_warning", 3, false, false},
      {"acpi_bios_error", 3, false, false},
      {"acpi_bios_warning", 3, false, false},
      {"acpi_exception", 4, false, false},
      {"xenbus_dev_error", 3, false, true},
      {"xenbus_dev_fatal", 3, false, true},
      {"sysfs_emit_at", 3, true, true},
      {"dev_err_probe", 3, true, true},
      {"__request_module", 2, true, false},
  };
  for (const auto &Test : Cases) {
    SCOPED_TRACE(Test.Name);
    for (Arch A : {Arch::X64, Arch::X86}) {
      const unsigned Count = Test.Fixed + 1;
      std::vector<uint8_t> B;
      if (A == Arch::X64) {
        // One more register than the format and prefix consume.
        constexpr uint8_t Mov[] = {0xbf, 0xbe, 0xba, 0xb9, 0xb8, 0xb9};
        for (unsigned K = 0; K <= Count; ++K) {
          if (K >= 4)
            B.push_back(0x41);
          B.insert(B.end(), {Mov[K], uint8_t(K + 1), 0, 0, 0});
        }
        llvm::support::endian::write32le(B.data() + (Test.Fixed - 1) * 5 + 1,
                                         SiteTable);
      } else {
        // Even under regparm(3) a variadic call is entirely stack based.
        // One older word is a caller local, not another vararg.
        B.insert(B.end(), {0x6a, 0x7b});
        for (unsigned K = Count; K; --K)
          B.insert(B.end(), {0x68, uint8_t(K), 0, 0, 0});
        llvm::support::endian::write32le(B.data() + 8, SiteTable);
      }
      const size_t Call = B.size();
      B.insert(B.end(), {0xe8, 0, 0, 0, 0});
      if (A == Arch::X86)
        B.insert(B.end(), {0x83, 0xc4, uint8_t(4 * (Count + 1))});
      B.push_back(0xc3);
      const auto Target = B.size();
      llvm::support::endian::write32le(B.data() + Call + 1, Target - Call - 5);
      B.push_back(0xc3);
      auto I = linkedSiteImage(A, std::move(B), ".rodata", 4);
      I.Symbols.front().Size = Target;
      I.addSymbol(Test.Name, Entry + Target, 1, true).Origin =
          NameOrigin::Stated;
      I.Segments.back().Flags = SegmentFlags::Readable;
      for (auto &Section : I.Sections)
        if (Section.Name == ".rodata")
          Section.Flags = SegmentFlags::Readable;
      I.Segments.back().Data[0] = '%';
      I.Segments.back().Data[1] = 'u';
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        unsigned Seen = 0;
        for (const auto &Block : F.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL) {
              ++Seen;
              EXPECT_EQ(Op.Output.Size != 0, Test.Returns) << C.str();
              if (A == Arch::X64) {
                EXPECT_TRUE(Op.ExactArguments);
                EXPECT_EQ(Op.NumInputs, Count + 1) << C.str();
              }
            }
        EXPECT_EQ(Seen, 1u);
        if (F.CallInfos.empty())
          return;
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &CI = F.CallInfos.front();
        EXPECT_EQ(CI.Args.size(), Count) << C.str();
        EXPECT_EQ(CI.VarArgFixedCount, Test.Fixed);
        ASSERT_TRUE(CI.SourceCalleeType) << C.str();
        const auto &Params = CI.SourceCalleeType->ParamTypes;
        ASSERT_EQ(Params.size(), Test.Fixed);
        EXPECT_EQ(Params.back()->Kind, NdTypeKind::Ptr);
        for (unsigned K = Test.Fixed == 2 ? 0 : 1; K + 1 < Test.Fixed; ++K) {
          EXPECT_EQ(Params[K]->Kind, NdTypeKind::Int);
          EXPECT_EQ(Params[K]->Size, K ? 4u : 1u);
          EXPECT_EQ(Params[K]->IsSigned, Test.Signed);
        }
      });
    }
  }
}

TEST(X86LinuxKernelSource, NullFormatDoesNotAliasAnotherEntryAtZero) {
  // A second function reads a per-CPU template at VA zero. Sharing the
  // output unit must not turn kobject_add(obj, parent, NULL) into &data.
  auto I =
      linkedSiteImage(Arch::X64,
                      {0x31, 0xd2,             // xor edx,edx
                       0xe8, 1, 0, 0, 0, 0xc3, // call kobject_add; ret
                       0xc3,                   // kobject_add
                       0x8b, 0x04, 0x25, 0, 0, 0, 0, 0xc3}, // mov eax,[0]; ret
                      ".rodata", 1);
  I.Symbols.front().Size = 8;
  I.addSymbol("kobject_add", Entry + 8, 1, true).Origin = NameOrigin::Stated;
  I.addSymbol("read_template", Entry + 9, 8, true).Origin = NameOrigin::Stated;
  Segment Zero;
  Zero.VA = 0;
  Zero.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Zero.Size = Zero.FileSz = 32;
  Zero.Data.resize(32);
  I.Segments.insert(I.Segments.begin(), std::move(Zero));
  I.LoadsAtLinkAddress = true;
  I.addSymbol("template_bytes", 0, 32, false).Origin = NameOrigin::Stated;
  readX86LinuxPatchSites(I);
  llvm::LLVMContext Ctx;
  PipelineOptions O;
  O.EmitDumpOutput = false;
  O.SourceProjection = true;
  O.OnlyFunctionEntries.insert(Entry);
  auto R = Pipeline().run(I, Ctx, O);
  ASSERT_TRUE(R.Success) << R.Error;
  ASSERT_EQ(R.HighFuncs.size(), 1u);
  bool Checked = false;
  for (const auto &Stmt : R.HighFuncs.front().Body)
    forEachExpr(Stmt, [&](const ExprPtr &E) {
      if (!E || E->CallAddr != Entry + 8)
        return;
      ASSERT_EQ(E->Operands.size(), 3u);
      const HighExpr *Format = E->Operands.back().get();
      if (Format->Kind == ExprKind::Cast)
        Format = Format->Operands.front().get();
      ASSERT_EQ(Format->Kind, ExprKind::Const);
      EXPECT_EQ(Format->ConstVal, 0u);
      EXPECT_EQ(Format->ConstProvenance, ConstantAddressProvenance::Scalar);
      Checked = true;
    });
  EXPECT_TRUE(Checked);
  checkKernelProjection(
      I,
      [](const MedFunc &, llvm::StringRef Text) {
        const auto Call = Text.rsplit("kobject_add(").second.split(';').first;
        const auto Format = Call.rsplit(',').second.trim().rtrim(")");
        EXPECT_TRUE(Format == "0" || Format.ends_with(")0")) << Text.str();
        EXPECT_FALSE(Call.contains("__builtin_trap")) << Text.str();
      },
      Entry + 9);
}

TEST(X86LinuxKernelSource, KernelFormatSlotAndScanDestinations) {
  // Keep an extra register/stack word beyond every proven argument list.
  // For scanf, a width or a length changes the destination, not its carrier.
  const struct {
    const char *Name;
    const char *Literal;
    unsigned Fixed;
    unsigned Format;
    unsigned Named;
    NdTypeKind Result;
  } Cases[] = {
      {"sscanf", "%*u %63[^,],%llu%n%%", 2, 1, 3, NdTypeKind::Int},
      {"sscanf", "%15s", 2, 1, 1, NdTypeKind::Int},
      {"sscanf", "%*s %% %hx", 2, 1, 1, NdTypeKind::Int},
      {"xenbus_scanf", "%llu", 4, 3, 1, NdTypeKind::Int},
      {"xenbus_printf", "%u", 4, 3, 1, NdTypeKind::Int},
      {"alloc_workqueue", "worker/%d", 3, 0, 1, NdTypeKind::Ptr},
      {"kthread_create_on_node", "worker", 4, 3, 0, NdTypeKind::Ptr},
      {"logfc", "%s", 4, 3, 1, NdTypeKind::Void},
      {"__btf_verifier_log_type", "%x", 4, 3, 1, NdTypeKind::Void},
      {"__btf_verifier_log_type", nullptr, 4, 3, 0, NdTypeKind::Void},
      {"btf_verifier_log_vsi", nullptr, 4, 3, 0, NdTypeKind::Void},
      {"btf_verifier_log_member", nullptr, 4, 3, 0, NdTypeKind::Void},
      {"fscrypt_msg", "%p", 3, 2, 1, NdTypeKind::Void},
      {"fsverity_msg", "%s", 3, 2, 1, NdTypeKind::Void},
      {"pnp_printf", "%d", 2, 1, 1, NdTypeKind::Int},
      {"slab_fix", "%u", 2, 1, 1, NdTypeKind::Void},
      {"seq_buf_printf", "%zu", 2, 1, 1, NdTypeKind::Int},
      {"device_create", "device", 5, 4, 0, NdTypeKind::Ptr},
      {"warn_alloc", "%p", 3, 2, 1, NdTypeKind::Void},
      {"verbose_linfo", "%s", 3, 2, 1, NdTypeKind::Void},
      {"btf_verifier_log_member", "%u", 4, 3, 1, NdTypeKind::Void},
      {"tomoyo_addprintf", "%ld", 3, 2, 1, NdTypeKind::Void},
      {"dump_stack_set_arch_desc", "%u", 1, 0, 1, NdTypeKind::Void},
      {"__quota_error", "%ld", 3, 2, 1, NdTypeKind::Void},
      {"bdi_register", "%s", 2, 1, 1, NdTypeKind::Int},
      {"iommu_device_sysfs_add", "io%u", 4, 3, 1, NdTypeKind::Int},
      {"audit_log", "%d", 4, 3, 1, NdTypeKind::Void},
      {"xenbus_switch_fatal", "%d", 4, 3, 1, NdTypeKind::Void},
      {"acpi_ut_predefined_warning", "node", 5, 4, 0, NdTypeKind::Void},
      {"acpi_ut_predefined_bios_error", "node", 5, 4, 0, NdTypeKind::Void},
      {"acpi_ut_predefined_info", "node", 5, 4, 0, NdTypeKind::Void},
      {"cpu_device_create", "cpu%d", 4, 3, 1, NdTypeKind::Ptr},
      {"clkdev_create", "clk%u", 3, 2, 1, NdTypeKind::Ptr},
      {"clkdev_hw_create", nullptr, 3, 2, 0, NdTypeKind::Ptr},
      {"kobject_add", nullptr, 3, 2, 0, NdTypeKind::Int},
      {"kobject_set_name", nullptr, 2, 1, 0, NdTypeKind::Int},
      {"kobject_init_and_add", nullptr, 4, 3, 0, NdTypeKind::Int},
      {"btf_show", ",", 2, 1, 0, NdTypeKind::Void},
      {"btf_show", "%s%s%s", 2, 1, 3, NdTypeKind::Void},
      {"dynamic_dname", "%s", 3, 2, 1, NdTypeKind::Ptr},
      {"kthread_create_worker", "%u", 2, 1, 1, NdTypeKind::Ptr},
      {"kthread_create_worker_on_cpu", "%u", 3, 2, 1, NdTypeKind::Ptr},
      {"led_trigger_snprintf", "%d", 3, 2, 1, NdTypeKind::Int},
  };
  for (const auto &Test : Cases) {
    SCOPED_TRACE(Test.Name);
    for (Arch A : {Arch::X64, Arch::X86}) {
      SCOPED_TRACE(static_cast<int>(A));
      const unsigned Count = Test.Fixed + Test.Named;
      const bool Stack = A == Arch::X86;
      std::vector<uint8_t> B;
      for (unsigned I = 0; I <= Count; ++I) {
        const unsigned K = Stack ? Count - I : I;
        constexpr uint8_t Mov[] = {0xbf, 0xbe, 0xba, 0xb9, 0xb8, 0xb9};
        if (!Stack && K >= 4)
          B.push_back(0x41);
        B.push_back(Stack ? 0x68 : Mov[K]);
        B.resize(B.size() + 4);
        const auto Format = Test.Literal ? SiteTable : 0;
        llvm::support::endian::write32le(B.data() + B.size() - 4,
                                         K == Test.Format ? Format : K + 1);
      }
      B.insert(B.end(), {0xe8, uint8_t(Stack ? 4 : 1), 0, 0, 0});
      if (Stack)
        B.insert(B.end(), {0x83, 0xc4, uint8_t(4 * (Count + 1))});
      B.insert(B.end(), {0xc3, 0xc3});
      const size_t Target = B.size() - 1;
      llvm::StringRef Format(Test.Literal ? Test.Literal : "");
      auto I = linkedSiteImage(A, std::move(B), ".rodata", Format.size() + 1);
      I.Symbols.front().Size = Target;
      I.addSymbol(Test.Name, Entry + Target, 1, true).Origin =
          NameOrigin::Stated;
      I.Segments.back().Flags = SegmentFlags::Readable;
      for (auto &Sec : I.Sections)
        if (Sec.Name == ".rodata")
          Sec.Flags = SegmentFlags::Readable;
      std::copy(Format.begin(), Format.end(), I.Segments.back().Data.begin());
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
        if (F.CallInfos.empty())
          return;
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &CI = F.CallInfos.front();
        EXPECT_EQ(CI.Args.size(), Count) << Text.str();
        EXPECT_EQ(CI.VarArgFixedCount, Test.Fixed);
        ASSERT_TRUE(CI.SourceCalleeType);
        const auto &Proto = *CI.SourceCalleeType;
        ASSERT_EQ(Proto.ParamTypes.size(), Test.Fixed);
        EXPECT_EQ(Proto.ParamTypes[Test.Format]->Kind, NdTypeKind::Ptr);
        ASSERT_TRUE(Proto.RetType);
        EXPECT_EQ(Proto.RetType->Kind, Test.Result);
        if (llvm::StringRef(Test.Name).starts_with("acpi_ut_predefined_")) {
          EXPECT_EQ(Proto.ParamTypes[1]->Size, 4u);
          EXPECT_EQ(Proto.ParamTypes[2]->Kind, NdTypeKind::Ptr);
          EXPECT_EQ(Proto.ParamTypes[3]->Size, 2u);
          EXPECT_FALSE(Proto.ParamTypes[3]->IsSigned);
        }
        if (llvm::StringRef(Test.Name) == "audit_log") {
          EXPECT_FALSE(Proto.ParamTypes[1]->IsSigned);
          EXPECT_TRUE(Proto.ParamTypes[2]->IsSigned);
        }
        if (!Test.Format && Test.Fixed == 3) {
          EXPECT_EQ(Proto.ParamTypes[1]->Size, 4u);
          EXPECT_FALSE(Proto.ParamTypes[1]->IsSigned);
          EXPECT_TRUE(Proto.ParamTypes[2]->IsSigned);
        }
      });
    }
  }
}

TEST(X86LinuxKernelSource, FormatPointerTailKeepsTheStringNotItsIntegerBits) {
  // alloc_workqueue("%s", flags, max_active, "worker"). No register or
  // stack position alone distinguishes the last operand from a plain int.
  for (Arch A : {Arch::X64, Arch::X86}) {
    SCOPED_TRACE(static_cast<int>(A));
    const bool Stack = A == Arch::X86;
    std::vector<uint8_t> B;
    constexpr uint8_t Mov[] = {0xbf, 0xbe, 0xba, 0xb9};
    const uint32_t Inputs[] = {SiteTable, 8, 1, SiteTable + 3};
    for (unsigned I = 0; I < 4; ++I) {
      const unsigned K = Stack ? 3 - I : I;
      B.push_back(Stack ? 0x68 : Mov[K]);
      B.resize(B.size() + 4);
      llvm::support::endian::write32le(B.data() + B.size() - 4, Inputs[K]);
    }
    B.insert(B.end(), {0xe8, uint8_t(Stack ? 4 : 1), 0, 0, 0});
    if (Stack)
      B.insert(B.end(), {0x83, 0xc4, 16});
    B.insert(B.end(), {0xc3, 0xc3});
    const auto Target = B.size() - 1;
    constexpr char Text[] = "%s\0worker";
    auto I = linkedSiteImage(A, std::move(B), ".rodata", sizeof(Text));
    I.Symbols.front().Size = Target;
    I.addSymbol("alloc_workqueue", Entry + Target, 1, true).Origin =
        NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &Sec : I.Sections)
      if (Sec.Name == ".rodata")
        Sec.Flags = SegmentFlags::Readable;
    std::copy(std::begin(Text), std::end(Text), I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      if (!F.CallInfos.empty()) {
        const auto &CI = F.CallInfos.front();
        const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
        EXPECT_TRUE(Op.ExactArguments);
        EXPECT_NE(Op.ExactPointerInputs & (1u << 3), 0u);
      }
      EXPECT_TRUE(C.contains("\"worker\"")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, InvalidScanFormatNeverBindsAPartialList) {
  for (llvm::StringRef Literal :
       {"%d %", "%d %0s", "%d %k", "%d %lf", "%d %*5[a]", "%d %[]", "%d %5[^]",
        "%d %3[ab", "%d %65537s", "%d %2$u"}) {
    SCOPED_TRACE(Literal.str());
    // A first valid conversion never proves that only RDX is required.
    auto I = linkedSiteImage(Arch::X64,
                             {0xbe, 0, 0, 0, 0,    0xba, 3, 0, 0, 0,    0xb9,
                              4,    0, 0, 0, 0xe8, 1,    0, 0, 0, 0xc3, 0xc3},
                             ".rodata", Literal.size() + 1);
    I.Symbols.front().Size = 21;
    I.addSymbol("sscanf", Entry + 21, 1, true).Origin = NameOrigin::Stated;
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 1,
                                     SiteTable);
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &Sec : I.Sections)
      if (Sec.Name == ".rodata")
        Sec.Flags = SegmentFlags::Readable;
    std::copy(Literal.begin(), Literal.end(), I.Segments.back().Data.begin());
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      unsigned Calls = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Calls;
            EXPECT_FALSE(Op.ExactArguments) << C.str();
          }
      EXPECT_EQ(Calls, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, RestoreTransferNeedsEveryPrivateRegisterLoad) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool WrongSlot : {false, true}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(WrongSlot);
      const bool Wide = A == Arch::X64;
      const unsigned Word = Wide ? 8 : 4;
      Segment Data;
      Data.VA = Entry + 0x2000;
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Data.Data.resize(64);
      Data.Size = Data.FileSz = Data.Data.size();
      std::vector<uint8_t> Code;
      std::vector<const char *> Names;
      const auto Load = [&](unsigned Reg, const char *Name) {
        const va_t Slot = Data.VA + Names.size() * Word;
        Names.push_back(Name);
        if (Wide)
          Code.push_back(Reg >= 8 ? 0x4c : 0x48);
        Code.push_back(0x8b);
        Code.push_back(0x05 | ((Reg & 7) << 3));
        const auto At = Code.size();
        Code.resize(At + 4);
        llvm::support::endian::write32le(
            Code.data() + At, Wide ? Slot - (Entry + Code.size()) : Slot);
      };
      // The load order isn't the transfer order.
      Load(Wide ? 3 : 1, "mmu_cr4_features");
      Load(Wide ? 8 : 3, "restore_jump_address");
      Load(Wide ? 9 : 5, WrongSlot ? "other_root" : "restore_cr3");
      if (Wide) {
        Load(2, "restore_pblist");
        Load(0, "temp_pgt");
      }
      Load(Wide ? 1 : 0, "relocated_restore_code");
      Code.push_back(0xff);
      Code.push_back(Wide ? 0xe1 : 0xe0);
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Name = "restore_image";
      I.Symbols.front().Origin = NameOrigin::Stated;
      for (size_t K = 0; K < Names.size(); ++K)
        I.addSymbol(Names[K], Data.VA + K * Word, Word, false).Origin =
            NameOrigin::Stated;
      I.Segments.push_back(std::move(Data));
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
        const auto &Call = F.CallInfos.front();
        const auto &Op = F.Blocks[Call.BlockId].Ops[Call.OpIdx];
        EXPECT_TRUE(Call.IsIndirect);
        EXPECT_TRUE(Op.IsTailCall);
        EXPECT_EQ(bool(Op.IntegerCallSignature), !WrongSlot) << C.str();
        if (!WrongSlot) {
          EXPECT_EQ(Call.Args.size(), Wide ? 5u : 3u) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
          EXPECT_TRUE(F.Params.empty()) << C.str();
        }
      });
    }
}

TEST(X86LinuxKernelSource, KernelNullaryWordDoesNotConsumeScratchRegisters) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (const char *Name :
         {"acpi_tb_resize_root_table_list", "acpi_tb_initialize_facs",
          "acpi_tb_load_namespace", "get_next_ino", "gnttab_max_grant_frames",
          "gnttab_setup", "gnttab_resume", "gnttab_init", "syscore_suspend",
          "swsusp_arch_suspend", "restore_image"}) {
      SCOPED_TRACE(Name);
      // A live caller-saved word precedes a status(void) call.
      auto I = image(A, BinaryFormat::ELF,
                     {uint8_t(A == Arch::X64 ? 0xbf : 0xb8), 9, 0, 0, 0, 0xe8,
                      1, 0, 0, 0, 0xc3, 0x31, 0xc0, 0xc3});
      I.Symbols.front().Size = 11;
      I.addSymbol(Name, Entry + 11, 3, true).Origin = NameOrigin::Stated;
      checkKernelProjection(I, [Name](const MedFunc &F, llvm::StringRef C) {
        unsigned Seen = 0;
        for (const auto &Block : F.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL) {
              ++Seen;
              ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
              EXPECT_TRUE(Op.IntegerCallSignature->Parameters.empty());
              EXPECT_EQ(Op.Output.Size, 4u);
            }
        EXPECT_EQ(Seen, 1u);
        EXPECT_TRUE(C.contains(std::string(Name) + "()")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, NullaryStatusTailAfterVoidCallUsesNoScratch) {
  for (Arch A : {Arch::X64, Arch::X86}) {
    SCOPED_TRACE(static_cast<int>(A));
    auto I =
        image(A, BinaryFormat::ELF,
              {0xe8, 5, 0, 0, 0, 0xe9, 1, 0, 0, 0, 0xc3, 0x31, 0xc0, 0xc3});
    I.Symbols.front().Size = 10;
    I.addSymbol("gnttab_request_version", Entry + 10, 1, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("gnttab_setup", Entry + 11, 3, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      EXPECT_TRUE(F.Params.empty()) << C.str();
      unsigned Calls = 0;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Calls;
            ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
            EXPECT_TRUE(Op.IntegerCallSignature->Parameters.empty());
            EXPECT_EQ(Op.Output.Size, Op.IsTailCall ? 4u : 0u);
          }
      EXPECT_EQ(Calls, 2u);
      EXPECT_TRUE(C.contains("gnttab_setup()")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, RepeatedIndexedFieldsUseTheCopyBackObject) {
  enum Case { Match, OtherIndex, PartialCopy, Unstated, DifferentSize };
  for (auto A : {Arch::X86, Arch::X64})
    for (auto K : {Match, OtherIndex, PartialCopy, Unstated, DifferentSize}) {
      SCOPED_TRACE(unsigned(A));
      SCOPED_TRACE(K);
      // Copy the selected fields into a buffer, then the entire buffer
      // back. ADD and LEA must use the same coordinate system.
      std::vector<uint8_t> Code{0x8b, 0x30, 0x8b, 0x48,
                                4}; // esi,ecx = [ax],[ax+4]
      auto Address = [&](uint8_t Opcode, uint8_t ModRM, uint32_t Base) {
        if (A == Arch::X64)
          Code.push_back(0x48);
        Code.insert(Code.end(), {Opcode, ModRM, 0, 0, 0, 0});
        llvm::support::endian::write32le(Code.data() + Code.size() - 4, Base);
      };
      Address(0x8d, K == OtherIndex ? 0xb8 : 0xbe,
              SiteTable);                    // lea di,[si+buffer]
      Address(0x81, 0xc6, SiteData);         // add si,object
      Code.insert(Code.end(), {0xf3, 0xa4}); // rep movsb
      if (A == Arch::X64)
        Code.push_back(0x48);
      Code.insert(Code.end(), {0x83, 0xc0, 8, 0xff, 0xca, 0x75,
                               0}); // add ax,8; dec edx; jne
      Code.back() = uint8_t(-Code.size());
      Address(0xc7, 0xc6, SiteTable);
      Address(0xc7, 0xc7, SiteData);
      Code.insert(Code.end(), {0xb9, uint8_t(K == PartialCopy ? 3 : 4), 0, 0, 0,
                               0xf3, 0xa5, 0xc3}); // rep movsd; ret
      auto I = linkedSiteImage(A, std::move(Code), ".data.buffer", 16);
      I.LoadsAtLinkAddress = true;
      I.addSymbol("buffer", SiteTable, 16, false).Origin = NameOrigin::Stated;
      auto &Object =
          I.addSymbol("object", SiteData, K == DifferentSize ? 8 : 16, false);
      Object.Origin = NameOrigin::Stated;
      Object.IsBoundaryGuess = K == Unstated;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        bool Found = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead && Op.Opcode == NdOp::INT_ADD &&
                Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == SiteData) {
              Found = true;
              EXPECT_EQ(Op.Inputs[1].Provenance ==
                            ConstantAddressProvenance::DataAddress,
                        K == Match);
            }
        ASSERT_TRUE(Found);
        if (K == Match)
          for (auto Line : llvm::split(Text, '\n'))
            if (Line.contains("__builtin_ia32_rep_movs")) {
              EXPECT_FALSE(Line.contains("0x" + llvm::utohexstr(SiteData)))
                  << Line.str();
              EXPECT_FALSE(Line.contains(std::to_string(SiteData)))
                  << Line.str();
            }
      });
    }
}

TEST(X86LinuxKernelSource, RepeatedAccessUsesDataWithinMixedLoad) {
  for (bool Copy : {false, true}) {
    SCOPED_TRACE(Copy);
    // The destination register came through a scalar copy. Reading the
    // same bytes through RIP must observe the store at the moved address.
    // clang-format off
    auto I = linkedSiteImage(Arch::X64,
        {0x48, 0xc7, 0xc2, 0, 0, 0, 0,  // mov rdx,destination
         0x48, 0xc7, 0xc6, 0, 0, 0, 0,  // mov rsi,source
         0x31, 0xc0,                    // xor eax,eax
         0xb9, 4, 0, 0, 0,              // mov ecx,4
         0x48, 0x89, 0xd7,              // mov rdi,rdx
         0xf3, uint8_t(Copy ? 0xa5 : 0xab), // rep movsd / stosd
         0x8b, 0x05, 0, 0, 0, 0, 0xc3}, // mov eax,[rip+destination]; ret
        ".rodata", 16);
    // clang-format on
    auto *Code = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Code + 3, SiteData);
    llvm::support::endian::write32le(Code + 10, SiteTable);
    llvm::support::endian::write32le(Code + 28, SiteData - (Entry + 32));
    auto &Load = I.Segments.back();
    Load.Flags = Load.Flags | SegmentFlags::Executable;
    Load.Data.resize(SiteData - SiteTable);
    Load.FileSz = Load.Data.size();
    auto &Destination = I.Sections.back();
    Destination.Name = ".bss";
    Destination.FileSz = 0;
    I.LoadsAtLinkAddress = true;
    I.addSymbol("bits", SiteData, 16, false).Origin = NameOrigin::Stated;
    I.addSymbol("words", SiteTable, 16, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef Text) {
      for (auto Line : llvm::split(Text, '\n')) {
        if (!Line.contains("__builtin_ia32_rep_") &&
            !Line.contains("__builtin_mem"))
          continue;
        const auto HasRawAddress = [&](va_t Address) {
          return Line.contains("(0x" + llvm::utohexstr(Address) + ")") ||
                 Line.contains("(" + std::to_string(Address) + ")");
        };
        EXPECT_FALSE(HasRawAddress(SiteData)) << Line.str();
        if (Copy)
          EXPECT_FALSE(HasRawAddress(SiteTable)) << Line.str();
        return;
      }
      FAIL() << Text.str();
    });
  }
}

// Both the branch and the SETcc fixtures compare a native link against a
// literal. Only the exact comparison can acquire a relocation.
std::vector<uint8_t> listHeadCompare(Arch A, unsigned Width, va_t Load,
                                     va_t Head) {
  std::vector<uint8_t> Code;
  if (Width == 8)
    Code.push_back(0x48);
  Code.insert(Code.end(), {0x8b, 0x05, 0, 0, 0, 0}); // mov eax/rax,[load]
  llvm::support::endian::write32le(Code.data() + Code.size() - 4,
                                   A == Arch::X64 ? Load - (Entry + Code.size())
                                                  : Load);
  if (Width == 8)
    Code.push_back(0x48);
  Code.insert(Code.end(), {0x3d, 0, 0, 0, 0}); // cmp eax/rax,head
  llvm::support::endian::write32le(Code.data() + Code.size() - 4, Head);
  return Code;
}

void addListHead(BinaryImage &I, va_t Head, va_t Prev) {
  const auto Word = I.getPointerSize();
  auto *Data = I.Segments.back().Data.data() + (Head - SiteTable);
  if (Word == 8) {
    llvm::support::endian::write64le(Data, Head);
    llvm::support::endian::write64le(Data + Word, Prev);
  } else {
    llvm::support::endian::write32le(Data, Head);
    llvm::support::endian::write32le(Data + Word, Prev);
  }
  I.addSymbol("pending", Head, 2 * Word, false).Origin = NameOrigin::Stated;
}

TEST(X86LinuxKernelSource, ListHeadContainerRequiresTheSameField) {
  enum Case { Subtract, Lea, OtherField, OtherLimit, NotCircular };
  for (auto A : {Arch::X86, Arch::X64}) {
    for (auto K : {Subtract, Lea, OtherField, OtherLimit, NotCircular}) {
      SCOPED_TRACE(K);
      const bool Wide = A == Arch::X64;
      SCOPED_TRACE(Wide);
      constexpr uint32_t Head = SiteTable + 0x40;
      std::vector<uint8_t> Code;
      if (Wide)
        Code = {0x48, 0x8b, 0x05}; // mov rax, [rip + head]
      else
        Code = {0xa1}; // mov eax, [head]
      const auto PutWord = [&](uint32_t Value) {
        Code.resize(Code.size() + 4);
        llvm::support::endian::write32le(Code.data() + Code.size() - 4, Value);
      };
      const auto Emit = [&](std::initializer_list<uint8_t> Bytes) {
        if (Wide)
          Code.push_back(0x48);
        Code.insert(Code.end(), Bytes);
      };
      PutWord(Wide ? Head - Entry - 7 : Head);
      if (K == Lea)
        Emit({0x8d, 0x40, 0xec}); // lea acc, [acc - 20]
      else
        Emit({0x83, 0xe8, 0x14}); // sub acc, 20
      const auto Limit = Head - (K == OtherLimit ? 16 : 20);
      const auto Compare = Code.size();
      Emit({0x3d});
      PutWord(Limit);
      Code.insert(Code.end(), {0x74, uint8_t(Wide ? 10 : 8)}); // je done
      Emit({0x8b, 0x40,
            uint8_t(K == OtherField ? 16 : 20)}); // mov acc, [acc + 20]
      Emit({0x83, 0xe8, 0x14});
      Code.insert(Code.end(), {0xeb, uint8_t(Compare - Code.size() - 2), 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), ".data.head", 0x80);
      I.LoadsAtLinkAddress = true;
      addListHead(I, Head, K == NotCircular ? SiteData : Head);
      bool SawInitializer = false;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        SawInitializer |= C.contains(
            ".w = { (uintptr_t)&pending.b[0], (uintptr_t)&pending.b[0] }");
        bool Canonical = false, Original = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops) {
            if (Op.Dead ||
                (Op.Opcode != NdOp::INT_EQUAL &&
                 Op.Opcode != NdOp::INT_NOTEQUAL) ||
                !Op.Inputs[1].isConst())
              continue;
            const auto &V = Op.Inputs[1];
            Canonical |= V.ConstVal == Head &&
                         V.Provenance == ConstantAddressProvenance::DataAddress;
            Original |= V.ConstVal == Limit;
          }
        EXPECT_EQ(Canonical, K == Subtract || K == Lea) << C.str();
        EXPECT_NE(Original, Canonical) << C.str();
      });
      if (K == Subtract || K == Lea)
        EXPECT_TRUE(SawInitializer);
    }
  }
}

TEST(X86LinuxKernelSource, ListHeadDirectLinkUsesTheNativePointerWidth) {
  enum Case { Match, WrongLink, DifferentObject, Narrow, NotLinked };
  for (auto A : {Arch::X86, Arch::X64}) {
    const bool Wide = A == Arch::X64;
    const unsigned Word = Wide ? 8 : 4;
    for (auto K : {Match, WrongLink, DifferentObject, Narrow, NotLinked}) {
      if (!Wide && K == Narrow)
        continue;
      SCOPED_TRACE(Wide);
      SCOPED_TRACE(K);
      const auto Load = K == DifferentObject ? SiteData : SiteTable;
      auto Code = listHeadCompare(A, K == Narrow ? 4 : Word, Load, SiteTable);
      Code.insert(Code.end(), {0x74, 5, 0xb8, 7, 0, 0, 0, 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), ".data.head", 2 * Word);
      I.LoadsAtLinkAddress = K != NotLinked;
      addListHead(I, SiteTable, K == WrongLink ? SiteData : SiteTable);
      bool SawInitializer = false;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        SawInitializer |= C.contains(
            ".w = { (uintptr_t)&pending.b[0], (uintptr_t)&pending.b[0] }");
        bool Found = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead &&
                (Op.Opcode == NdOp::INT_EQUAL ||
                 Op.Opcode == NdOp::INT_NOTEQUAL) &&
                Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == SiteTable) {
              Found = true;
              EXPECT_EQ(Op.Inputs[1].Provenance ==
                            ConstantAddressProvenance::DataAddress,
                        K == Match)
                  << C.str();
            }
        EXPECT_TRUE(Found) << C.str();
      });
      if (K == Match)
        EXPECT_TRUE(SawInitializer);
    }
  }
}

TEST(X86LinuxKernelSource, ListHeadSetccUsesOnlyTheRetainedField) {
  enum Case { Match, Missing, DifferentOwner, WrongWidth, WrongAddend };
  for (Arch A : {Arch::X86, Arch::X64}) {
    const bool Wide = A == Arch::X64;
    const unsigned Word = Wide ? 8 : 4;
    for (auto K : {Match, Missing, DifferentOwner, WrongWidth, WrongAddend}) {
      if (!Wide && K == WrongAddend)
        continue;
      SCOPED_TRACE(Wide);
      SCOPED_TRACE(K);
      constexpr va_t Head = SiteTable + 16;
      // SETcc consumes the flags; there is no terminating conditional branch.
      auto Code = listHeadCompare(A, Word, Head, Head);
      const auto Field = Code.size() - 4;
      Code.insert(Code.end(), {0x0f, 0x95, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3});
      auto I = linkedSiteImage(A, std::move(Code), ".data.head", 16 + 2 * Word);
      I.LoadsAtLinkAddress = true;
      addListHead(I, Head, Head);
      if (K != Missing) {
        RelocationEntry R;
        R.SectionName = Wide ? ".rela.text" : ".rel.text";
        R.Address = Entry + Field;
        R.HasExplicitAddend = Wide;
        R.Addend = Wide ? Head - SiteTable + (K == WrongAddend ? 4 : 0) : 0;
        R.Type = Wide ? unsigned(llvm::ELF::R_X86_64_32S)
                      : unsigned(llvm::ELF::R_386_32);
        if (K == WrongWidth)
          R.Type = Wide ? unsigned(llvm::ELF::R_X86_64_64)
                        : unsigned(llvm::ELF::R_386_16);
        auto &Sym = R.ELF.emplace().Symbol.emplace();
        Sym.SectionIndex = 1;
        Sym.Type = Wide ? llvm::ELF::STT_SECTION : llvm::ELF::STT_OBJECT;
        Sym.Value = K == DifferentOwner ? SiteData : (Wide ? SiteTable : Head);
        I.Relocations.push_back(std::move(R));
      }
      readX86LinuxPatchSites(I);
      auto It = I.DataAddressRelocOperands.find(Entry + Field);
      ASSERT_EQ(It != I.DataAddressRelocOperands.end(), K == Match);
      if (K == Match)
        EXPECT_EQ(It->second.TargetOwnerVA, SiteTable);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        bool Found = false;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead && Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                Op.Inputs[1].ConstVal == Head &&
                (Op.Opcode == NdOp::INT_SUB || Op.Opcode == NdOp::INT_EQUAL ||
                 Op.Opcode == NdOp::INT_NOTEQUAL)) {
              Found = true;
              EXPECT_EQ(Op.Inputs[1].Provenance ==
                            ConstantAddressProvenance::DataAddress,
                        K == Match)
                  << Text.str();
            }
        EXPECT_TRUE(Found) << Text.str();
      });
    }
  }
}

TEST(X86LinuxKernelSource, PrefetchedListHeadRebasesOnlyAComparedPointer) {
  // list_for_each_entry_safe reads the next pointer before the head test.
  // Empty and populated lists use the same mutable, initially circular head.
  enum Case { Match, OtherCursor, WrongPrev, OtherSize, NotLinked, Guessed };
  for (auto K :
       {Match, OtherCursor, WrongPrev, OtherSize, NotLinked, Guessed}) {
    SCOPED_TRACE(K);
    // clang-format off
    auto I = linkedSiteImage(Arch::X64,
        {0x48, 0x8b, 0x05, 0, 0, 0, 0,           // mov rax,[rip+head]
         0x48, 0x8b, uint8_t(K == OtherCursor ? 0x17 : 0x10), // mov rdx,[rax]
         0x48, 0x3d, 0, 0, 0, 0,                 // cmp rax,head
         0x74, 3, 0x48, 0x89, 0xd0, 0xc3},       // je done; mov rax,rdx; ret
        ".data.head", 32);
    // clang-format on
    I.LoadsAtLinkAddress = K != NotLinked;
    auto *Code = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Code + 3, SiteTable - (Entry + 7));
    llvm::support::endian::write32le(Code + 12, SiteTable);
    auto *Data = I.Segments.back().Data.data();
    llvm::support::endian::write64le(Data, SiteTable);
    llvm::support::endian::write64le(Data + 8, K == WrongPrev ? 0 : SiteTable);
    auto &Head =
        I.addSymbol("events", SiteTable, K == OtherSize ? 32 : 16, false);
    Head.Origin = NameOrigin::Stated;
    Head.IsBoundaryGuess = K == Guessed;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead &&
              (Op.Opcode == NdOp::INT_EQUAL ||
               Op.Opcode == NdOp::INT_NOTEQUAL) &&
              Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == SiteTable) {
            Found = true;
            EXPECT_EQ(Op.Inputs[1].Provenance ==
                          ConstantAddressProvenance::DataAddress,
                      K == Match)
                << Text.str();
          }
      EXPECT_TRUE(Found) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, ListHeadComparisonChecksTheIndexedField) {
  // Compare (object + index) -> next against the separately formed
  // &object[index].next. Neither a nearby field nor another index is
  // interchangeable with the address from which the pointer was read.
  enum Case { Match, OtherIndex, OtherField, NoRelocation };
  for (auto K : {Match, OtherIndex, OtherField, NoRelocation}) {
    SCOPED_TRACE(K);
    const uint32_t Candidate = SiteTable + (K == OtherField ? 8 : 16);
    // clang-format off
    auto I = linkedSiteImage(Arch::X64,
        {0x48, 0x8d, 0x87, 0, 0, 0, 0,             // lea rax,[rdi+object]
         0x48, 0x81, uint8_t(K == OtherIndex ? 0xc6 : 0xc7), 0, 0, 0, 0,
         0x48, 0x8b, 0x40, 16,                     // mov rax,[rax+16]
         0x48, 0x39, uint8_t(K == OtherIndex ? 0xf0 : 0xf8),
         0x75, 3, 0x31, 0xc0, 0xc3, 0xc3},
        ".data.head", 32);
    // clang-format on
    I.LoadsAtLinkAddress = K != NoRelocation;
    auto *Code = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Code + 3, SiteTable);
    llvm::support::endian::write32le(Code + 10, Candidate);
    I.addSymbol("heads", SiteTable, 32, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      unsigned Seen = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.Opcode == NdOp::INT_ADD &&
              Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == Candidate) {
            ++Seen;
            EXPECT_EQ(Op.Inputs[1].Provenance ==
                          ConstantAddressProvenance::DataAddress,
                      K == Match)
                << Text.str();
          }
      EXPECT_EQ(Seen, 1u) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, ListHeadComparisonRelocatesOnlyTheCursorSeed) {
  for (bool Same : {false, true}) {
    SCOPED_TRACE(Same);
    auto I = linkedSiteImage(Arch::X64,
                             {0x31, 0xd2,                     // xor edx,edx
                              0x48, 0xc7, 0xc0, 0,   0, 0, 0, // mov rax,head
                              0x48, 0x03, 0x10,               // add rdx,[rax]
                              0x48, 0x3d, 0,    0,   0, 0,    // cmp rax,head
                              0x75, 5,                        // jne done
                              0x48, 0x89, 0xf8,               // mov rax,rdi
                              0xeb, 0xf0,                     // jmp loop
                              0x48, 0x89, 0xd0, 0xc3},        // ret rdx
                             ".data.head", 32);
    auto *Code = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Code + 5, SiteTable);
    const auto Compare = SiteTable + (Same ? 0 : 16);
    llvm::support::endian::write32le(Code + 14, Compare);
    I.addSymbol("heads", SiteTable, 16, false).Origin = NameOrigin::Stated;
    I.addSymbol("other", SiteTable + 16, 16, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead &&
              (Op.Opcode == NdOp::INT_EQUAL ||
               Op.Opcode == NdOp::INT_NOTEQUAL) &&
              Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == Compare) {
            Found = true;
            EXPECT_EQ(Op.Inputs[1].Provenance ==
                          ConstantAddressProvenance::DataAddress,
                      Same)
                << Text.str();
          }
      EXPECT_TRUE(Found) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, ColdHeadChecksTheParentDereference) {
  for (bool Same : {false, true}) {
    SCOPED_TRACE(Same);
    // clang-format off
    auto I = linkedSiteImage(Arch::X64, {
       0x49, 0xc7, 0xc4, 0, 0, 0, 0,          // mov r12,head
       uint8_t(Same ? 0x49 : 0x48), 0x8b, 4, 0x24, // mov rax,[r12] or [rsp]
       0xeb, 11,                              // jmp cold
       0x49, 0x81, 0xfc, 0, 0, 0, 0,          // cmp r12,head
       0x0f, 0x94, 0xc0, 0xc3,                // sete al; ret
       0xeb, 0xf3},                           // cold: jmp cmp
       ".data.head", 16);
    // clang-format on
    auto *Bytes = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Bytes + 3, SiteTable);
    llvm::support::endian::write32le(Bytes + 16, SiteTable);
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "walk";
    I.Symbols.front().Size = 24;
    I.Entry = Entry + 24;
    I.addSymbol("walk.cold", I.Entry, 2, true).Origin = NameOrigin::Stated;
    I.addSymbol("heads", SiteTable, 16, false).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(x86LinuxColdPart(I, I.Entry));
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead &&
              (Op.Opcode == NdOp::INT_EQUAL ||
               Op.Opcode == NdOp::INT_NOTEQUAL || Op.Opcode == NdOp::INT_SUB) &&
              Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == SiteTable) {
            Found = true;
            EXPECT_EQ(Op.Inputs[1].Provenance ==
                          ConstantAddressProvenance::DataAddress,
                      Same)
                << C.str();
          }
      EXPECT_TRUE(Found) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, TableCursorRequiresMatchingReadAndStride) {
  for (bool Same : {false, true}) {
    SCOPED_TRACE(Same);
    auto I = linkedSiteImage(
        Arch::X64, {0x48, 0xc7, 0xc2,
                    0,    0,    0,
                    0,                                  // mov rdx,base
                    0xeb, 7,                            // jmp test
                    0x8b, 0x42, uint8_t(Same ? 16 : 8), // mov eax,[rdx+disp]
                    0x48, 0x83, 0xc2,
                    16, // add rdx,16
                    0xff, 0xcf, 0x75,
                    0xf5, // test: dec edi; jne loop
                    0xc3},
        ".data.rows", 64);
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 3,
                                     SiteTable);
    I.addSymbol("rows", SiteTable, 64, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Phi : B.Phis)
          for (const auto &[Pred, Arg] : Phi.Args)
            if (Arg.isConst() && Arg.ConstVal == SiteTable) {
              Found = true;
              EXPECT_EQ(Arg.Provenance ==
                            ConstantAddressProvenance::DataAddress,
                        Same)
                  << C.str();
            }
      EXPECT_TRUE(Found);
    });
  }
}

TEST(X86LinuxKernelSource, TableCursorRelocatesTheComparedElement) {
  // The base and the address of the last element must move together.
  // A scalar outside this object, or between elements, is not that bound.
  for (uint32_t Offset : {24u, 20u, 40u}) {
    SCOPED_TRACE(Offset);
    // clang-format off
    auto I = linkedSiteImage(
        Arch::X64, {0x48, 0xc7, 0xc2, 0, 0, 0, 0,  // mov rdx,base
                    0x48, 0x8b, 0x42, 8,           // mov rax,[rdx+8]
                    0x48, 0x83, 0xc2, 8,           // add rdx,8
                    0x48, 0x81, 0xfa, 0, 0, 0, 0,  // cmp rdx,limit
                    0x75, 0xef, 0xc3},             // jne loop; ret
        ".data.rows", 64);
    // clang-format on
    auto *Bytes = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Bytes + 3, SiteTable);
    llvm::support::endian::write32le(Bytes + 18, SiteTable + Offset);
    I.addSymbol("rows", SiteTable, 32, false).Origin = NameOrigin::Stated;
    I.addSymbol("next", SiteTable + 32, 32, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
              Op.Inputs[1].ConstVal == SiteTable + Offset) {
            Found = true;
            EXPECT_EQ(Op.Inputs[1].Provenance ==
                          ConstantAddressProvenance::DataAddress,
                      Offset == 24)
                << C.str();
          }
      EXPECT_TRUE(Found) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, IndirectOutputWordIsNotAnExtraStackArgument) {
  // A callback receives (ctx, &value). The store initializes the object
  // it will write, not another operand. Keep the disjoint stack word.
  for (bool Alias : {false, true}) {
    SCOPED_TRACE(Alias);
    const uint8_t Offset = Alias ? 0 : 8;
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0x48, 0x83, 0xec, 24,                    // sub rsp,24
               0x48, 0xc7, 4,    0x24, 0,      0, 0, 0, // mov qword [rsp],0
               0x48, 0x8d, 0x74, 0x24, Offset,          // lea rsi,[rsp+off]
               0x48, 0x8b, 7,                           // mov rax,[rdi]
               0x48, 0x8b, 0x7f, 8,                     // mov rdi,[rdi+8]
               0xff, 0xd0,                              // call rax
               0x48, 0x8b, 0x44, 0x24, Offset,          // mov rax,[rsp+off]
               0x48, 0x83, 0xc4, 24,   0xc3});
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      ASSERT_TRUE(Call.IsIndirect);
      EXPECT_EQ(Call.IntegerRegisterArgCount, 2);
      EXPECT_EQ(Call.Args.size(), Alias ? 2u : 3u) << C.str();
      if (Alias)
        EXPECT_FALSE(C.contains(", (uint64_t)0)")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, RequestModuleChecksEachQuotaModuleName) {
  for (unsigned Variant : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Variant);
    auto I = linkedSiteImage(
        Arch::X64,
        {0x48, 0x63, 0xcf,                      // movsxd rcx,edi
         0x48, 0xc1, 0xe1, 4,                   // shl rcx,4
         0x48, 0x8b, 0xb1, 0,    0,    0,    0, // mov rsi,[rcx+names+8]
         0xba, 7,    0,    0,    0,             // mov edx,7
         0xbf, 1,    0,    0,    0,             // mov edi,1
         0xe8, 1,    0,    0,    0,    0xc3,    // call __request_module; ret
         0x48, 0x89, 0xf0, 0x48, 0x01, 0xf8, 0x48,
         0x01, 0xd0, 0x48, 0x01, 0xc8, 0xc3}, // consume four GPRs
        ".rodata", 64);
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 10,
                                     SiteTable + 8);
    if (Variant != 2) {
      I.Segments.back().Flags = SegmentFlags::Readable;
      for (auto &Sec : I.Sections)
        if (Sec.Name == ".rodata")
          Sec.Flags = SegmentFlags::Readable;
    }
    auto *Bytes = I.Segments.back().Data.data();
    llvm::support::endian::write32le(Bytes, 1);
    llvm::support::endian::write64le(Bytes + 8, SiteTable + 48);
    llvm::support::endian::write32le(Bytes + 16, 2);
    llvm::support::endian::write64le(Bytes + 24, SiteTable + 56);
    Bytes[48] = 'a';
    Bytes[56] = Variant == 1 ? '%' : 'b';
    Bytes[57] = 'd';
    I.Symbols.front().Size = 30;
    I.addSymbol("__request_module", Entry + 30, 13, true).Origin =
        NameOrigin::Stated;
    I.addSymbol(Variant == 3 ? "other" : "module_names", SiteTable, 48, false)
        .Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          EXPECT_EQ(F.CallInfos.front().Args.size(), Variant ? 4u : 2u)
              << C.str();
        },
        Entry + 30);
  }
}

TEST(X86LinuxKernelSource, IntegerLoggersKeepResultAndCorrectFormatPosition) {
  const std::pair<const char *, unsigned> Routines[] = {
      {"_printk", 1},        {"_printk_deferred", 1},
      {"sysfs_emit", 2},     {"dev_set_name", 2},
      {"sprintf", 2},        {"kasprintf", 2},
      {"devm_kasprintf", 3}, {"snprintf", 3},
      {"scnprintf", 3},      {"kobject_init_and_add", 4},
      {"add_uevent_var", 2}, {"kobject_set_name", 2},
      {"kobject_add", 3}};
  for (const auto &[Name, Prefix] : Routines) {
    SCOPED_TRACE(Name);
    // Set the prefix, the one conversion and a spare argument register.
    // Recovering a save area instead of the format would read the spare.
    constexpr uint8_t Mov[] = {0xbf, 0xbe, 0xba, 0xb9, 0xb8, 0xb9};
    std::vector<uint8_t> Bytes;
    for (unsigned K = 0; K < Prefix + 2; ++K) {
      if (K >= 4)
        Bytes.push_back(0x41);
      Bytes.insert(Bytes.end(), {Mov[K], uint8_t(K + 4), 0, 0, 0});
    }
    llvm::support::endian::write32le(Bytes.data() + (Prefix - 1) * 5 + 1,
                                     SiteTable);
    Bytes.insert(Bytes.end(), {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    const auto Target = Bytes.size() - 1;
    auto I = linkedSiteImage(Arch::X64, std::move(Bytes), ".rodata", 4);
    I.Symbols.front().Size = Target;
    I.addSymbol(Name, Entry + Target, 1, true).Origin = NameOrigin::Stated;
    auto &RO = I.Segments.back();
    RO.Flags = SegmentFlags::Readable;
    RO.Data[0] = '%';
    RO.Data[1] = 'L';
    RO.Data[2] = 'd';
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      if (!F.CallInfos.empty()) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &Call = F.CallInfos.front();
        EXPECT_EQ(Call.VarArgFixedCount, int(Prefix));
        EXPECT_EQ(Call.Args.size(), Prefix + 1) << Text.str();
      }
      EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
      bool Found = false;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL) {
            Found = true;
            EXPECT_TRUE(Op.ExactArguments);
            EXPECT_EQ(Op.NumInputs, Prefix + 2);
            EXPECT_NE(Op.Output.Size, 0u);
          }
      EXPECT_TRUE(Found);
    });
  }
}

TEST(X86LinuxKernelSource, TraceIteratorChecksDataAndStackBeforeBinding) {
  // EAX is callback data even though the default iterator overwrites it.
  // The first event argument is in EDX; the wide second argument spills,
  // leaving ECX unused. A stack count alone cannot recover this layout.
  for (bool Thunk : {false, true}) {
    SCOPED_TRACE(Thunk);
    std::vector<uint8_t> B = {0xb8, 11, 0, 0, 0,    0xba, 22, 0,    0,  0,
                              0xb9, 99, 0, 0, 0,    0x6a, 44, 0x6a, 33, 0xe8,
                              4,    0,  0, 0, 0x83, 0xc4, 8,  0xc3};
    const auto T = B.size();
    B.insert(B.end(), {0xe9, 3, 0, 0, 0, 0x0f, 0xb9, 0xcc});
    const auto F = B.size();
    B.insert(B.end(), {0x55, 0x89, 0xe5, 0x53,
                       0x56, // frame, save EBX, ESI
                       0x8b, 0x1d, 0x20, 0x20,
                       0,    0, // tracepoint.funcs
                       0x85, 0xdb, 0x74, uint8_t(Thunk ? 21 : 18), // guard
                       0x89, 0xd6, 0x8b, 0x0b,
                       0x8b, 0x43, 4, // ESI=EDX, ECX=fn, EAX=data
                       0xff, 0x75, 12,   0xff,
                       0x75, 8}); // two stack words
    if (Thunk)
      B.insert(B.end(), {0xe8, 9, 0, 0, 0});
    else
      B.insert(B.end(), {0xff, 0xd1});
    B.insert(B.end(), {0x83, 0xc4, 8, 0x5e, 0x5b, 0x31, 0xc0, 0x5d, 0xc3});
    const auto Size = B.size() - F;
    if (Thunk)
      B.insert(B.end(), {0xff, 0xe1});
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(B));
    markLinkedKernel(I);
    I.Symbols.front().Size = T;
    I.addSymbol("__static_call_text_start", Entry + T, 0, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("__SCT__tp_func_example", Entry + T, 8, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("__traceiter_example", Entry + F, Size, true).Origin =
        NameOrigin::Stated;
    if (Thunk)
      I.addSymbol("__x86_indirect_thunk_ecx", Entry + F + Size, 0, false)
          .Origin = NameOrigin::Stated;
    Segment Data;
    Data.VA = 0x2000;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = Data.FileSz = 40;
    Data.Data.resize(Data.Size);
    const auto Write = [&](unsigned At, unsigned V) {
      llvm::support::endian::write32le(Data.Data.data() + At, V);
    };
    Write(12, Data.VA + 36);
    Write(16, Entry + T);
    Write(20, Entry + F);
    Write(36, Entry + F);
    I.addSymbol("__tracepoint_example", Data.VA, 36, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("__SCK__tp_func_example", Data.VA + 36, 4, false).Origin =
        NameOrigin::Stated;
    I.Segments.push_back(std::move(Data));
    checkKernelProjection(I, [&](const MedFunc &Body, llvm::StringRef Text) {
      ASSERT_EQ(Body.CallInfos.size(), 1u);
      EXPECT_EQ(Body.CallInfos.front().Args.size(), 4u);
      EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
      llvm::SmallVector<llvm::StringRef> Lines;
      Text.split(Lines, '\n');
      unsigned Calls = 0;
      for (auto L : Lines)
        if (L.starts_with(" ") && L.contains("__SCT__tp_func_example(")) {
          ++Calls;
          EXPECT_EQ(L.count(','), 3u) << Text.str();
          EXPECT_FALSE(L.contains("0x63")) << Text.str();
        }
      EXPECT_EQ(Calls, 1u);
    });
    const auto Inventory = x86LinuxCalls(I);
    const auto It = Inventory->Direct.find(Entry + T);
    ASSERT_NE(It, Inventory->Direct.end());
    const auto &Args = It->second.Arguments.Parameters;
    ASSERT_EQ(Args.size(), 4u);
    EXPECT_EQ(Args[0].Register, x86reg::RAX);
    EXPECT_EQ(Args[1].Register, x86reg::RDX);
    EXPECT_EQ(Args[2].StackOffset, 4);
    EXPECT_EQ(Args[3].StackOffset, 8);
    // Names and the jump alone are insufficient when the static key
    // identifies a different initial implementation.
    I.Segments.back().Data[36] ^= 1;
    EXPECT_FALSE(x86LinuxCalls(I)->Direct.contains(Entry + T));
  }
}

TEST(X86LinuxKernelSource, XenStaticCallBindsOperationAndNonSysVFourthWord) {
  // These sites call the same static-call trampoline. A declaration
  // inferred from one setup alone would pad or truncate the other one.
  std::vector<uint8_t> B;
  auto Setup = [&](std::optional<uint8_t> Selector,
                   std::initializer_list<uint8_t> BeforeCall = {}) {
    // A decoy RCX and a distinct R10 expose accidental SysV rebinding.
    B.insert(B.end(), {0xbf, 1, 0, 0, 0, 0xbe, 2, 0, 0, 0});
    if (Selector) {
      if (*Selector == 1 || *Selector == 29)
        B.insert(B.end(), {0x41, 0xba, 4, 0, 0, 0, 0x41, 0xb8, 5, 0, 0, 0});
      if (*Selector == 24 || *Selector == 1 || *Selector == 29)
        B.insert(B.end(), {0x31, 0xd2});
      B.insert(B.end(), {0xb8, *Selector, 0, 0, 0});
    } else
      B.insert(B.end(),
               {0xba, 3, 0, 0,    0,    0xb9, 9, 0, 0, 0,    0x41, 0xba, 4,
                0,    0, 0, 0x41, 0xb8, 5,    0, 0, 0, 0x48, 0x8b, 0x07});
    B.insert(B.end(), BeforeCall);
    const auto At = B.size();
    B.insert(B.end(), {0xe8, 0, 0, 0, 0});
    return At;
  };
  const auto Multi = Setup(13);
  const auto Vcpu = Setup(24);
  const auto Platform = Setup(7);
  const auto Event = Setup(32);
  const auto Update = Setup(1);
  const auto Sched = Setup(29, {0xbf, 2, 0, 0, 0}); // May suspend.
  const auto Block = Setup(29);
  const auto Yield = Setup(29, {0x31, 0xff});
  const auto DynamicCommand = Setup(29, {0x48, 0x8b, 0x3f});
  const auto Single = Setup(std::nullopt);
  // Independent instructions can be scheduled after the selector load.
  const auto Delayed = Setup(32, {0x89, 0x74, 0x24, 0xfc}); // mov [rsp-4], esi
  const auto Copy = Setup(29, {0xb9, 7, 0, 0, 0, 0x89, 0xc8});
  // Do not walk through a partial overwrite to the older selector.
  const auto Partial = Setup(29, {0xb8, 7, 0, 0, 0, 0x88, 0xcc});
  // EBX crosses an earlier call; the selector cannot be recovered by
  // scanning the setup immediately preceding the second call.
  B.insert(B.end(), {0x53, 0xbb, 32, 0, 0, 0});
  const auto First = Setup(7);
  const auto Saved = Setup(29, {0x89, 0xd8}); // mov eax,ebx
  B.push_back(0x5b);
  const auto Mca = Setup(48);
  B.push_back(0xc3);
  const auto Trampoline = B.size();
  for (auto Site :
       {Multi, Vcpu, Platform, Event, Update, Sched, Block, Yield,
        DynamicCommand, Single, Delayed, Copy, Partial, First, Saved, Mca})
    llvm::support::endian::write32le(B.data() + Site + 1,
                                     Trampoline - Site - 5);
  B.insert(B.end(), {0xe9, 3, 0, 0, 0, 0x0f, 0xb9, 0xcc, 0xc3});
  auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
  markLinkedKernel(I);
  I.Symbols.front().Size = Trampoline;
  I.addSymbol("__SCT__xen_hypercall", Entry + Trampoline, 8, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("xen_hypercall_hvm", Entry + Trampoline + 8, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
    unsigned Found = 0;
    for (const auto &BB : F.Blocks)
      for (const auto &Op : BB.Ops) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        ++Found;
        ASSERT_TRUE(Op.IntegerCallSignature);
        const auto &Params = Op.IntegerCallSignature->Parameters;
        ASSERT_EQ(Params.size(),
                  Op.Addr == Entry + Platform || Op.Addr == Entry + Copy ||
                          Op.Addr == Entry + First || Op.Addr == Entry + Mca
                      ? 2u
                  : Op.Addr == Entry + Update ? 5u
                  : Op.Addr == Entry + Multi || Op.Addr == Entry + Event ||
                          Op.Addr == Entry + Delayed ||
                          Op.Addr == Entry + Block ||
                          Op.Addr == Entry + Yield || Op.Addr == Entry + Saved
                      ? 3u
                  : Op.Addr == Entry + Vcpu ? 4u
                                            : 6u);
        if (Op.Addr == Entry + Vcpu)
          EXPECT_EQ(Params.back().Register, x86reg::RDX);
        EXPECT_EQ(Params.front().Register, x86reg::RAX);
        if (Params.size() >= 5)
          EXPECT_EQ(Params[4].Register, x86reg::R10);
        // xen-asm.S preserves the syscall scratch registers, but not the
        // payload carriers. The caller can still test CX on the error edge.
        for (auto Reg : {x86reg::RCX, x86reg::R9, x86reg::R11})
          EXPECT_NE(Op.CallPreservedGPRs & (1u << (Reg / 8)), 0u);
        EXPECT_EQ(Op.CallPreservedGPRs & (1u << (x86reg::R10 / 8)), 0u);
        EXPECT_EQ(Op.Output.Size, 8u);
      }
    EXPECT_EQ(Found, 16u);
    EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
    // Check the final call expressions too: a declaration must not
    // silently undo the operand proof during LLVM argument coercion.
    std::vector<size_t> Commas;
    llvm::SmallVector<llvm::StringRef> Lines;
    Text.split(Lines, '\n');
    for (auto Line : Lines)
      if (Line.starts_with(" ") && Line.contains("__SCT__xen_hypercall("))
        Commas.push_back(Line.count(','));
    EXPECT_EQ(Commas, (std::vector<size_t>{2, 3, 1, 2, 4, 5, 2, 2, 5, 5, 2, 1,
                                           5, 1, 2, 1}))
        << Text.str();
  });
}

TEST(X86LinuxKernelSource, GovernorStopPartRetainsOnlyThePolicy) {
  for (auto A : {Arch::X64, Arch::X86}) {
    EXPECT_EQ(x86LinuxVoidParameters("cpufreq_stop_governor", A), 1u);
    EXPECT_EQ(x86LinuxVoidParameters("cpufreq_stop_governor.part.17", A), 1u);
    EXPECT_FALSE(x86LinuxVoidParameters("cpufreq_stop_governor.part.", A));
    EXPECT_FALSE(
        x86LinuxVoidParameters("cpufreq_stop_governor.part.2.isra.1", A));
    EXPECT_FALSE(
        x86LinuxVoidParameters("cpufreq_stop_governor.constprop.0", A));
  }
}

TEST(X86LinuxKernelSource, EfiPrmRequiresTheSameParameterRecord) {
  for (bool Match : {false, true}) {
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x53, 0x6a, 0x00,
                    0x48, 0x89, 0xfb,
                    0x48, 0x8b, uint8_t(Match ? 0x73 : 0x75),
                    32,   0x48, 0x8b,
                    0x7b, 16,   0x48,
                    0x89, 0xe2, 0xe8,
                    3,    0,    0,
                    0,    0x59, 0x5b,
                    0xc3, 0xc3});
    I.Symbols.front().Name = "acpi_platformrt_space_handler";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 25;
    I.addSymbol("__efi_call", Entry + 25, 1, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Seen = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Seen;
            EXPECT_EQ(bool(Op.IntegerCallSignature), Match);
            if (Op.IntegerCallSignature)
              EXPECT_EQ(Op.IntegerCallSignature->Parameters.size(), 3u);
          }
      EXPECT_EQ(Seen, 1u);
      if (Match)
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, NativeEfiCallsUseTheSelectedServicePrototype) {
  std::vector<uint8_t> B;
  auto Service = [&](uint8_t Offset, va_t Root) {
    // RDI names a service, not the first EFI argument. R9 is live only
    // for five-payload services. A 64-bit payload must survive in RDX.
    B.insert(B.end(),
             {0xbe, 17, 0,    0,    0,  0x48, 0xba, 2, 0,    0,    0,   3,
              0,    0,  0,    0xb9, 19, 0,    0,    0, 0x41, 0xb8, 20,  0,
              0,    0,  0x41, 0xb9, 21, 0,    0,    0, 0x48, 0x8b, 0x05});
    const auto Rip = B.size();
    B.insert(B.end(), {0, 0, 0, 0, 0x48, 0x8b, 0x78, Offset, 0xe8, 0, 0, 0, 0});
    llvm::support::endian::write32le(B.data() + Rip, Root - Entry - Rip - 4);
    return Rip + 8;
  };
  auto Short = Service(0x20, SiteTable); // set_time
  auto Reset = Service(0x68, SiteTable);
  auto Long = Service(0x58, SiteTable); // set_variable
  auto Other = Service(0x68, SiteTable + 8);
  auto Unknown = Service(0x40, SiteTable); // untyped convert_pointer
  B.push_back(0xc3);
  const auto T = B.size();
  for (auto Site : {Short, Reset, Long, Other, Unknown})
    llvm::support::endian::write32le(B.data() + Site + 1, T - Site - 5);
  B.push_back(0xc3);
  auto I = linkedSiteImage(Arch::X64, std::move(B), ".data.efi", 0x100);
  I.Symbols.front().Size = T;
  I.addSymbol("__efi_call", Entry + T, 1, true).Origin = NameOrigin::Stated;
  I.addSymbol("efi", SiteTable, 0x100, false).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
    unsigned Found = 0;
    for (const auto &BB : F.Blocks)
      for (const auto &Op : BB.Ops) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        ++Found;
        if (Op.Addr == Entry + Other || Op.Addr == Entry + Unknown) {
          EXPECT_FALSE(Op.IntegerCallSignature);
          continue;
        }
        ASSERT_TRUE(Op.IntegerCallSignature);
        const auto &Params = Op.IntegerCallSignature->Parameters;
        ASSERT_EQ(Params.size(), Op.Addr == Entry + Short   ? 2u
                                 : Op.Addr == Entry + Reset ? 5u
                                                            : 6u);
        EXPECT_EQ(Params.front().Register, x86reg::RDI);
        if (Params.size() > 2) {
          EXPECT_EQ(Params[2].Register, x86reg::RDX);
          EXPECT_EQ(Params[2].Bytes, 8u);
        }
        EXPECT_EQ(Op.Output.Size, 8u);
      }
    EXPECT_EQ(Found, 5u);
    llvm::SmallVector<llvm::StringRef> Lines;
    Text.split(Lines, '\n');
    std::vector<size_t> Commas;
    for (auto Line : Lines)
      if (Line.starts_with(" ") && Line.contains("__efi_call(") &&
          Commas.size() < 3)
        Commas.push_back(Line.count(','));
    EXPECT_EQ(Commas, (std::vector<size_t>{1, 4, 5})) << Text.str();
    EXPECT_TRUE(Text.contains("0x300000002")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, MixedEfiUsesServiceArityAndSelectorLowWord) {
  for (bool Stacked : {false, true})
    for (bool WideUse : {false, true}) {
      SCOPED_TRACE(Stacked);
      SCOPED_TRACE(WideUse);
      // An intervening call kills the upper half of the scratch register.
      // Only the low half is then defined by MOV r10w,es.
      std::vector<uint8_t> B{0x48, 0x83, 0xec, 0x38, 0xe8, 0,    0,
                             0,    0,    0x66, 0x41, 0x8c, 0xc2, // mov r10w,es
                             0x44, 0x89, 0x54, 0x24, 0x18, // mov [rsp+24],r10d
                             0xbe, 17,   0,    0,    0,    0xba, 18,
                             0,    0,    0,    0xb9, 19,   0,    0,
                             0,    0x41, 0xb8, 20,   0,    0,    0};
      if (WideUse)
        B.insert(B.begin() + 9, {0x41, 0xba, 0, 0, 0x34, 0x12});
      if (Stacked)
        B.insert(B.end(), {0x41, 0xb9, 21, 0, 0, 0, 0x48, 0x8d, 0x44, 0x24,
                           0x20, 0x48, 0x89, 0x04, 0x24});
      else
        B.insert(B.end(), {0x4c, 0x8d, 0x4c, 0x24, 0x20});
      B.insert(B.end(), {0x48, 0x8b, 0x05});
      const auto Rip = B.size();
      B.insert(B.end(),
               {0, 0, 0, 0, 0x8b, 0x78, uint8_t(Stacked ? 0x38 : 0x28)});
      llvm::support::endian::write32le(B.data() + Rip,
                                       SiteTable - Entry - Rip - 4);
      const auto Call = B.size();
      B.insert(B.end(), {0xe8, 0, 0, 0, 0, 0x44, 0x8b, 0x54, 0x24, 0x18, 0x41,
                         0x8e, 0xc2}); // restore ES from the spill
      if (WideUse)
        B.insert(B.end(), {0x44, 0x89, 0xd0}); // return r10d
      B.insert(B.end(), {0x48, 0x83, 0xc4, 0x38, 0xc3});
      const auto T = B.size();
      llvm::support::endian::write32le(B.data() + Call + 1, T - Call - 5);
      llvm::support::endian::write32le(B.data() + 5, T + 1 - 9);
      B.insert(B.end(), {0xc3, 0x45, 0x31, 0xd2, 0xc3});
      auto I = linkedSiteImage(Arch::X64, std::move(B), ".data.efi", 0x100);
      I.Symbols.front().Size = T;
      I.addSymbol("__efi64_thunk", Entry + T, 1, true).Origin =
          NameOrigin::Stated;
      I.addSymbol("setup", Entry + T + 1, 4, true).Origin = NameOrigin::Stated;
      I.addSymbol("efi", SiteTable, 0x100, false).Origin = NameOrigin::Stated;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
        bool Found = false;
        for (const auto &BB : F.Blocks)
          for (const auto &Op : BB.Ops) {
            if (Op.Opcode != NdOp::CALL || Op.Addr != Entry + Call)
              continue;
            Found = true;
            ASSERT_TRUE(Op.IntegerCallSignature);
            EXPECT_EQ(Op.CalleeVariadicRegisterFrom, 1);
            const auto &Args = Op.IntegerCallSignature->Parameters;
            ASSERT_EQ(Args.size(), Stacked ? 7u : 6u);
            for (const auto &Arg : llvm::ArrayRef(Args).drop_back())
              EXPECT_EQ(Arg.Bytes, 4u);
            EXPECT_EQ(Args.back().Bytes, 8u);
            if (Stacked)
              EXPECT_EQ(Args.back().StackOffset, 8);
            else
              EXPECT_EQ(Args.back().Register, x86reg::R9);
          }
        EXPECT_TRUE(Found);
        EXPECT_TRUE(Text.contains("writeseg"));
        // Direct-only HighC need not build the module call index.
        if (!F.CallInfos.empty()) {
          ASSERT_EQ(F.CallInfos.size(), 2u);
          EXPECT_EQ(F.CallInfos.back().VarArgFixedCount, 1);
        }
        EXPECT_FALSE(Text.contains("no recovered")) << Text.str();
        if (WideUse)
          EXPECT_TRUE(Text.contains("0x1234") || Text.contains("4660") ||
                      Text.contains("305397760"))
              << Text.str();
      });
    }
}

TEST(X86LinuxKernelSource, MixedEfiRequiresAnUnchangedTypedTableLoad) {
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    std::vector<uint8_t> B{0x48, 0x8b, 0x05, 0, 0, 0, 0};
    llvm::support::endian::write32le(B.data() + 3, SiteTable - Entry - 7);
    if (Variant == 0)
      B.push_back(0x48); // 64-bit service pointer
    B.insert(B.end(), {0x8b, 0x78, uint8_t(Variant == 1 ? 0x2c : 0x28)});
    if (Variant == 2)
      B.insert(B.end(), {0x66, 0x31, 0xff}); // overwrite DI
    B.insert(B.end(), {0xe8, 1, 0, 0, 0, 0xc3, 0xc3});
    const auto T = B.size() - 1;
    auto I = linkedSiteImage(Arch::X64, std::move(B), ".data.efi", 0x100);
    I.Symbols.front().Size = T;
    I.addSymbol("__efi64_thunk", Entry + T, 1, true).Origin =
        NameOrigin::Stated;
    I.addSymbol(Variant == 3 ? "other" : "efi", SiteTable, 0x100, false)
        .Origin = NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef) {
      unsigned Calls = 0;
      for (const auto &BB : F.Blocks)
        for (const auto &Op : BB.Ops)
          if (Op.Opcode == NdOp::CALL) {
            EXPECT_FALSE(Op.IntegerCallSignature);
            ++Calls;
          }
      EXPECT_EQ(Calls, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, GuestExchangeKeepsIncomingHighRegisters) {
  for (uint8_t Encoding : {0xc1, 0xd9}) {
    auto I = image(
        Arch::X64, BinaryFormat::ELF,
        {0x53, 0x31, 0xdb, 0xb8, 5, 0, 0, 0, 0x0f, 0x01, Encoding, 0x5b, 0xc3});
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_TRUE(Text.contains(Encoding == 0xc1 ? "volatile(\"vmcall\""
                                                 : "volatile(\"vmmcall\""));
      EXPECT_TRUE(Text.contains("__neverd_r10"));
      EXPECT_TRUE(Text.contains("__neverd_r8"));
      EXPECT_EQ(Text.count("mov{q %%r10,"), 1u);
      // Without a declared prototype the SysV register prefix already
      // supplies R8. A physical read must not shadow that argument.
      ASSERT_EQ(F.Params.size(), 5u);
      EXPECT_EQ(F.Params.back().RegOff, x86reg::R8);
      EXPECT_FALSE(Text.contains("mov{q %%r8,"));
      EXPECT_TRUE(Text.contains("arg4"));
      EXPECT_LT(Text.find("mov{q %%r10,"), Text.find("volatile(\"vm"));
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, GuestExchangeUsesLocalDefinitionsBeforeEntryValues) {
  // Both members of the high pair are written before the exchange.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x53, 0x31, 0xdb, 0xb8, 5, 0, 0, 0, 0x45, 0x31, 0xc0, 0x45,
                  0x31, 0xd2, 0x0f, 0x01, 0xc1, 0x5b, 0xc3});
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("volatile(\"vmcall\""));
    EXPECT_FALSE(Text.contains("mov{q %%r10,"));
    EXPECT_FALSE(Text.contains("mov{q %%r8,"));
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, SavedArithmeticFlagsKeepTheMachineBits) {
  // test sets ZF and leaves AF undefined. The native PUSHFD image owns AF.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0x83, 0xec, 4,    0xe8, 9,    0,    0, 0, 0x85, 0xc0, 0x9c, 0x58,
             0x8d, 0x64, 0x24, 4,    0xc3, 0xb8, 7, 0, 0,    0,    0xc3});
  I.Symbols.front().Size = 17;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 17, 6));
  I.Symbols.back().Name = "read_status";
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("__readeflags")) << Text.str();
    EXPECT_TRUE(Text.contains("read_status")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, RegisterSetupCrossesScalarPortWrites) {
  // OUT reads the accumulator (and DX for a variable port), but the
  // following call still reads the full EDX prepared before the write.
  for (const auto &Out :
       std::vector<std::vector<uint8_t>>{{0xe6, 0x21}, {0x66, 0xef}, {0xef}}) {
    std::vector<uint8_t> Code{0xba, 0x34, 0x12, 0, 0, 0xb8, 7, 0, 0, 0};
    Code.insert(Code.end(), Out.begin(), Out.end());
    Code.insert(Code.end(), {0xb8, 9, 0, 0, 0, 0xe8, 1, 0, 0, 0, 0xc3});
    const auto Size = Code.size();
    Code.insert(Code.end(), {0x01, 0xd0, 0xc3}); // add eax,edx; ret
    auto I = image(Arch::X86, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Size;
    I.addSymbol("consume", Entry + Size, 3, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      EXPECT_EQ(F.CallInfos.front().Args.size(), 2u) << C.str();
      EXPECT_TRUE(C.contains("__out")) << C.str();
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, SpinRestoreConsumesSavedFlagsWithoutReturningThem) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Partial : {false, true})
      for (bool Tail : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(Partial);
        SCOPED_TRACE(Tail);
        // The first helper returns flags. Copy them to the second argument
        // before reloading the lock address. The restore returns nothing.
        const bool Wide = A == Arch::X64;
        const uint8_t Lock = Wide ? 0xbf : 0xb8;
        std::vector<uint8_t> Code{0x55};
        if (Wide)
          Code.push_back(0x48);
        Code.insert(Code.end(),
                    {0x89, 0xe5, Lock, 1, 0, 0, 0, 0xe8,
                     uint8_t((Wide ? 15 : 14) - Tail + 2 * Partial), 0, 0, 0});
        if (Wide)
          Code.push_back(0x48);
        Code.insert(Code.end(),
                    {0x89, uint8_t(Wide ? 0xc6 : 0xc2), Lock, 1, 0, 0, 0});
        // An AL write before the void call must not be merged back into
        // its clobbered accumulator at the return.
        if (Partial)
          Code.insert(Code.end(), {0xb0, 7});
        if (Tail)
          Code.insert(Code.end(), {0x5d, 0xe9, 6, 0, 0, 0});
        else
          Code.insert(Code.end(), {0xe8, 8, 0, 0, 0, 0x5d, 0xc3});
        const auto Size = Code.size();
        // The save helper uses the lock pointer and returns the flags word.
        Code.insert(Code.end(),
                    {0xc6, uint8_t(Wide ? 7 : 0), 1, 0x9c, 0x58, 0xc3, 0xc3});
        auto I = image(A, BinaryFormat::ELF, std::move(Code));
        I.Symbols.front().Size = Size;
        I.addSymbol("_raw_spin_lock_irqsave", Entry + Size, 6, true).Origin =
            NameOrigin::Stated;
        I.addSymbol("_raw_spin_unlock_irqrestore", Entry + Size + 6, 1, true)
            .Origin = NameOrigin::Stated;
        checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
          if (!F.CallInfos.empty()) {
            ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
            EXPECT_EQ(F.CallInfos.back().Args.size(), 2u) << C.str();
          }
          EXPECT_EQ(C.count("_raw_spin_lock_irqsave("), 2u) << C.str();
          EXPECT_TRUE(C.contains("void _raw_spin_unlock_irqrestore("))
              << C.str();
          EXPECT_TRUE(C.contains("    _raw_spin_unlock_irqrestore("))
              << C.str();
          EXPECT_TRUE(C.contains("void virtualization_test(")) << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        });
      }
}

TEST(X86LinuxKernelSource, PreserveDiscardedReadbackBeforeUnlock) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Store : {false, true}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Store);
      // A posted write followed by a read from a different register.
      // No caller reads CL, but the read itself can complete the write.
      const uint8_t Base = A == Arch::X64 ? 7 : 0;
      std::vector<uint8_t> Code;
      if (Store)
        Code.insert(Code.end(), {0xc6, uint8_t(0x40 | Base), 5, 1});
      Code.insert(Code.end(),
                  {0x8a, uint8_t(0x48 | Base), 11, 0xe9, 0, 0, 0, 0, 0xc3});
      const auto Size = Code.size() - 1;
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      I.Symbols.front().Size = Size;
      I.addSymbol("_raw_spin_unlock_irqrestore", Entry + Size, 1, true).Origin =
          NameOrigin::Stated;
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        unsigned Observed = 0;
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead && Op.SourceObserved) {
              EXPECT_EQ(Op.Opcode, NdOp::LOAD);
              EXPECT_EQ(Op.Output.Size, 1);
              EXPECT_EQ(Op.MemoryOrdering, NdMemoryOrdering::None);
              ++Observed;
            }
        EXPECT_EQ(Observed, Store ? 1u : 0u) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        if (Store) {
          auto Read = std::min(C.find("const volatile "), C.find(" volatile*"));
          EXPECT_NE(Read, llvm::StringRef::npos) << C.str();
          EXPECT_LT(Read, C.rfind("_raw_spin_unlock_irqrestore(")) << C.str();
        }
      });
    }
}

TEST(X86LinuxKernelSource, NonemptyScanDoesNotReadIncomingArithmeticFlags) {
  for (Arch A : {Arch::X86, Arch::X64})
    for (bool Guard : {false, true}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Guard);
      // Scan a string for zero, as in strlen or a guarded memchr. XOR and
      // TEST leave AF undefined. SCAS always executes here and defines it.
      std::vector<uint8_t> Code;
      if (A == Arch::X86)
        Code.insert(Code.end(), {0x57, 0x89, 0xc7}); // save DI; DI = AX
      else if (Guard)
        Code.insert(Code.end(), {0x48, 0x89, 0xf1}); // RCX = RSI
      Code.insert(Code.end(), {0x31, 0xc0});         // xor eax, eax
      if (Guard) {
        if (A == Arch::X64)
          Code.push_back(0x48);
        Code.insert(Code.end(), {0x85, 0xc9, 0x74, 5}); // test count; jz done
      } else {
        Code.insert(Code.end(), {0xb9, 0xff, 0xff, 0xff, 0xff});
      }
      Code.insert(Code.end(),
                  {0xf2, 0xae, 0x0f, 0x94, 0xc0}); // repne scasb; sete al
      if (A == Arch::X86)
        Code.push_back(0x5f);
      Code.push_back(0xc3);
      auto I = image(A, BinaryFormat::ELF, std::move(Code));
      checkKernelProjection(I, [](const MedFunc &, llvm::StringRef C) {
        EXPECT_TRUE(C.contains("scas")) << C.str();
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      });
    }
}

TEST(X86LinuxKernelSource, CompareKeepsZeroCountFlagsAndDirection) {
  for (uint64_t Count : {0ull, 1ull, 1ull << 32}) {
    SCOPED_TRACE(Count);
    std::vector<uint8_t> Code;
    if (Count > UINT32_MAX) {
      // RCX = 1 << 32, but addr32 uses the zero in ECX.
      Code = {0x48, 0xb9, 0, 0, 0, 0, 1, 0, 0, 0};
    } else {
      Code = {0xb9, static_cast<uint8_t>(Count), 0, 0, 0};
    }
    Code.insert(Code.end(), {0x39, 0xd6, 0xfd}); // cmp esi, edx; std
    if (Count > UINT32_MAX)
      Code.push_back(0x67);
    // repe cmpsb; cld; sete al; movzx eax, al; ret
    Code.insert(Code.end(),
                {0xf3, 0xa6, 0xfc, 0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    checkKernelProjection(I, [Count](const MedFunc &F, llvm::StringRef C) {
      EXPECT_TRUE(C.contains("cmps")) << C.str();
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 6 &&
              Op.Inputs[0].isConst() &&
              Op.Inputs[0].ConstVal == unsigned(Intrinsic::X86RepCmpsState)) {
            const auto &Status = Op.Inputs[4];
            if (Count == 1) {
              ASSERT_TRUE(Status.isConst()) << C.str();
              EXPECT_NE(Status.ConstVal & (1u << X86RepDirectionShift), 0u);
            } else {
              EXPECT_FALSE(Status.isConst()) << C.str();
            }
            return;
          }
      FAIL() << "missing CMPS state";
    });
  }
}

TEST(X86LinuxKernelSource, ReturnScanCursorThroughSharedExit) {
  // Return the initial address for zero count, the matching byte on a hit,
  // or the advanced cursor on a miss. Neither the old EAX nor the result
  // of the side-effecting scan is an undefined return.
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x57, 0x89, 0xc7,       // push edi; mov edi,eax
                  0x85, 0xc9, 0x74, 9,    // test ecx,ecx; jz done
                  0x89, 0xd0, 0xf2, 0xae, // mov eax,edx; repne scasb
                  0x75, 1, 0x4f,          // jnz miss; dec edi
                  0x89, 0xf8,             // miss: mov eax,edi
                  0x5f, 0xc3});           // done: pop edi; ret
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_FALSE(F.ReturnsNoValue) << C.str();
    EXPECT_TRUE(C.contains("scas")) << C.str();
    EXPECT_FALSE(C.contains("return;")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, RegisterSetupCrossesLockedMemoryUpdate) {
  // lea eax,[eax+32]; lock or byte ptr [edx],128; call consume; ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0x8d, 0x40, 0x20, 0xf0, 0x80, 0x0a, 0x80, 0xe8, 1, 0, 0, 0,
                  0xc3, 0x83, 0xc0, 1, 0xc3});
  I.Symbols.front().Size = 13;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 13, 4));
  I.Symbols.back().Name = "consume";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty())
      EXPECT_EQ(F.CallInfos.front().Args.size(), 1u);
    EXPECT_TRUE(Text.contains("consume")) << Text.str();
    EXPECT_TRUE(Text.contains("arg0")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, EntryLoopCapturesItsInitialRegisterOnlyOnce) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    // add ebx,1; cmp ebx,4; jb entry; mov eax,ebx; ret.
    // The entry PHI takes the original register on only one edge.
    auto I =
        image(A, BinaryFormat::ELF,
              {0x83, 0xc3, 1, 0x83, 0xfb, 4, 0x72, 0xf8, 0x89, 0xd8, 0xc3});
    checkKernelProjection(I, [A](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_GE(F.Blocks.size(), 2u);
      EXPECT_EQ(F.Blocks.front().Role, MedBlockRole::EntryPreheader);
      // An explicitly recovered i386 register parameter already supplies
      // the entry value. It must not also be read from a host register.
      if (A == Arch::X86) {
        ASSERT_EQ(F.Params.size(), 1u);
        EXPECT_EQ(F.Params.front().RegOff, x86reg::RBX);
        EXPECT_TRUE(Text.contains("arg0")) << Text.str();
      }
      EXPECT_EQ(Text.count("mov{l %%ebx,"), A == Arch::X64 ? 1u : 0u)
          << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, EntrySnapshotsAreNotBackedgeTargets) {
  // Publish the inherited word, advance the cursor, then either publish
  // again or skip a word. The backedge must not reset either live-in.
  // mov [rdi],r12; jmp next; skip: add r13,8;
  // next: mov r12,[r13+8]; add r13,8; test r12,r12; jz done;
  // test r12b,1; jnz entry; cmp r12,4; jb entry; jmp skip;
  // done: mov rax,r13; ret.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x4c, 0x89, 0x27, 0xeb, 4,    0x49, 0x83, 0xc5, 8,    0x4d,
                  0x8b, 0x65, 8,    0x49, 0x83, 0xc5, 8,    0x4d, 0x85, 0xe4,
                  0x74, 14,   0x41, 0xf6, 0xc4, 1,    0x75, 0xe4, 0x49, 0x83,
                  0xfc, 4,    0x72, 0xde, 0xeb, 0xe1, 0x4c, 0x89, 0xe8, 0xc3});
  markLinkedKernel(I);
  llvm::LLVMContext Ctx;
  PipelineOptions O;
  O.EmitDumpOutput = false;
  O.SourceProjection = true;
  O.OnlyFunctionEntries.insert(Entry);
  auto R = Pipeline().run(I, Ctx, O);
  ASSERT_TRUE(R.Success) << R.Error;
  ASSERT_EQ(R.HighFuncs.size(), 1u);
  unsigned Captures = 0;
  for (const auto &S : R.HighFuncs.front().Body) {
    if (S.Kind != StmtKind::Assign || !S.Val ||
        S.Val->Kind != ExprKind::EntryRegister)
      continue;
    EXPECT_EQ(S.Val->EntryVA, Entry);
    EXPECT_EQ(S.Addr, InvalidVA);
    ++Captures;
  }
  EXPECT_EQ(Captures, 2u);
}

TEST(X86LinuxKernelSource, KernelAlignmentSlotKeepsOnlyItsReachingValue) {
  enum Variant { Full, Partial, ReadFirst };
  for (auto K : {Full, Partial, ReadFirst}) {
    SCOPED_TRACE(K);
    // Call a local helper with an alignment push and a register spill.
    // A read of the spill does not read the original push. An intervening
    // read or a store of just the low half still needs the incoming RCX.
    std::vector<uint8_t> Code = {0xe8, 1, 0, 0, 0, 0xc3};
    const auto Offset = Code.size();
    Code.push_back(0x51); // push rcx
    if (K == ReadFirst)
      Code.insert(Code.end(), {0x48, 0x33, 0x3c, 0x24}); // xor rdi,[rsp]
    if (K != Partial)
      Code.push_back(0x48);
    Code.insert(Code.end(), {0x89, 0x34, 0x24,       // mov [rsp],(r|e)si
                             0x48, 0x8b, 0x04, 0x24, // mov rax,[rsp]
                             0x48, 0x01, 0xf8,       // add rax,rdi
                             0x48, 0x83, 0xc4, 8,    // add rsp,8
                             0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, Code);
    I.Symbols.front().Size = Offset;
    I.addSymbol("local_spill", Entry + Offset, Code.size() - Offset, true)
        .Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef Text) {
          if (F.CallInfos.empty()) {
            EXPECT_TRUE(Text.contains(
                K == Full ? "return local_spill(arg0, arg1);"
                          : "return local_spill(arg0, arg1, 0, arg3);"))
                << Text.str();
            return;
          }
          ASSERT_EQ(F.CallInfos.size(), 1u) << Text.str();
          EXPECT_EQ(F.CallInfos.front().Args.size(), K == Full ? 2u : 4u)
              << Text.str();
          EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
        },
        Entry + Offset);
  }
}

TEST(X86LinuxKernelSource, RealignedPushRequiresAnUnobservedSave) {
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    // push ebp; mov ebp,esp; and esp,-16; push ebx;
    // mov eax,[esp] OR xor eax,eax; nop; pop ebx; leave; ret
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55, 0x89, 0xe5, 0x83, 0xe4, 0xf0, 0x53, 0x8b, 0x04, 0x24,
                    0x5b, 0xc9, 0xc3});
    if (!Observed) {
      auto &Code = I.Segments.front().Data;
      Code[7] = 0x31;
      Code[8] = 0xc0;
      Code[9] = 0x90;
    }
    checkKernelProjection(I, [=](const MedFunc &F, llvm::StringRef Text) {
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Addr == Entry + 6 && Op.Opcode == NdOp::STORE)
            EXPECT_EQ(Op.PrologueSave, !Observed);
      EXPECT_EQ(Text.count("mov{l %%ebx,"), Observed ? 1u : 0u) << Text.str();
      EXPECT_EQ(Text.contains(": \"ebx\", \"memory\""), Observed) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFBindsGlobalTableSlotsNotInitialTargets) {
  // mov edi,17; mov rax,[rip+disp]; call rax; xor eax,eax; ret
  // Startup code may overwrite the slot. Its declared type, not its
  // initializer or the most recent write to RDI, establishes the ABI.
  constexpr va_t Table = Entry + 0x2000;
  for (unsigned K = 0; K != 9; ++K) {
    SCOPED_TRACE(K);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0xbf, 17, 0, 0, 0, 0x48, 0x8b, 0x05, 0, 0, 0, 0, 0xff, 0xd0,
                    0x31, 0xc0, 0xc3});
    const bool PV = K >= 6;
    const bool Bound = K < 2 || K == 6 || K == 7;
    const uint32_t Offset = K == 1 || K == 7 ? 24 : 16;
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 8,
                                     Table + Offset - (Entry + 12));
    Segment Data;
    Data.VA = Table;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = Data.FileSz = 32;
    Data.Data.resize(32);
    I.Segments.push_back(std::move(Data));
    I.addSymbol(PV       ? "pv_ops"
                : K == 2 ? "other_ops"
                         : "x86_init",
                Table, K == 3 ? 24 : 32, false)
        .Origin = NameOrigin::Stated;
    if (K == 4)
      I.addSymbol("x86_init", Table + 0x100, 32, false).Origin =
          NameOrigin::Stated;

    // A nested ops record with void(void) and void(int) fields.
    // A paravirt_callee_save stores an untyped void *, not an
    // ordinary callback. No SysV contract may be invented for it.
    constexpr char Names[] = "\0int\0x86_init_ops\0paravirt_patch_template";
    const uint32_t Types[] = {1,
                              0x01000000,
                              4,
                              0x01000020, // int
                              0,
                              0x0d000000,
                              0, // void(void)
                              0,
                              0x02000000,
                              K == 8 ? 0u : 2u,
                              0,
                              0x0d000001,
                              0,
                              0,
                              1, // void(int)
                              0,
                              0x02000000,
                              4,
                              0,
                              0x04000002,
                              16,
                              0,
                              3,
                              0,
                              0,
                              5,
                              64,
                              PV ? 18u : 5u,
                              0x04000001,
                              32,
                              0,
                              6,
                              K == 5 ? 136u : 128u};
    Segment Meta;
    Meta.VA = Entry + 0x1000;
    Meta.Flags = SegmentFlags::Readable;
    auto Word = [&](uint32_t W) {
      for (unsigned Shift = 0; Shift != 32; Shift += 8)
        Meta.Data.push_back(static_cast<uint8_t>(W >> Shift));
    };
    for (uint32_t W : {0x1eb9fu, 24u, 0u, unsigned(sizeof(Types)),
                       unsigned(sizeof(Types)), unsigned(sizeof(Names))})
      Word(W);
    for (auto W : Types)
      Word(W);
    for (char C : Names)
      Meta.Data.push_back(C);
    Meta.Size = Meta.FileSz = Meta.Data.size();
    Section BTF;
    BTF.Name = ".BTF";
    BTF.VA = Meta.VA;
    BTF.Size = BTF.FileSz = Meta.Size;
    I.Sections.push_back(BTF);
    I.Segments.push_back(std::move(Meta));
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      if (F.CallInfos.empty())
        return;
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      EXPECT_TRUE(Call.IsIndirect);
      const auto &Op = F.Blocks[Call.BlockId].Ops[Call.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Bound) << Text.str();
      if (Bound) {
        EXPECT_EQ(Call.Args.size(), Offset == 24 ? 1u : 0u);
        EXPECT_FALSE(Op.Output.Size);
        ASSERT_TRUE(Call.SourceCalleeType);
        EXPECT_EQ(Call.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
      }
    });

    if (K == 1) {
      // test rax,rax; je done separates the slot from the call. A
      // partial register write on the call edge invalidates the proof.
      I.Symbols.front().Origin = NameOrigin::Stated;
      auto &Text = I.Segments.front();
      Text.Data.insert(Text.Data.begin() + 12,
                       {0x48, 0x85, 0xc0, 0x74, 4, 0xb1, 0});
      Text.Size = Text.FileSz = Text.Data.size();
      I.Symbols.front().Size = Text.Size;
      for (bool Overwrite : {false, true}) {
        Text.Data[17] = Overwrite ? 0xb0 : 0xb1;
        checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
          const auto &Call = F.CallInfos.front();
          EXPECT_TRUE(Call.IsIndirect);
          const auto &Op = F.Blocks[Call.BlockId].Ops[Call.OpIdx];
          EXPECT_EQ(bool(Op.IntegerCallSignature), !Overwrite) << C.str();
          if (!Overwrite) {
            EXPECT_EQ(Call.Args.size(), 1u);
            EXPECT_FALSE(Op.Output.Size);
            ASSERT_TRUE(Call.SourceCalleeType);
            EXPECT_EQ(Call.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
          }
        });
      }
    }

    // A direct memory call through the same slot is a balanced C call
    // on the way to a cold partition. An untyped slot is not proof.
    auto &Code = I.Segments.front();
    Code.Data = {0x48, 0x83, 0xec, 16, 0xff, 0x15, 0, 0, 0, 0, 0xeb, 0, 0xc3};
    Code.Size = Code.FileSz = Code.Data.size();
    llvm::support::endian::write32le(Code.Data.data() + 6,
                                     Table + Offset - (Entry + 10));
    I.Symbols.front().Name = "sample";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = 12;
    I.addSymbol("sample.cold", Entry + 12, 1, true).Origin = NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    MedFunc F;
    F.Entry = Entry + 12;
    const auto Depth = x86LinuxColdFrame(I, F, x86LinuxCalls(I).get());
    if (Bound)
      EXPECT_EQ(Depth, 16);
    else
      EXPECT_FALSE(Depth);
  }
}

TEST(X86LinuxKernelSource, SparseKernelArgumentsKeepTheirRegisterPositions) {
  // Only RSI and R9 are used. They are the second and sixth arguments,
  // not the first and second, even when the entire body is one log call.
  auto I = linkedSiteImage(Arch::X64,
                           {0x0f, 0xb6, 0x56, 7, // movzx edx, byte [rsi+7]
                            0x4c, 0x89, 0xcf,    // mov rdi,r9
                            0xbe, 0, 0, 0, 0,    // mov esi,format
                            0xe8, 1, 0, 0, 0, 0xc3, 0xc3},
                           ".rodata", 3);
  llvm::support::endian::write32le(I.Segments.front().Data.data() + 8,
                                   SiteTable);
  I.Segments.back().Flags = SegmentFlags::Readable;
  for (auto &Sec : I.Sections)
    if (Sec.Name == ".rodata")
      Sec.Flags = SegmentFlags::Readable;
  I.Segments.back().Data[0] = '%';
  I.Segments.back().Data[1] = 'u';
  I.Symbols.front().Size = 18;
  I.addSymbol("btf_show", Entry + 18, 1, true).Origin = NameOrigin::Stated;
  readX86LinuxPatchSites(I);
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
    EXPECT_EQ(F.Params.size(), 6u);
    const auto Call = C.rsplit("btf_show(").second.split(';').first;
    EXPECT_TRUE(Call.contains("arg5")) << C.str();
    EXPECT_TRUE(Call.contains("\"%u\"")) << C.str();
    EXPECT_FALSE(Call.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, LinkedBTFBindsOnlyTheLoadedCallbackMember) {
  // mov rax,[rdi+8]; test rax,rax; jz empty; mov edi,17; mov esi,7;
  // call rax; ret; empty: xor eax,eax; ret. ESI is scratch, not an input.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x8b, 0x47, 8,    0x48, 0x85, 0xc0, 0x74, 13,
                  0xbf, 17,   0,    0,    0,    0xbe, 7,    0,    0,
                  0,    0xff, 0xd0, 0xc3, 0x31, 0xc0, 0xc3});
  auto &Caller = I.Symbols.front();
  Caller.Name = "apply";
  Caller.Origin = NameOrigin::Stated;
  Segment Data;
  Data.VA = Entry + 0x1000;
  Data.Flags = SegmentFlags::Readable;
  // int apply(struct ops *); struct ops { ...; int (*fn)(int); };
  constexpr char Names[] = "\0int\0ops\0fn\0apply\0peek";
  constexpr uint32_t Types[] = {
      1,  0x01000000, 4,  0x01000020,        // 1: int
      0,  0x0d000001, 1,  0,          1,     // 2: callback prototype
      0,  0x02000000, 2,                     // 3: callback pointer
      5,  0x04000001, 16, 9,          3, 64, // 4: ops
      0,  0x02000000, 4,                     // 5: ops *
      0,  0x0d000001, 1,  0,          5,     // 6: apply prototype
      12, 0x0c000001, 6,                     // 7: apply
      18, 0x0c000001, 6};                    // 8: peek
  auto Word = [&](uint32_t W) {
    for (unsigned Shift = 0; Shift != 32; Shift += 8)
      Data.Data.push_back(static_cast<uint8_t>(W >> Shift));
  };
  for (uint32_t W : {0x1eb9fu, 24u, 0u, unsigned(sizeof(Types)),
                     unsigned(sizeof(Types)), unsigned(sizeof(Names))})
    Word(W);
  for (auto W : Types)
    Word(W);
  for (char C : Names)
    Data.Data.push_back(C);
  Data.Size = Data.FileSz = Data.Data.size();
  Section BTF;
  BTF.Name = ".BTF";
  BTF.VA = Data.VA;
  BTF.Size = BTF.FileSz = Data.Size;
  I.Segments.push_back(std::move(Data));
  I.Sections.push_back(BTF);

  auto Check = [](BinaryImage &Image, bool Bound) {
    checkKernelProjection(
        Image, [Bound](const MedFunc &F, llvm::StringRef Text) {
          ASSERT_EQ(F.CallInfos.size(), 1u);
          const auto &CI = F.CallInfos.front();
          const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
          EXPECT_TRUE(CI.IsIndirect);
          EXPECT_EQ(bool(Op.IntegerCallSignature), Bound) << Text.str();
          if (Bound) {
            EXPECT_EQ(CI.Args.size(), 1u);
            ASSERT_TRUE(Op.IntegerCallSignature);
            ASSERT_EQ(Op.IntegerCallSignature->Parameters.size(), 1u);
            EXPECT_EQ(Op.IntegerCallSignature->Parameters.front().Bytes, 4u);
            EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
          }
        });
  };
  Check(I, true);
  auto Unrelated = I;
  Unrelated.Segments.front().Data[3] = 0;
  Check(Unrelated, false);
  auto OtherBase = I;
  OtherBase.Segments.front().Data[2] = 0x46; // [rsi+8], no such parameter
  Check(OtherBase, false);
  auto Aliased = I;
  auto Alias = Aliased.Symbols.front();
  Alias.Name = "alias";
  Aliased.Symbols.push_back(Alias);
  Check(Aliased, false);

  // The back edge of a contended retry can keep the receiver in a
  // register. A write on just that path invalidates the proof.
  for (bool Keep : {true, false}) {
    auto Spin = I;
    auto &S = Spin.Segments.front();
    S.Data = {0x89, 0xf2, // mov edx,esi
              0x85, 0xd2,
              0x74, 6,                           // test edx,edx; jz dispatch
              0xf3, 0x90,                        // pause
              0x31, uint8_t(Keep ? 0xd2 : 0xff), // clear edx or edi
              0xeb, 0xf6,                        // retry
              0x48, 0x8b,
              0x47, 8, // rax = [rdi+8]
              0xbf, 17,
              0,    0,
              0, // edi = 17
              0xbe, 7,
              0,    0,
              0, // esi is scratch
              0xff, 0xd0,
              0xc3};
    Spin.Symbols.front().Size = S.Size = S.FileSz = S.Data.size();
    Check(Spin, Keep);
  }

  // Both arms may load the same member through different registers.
  // An unrelated second pointer cannot authorize the call at the join.
  for (bool Same : {true, false}) {
    auto Split = I;
    auto &S = Split.Segments.front();
    S.Data = {0x48, 0x89, uint8_t(Same ? 0xfa : 0xf2), // rdx = rdi or rsi
              0x85, 0xc9, 0x74,
              6, // test ecx,ecx; jz else
              0x48, 0x8b, 0x47,
              8,    0xeb, 4, // rax = [rdi+8]; jmp join
              0x48, 0x8b, 0x42,
              8, // else: rax = [rdx+8]
              0xbf, 17,   0,
              0,    0,    0xbe,
              7,    0,    0,
              0,    0xff, 0xd0,
              0xc3};
    Split.Symbols.front().Size = S.Size = S.FileSz = S.Data.size();
    Check(Split, Same);
  }

  // One branch saves the receiver across a unary helper. This is a spill,
  // not another field load. A different carrier or an intervening store
  // must still make the join fail.
  for (unsigned K : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(K);
    auto Spill = I;
    auto &S = Spill.Segments.front();
    S.Data = {0x48, 0x83, 0xec, 8,                // sub rsp,8
              0x85, 0xd2, 0x74, 13,               // test edx,edx; jz join
              0x48, 0x89, 0x3c, 0x24,             // [rsp]=rdi
              0xe8, 15,   0,    0,    0,          // call peek
              0x48, 0x8b, 0x3c, 0x24,             // rdi=[rsp]
              0x48, 0x8b, 0x47, 8,    0xff, 0xd0, // join: call [rdi+8]
              0x48, 0x83, 0xc4, 8,    0xc3,       // add rsp,8; ret
              0x31, 0xc0, 0xc3};                  // peek
    if (K == 1)
      S.Data[10] = 0x34; // spill rsi
    if (K == 2) {
      S.Data.insert(S.Data.begin() + 17, {0x89, 0x04, 0x24});
      S.Data[7] += 3;
      S.Data[13] += 3;
    }
    S.Size = S.FileSz = S.Data.size();
    const auto Size = S.Size - 3;
    Spill.Symbols.front().Size = Size;
    Spill.addSymbol(K == 3 ? "untyped" : "peek", Entry + Size, 3, true).Origin =
        NameOrigin::Stated;
    checkKernelProjection(Spill, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &CI = F.CallInfos.back();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), K == 0) << C.str();
    });
  }

  // A clone absent from BTF forwards the identical incoming receiver to a
  // linked helper and to its member. A different receiver or a method
  // taking int rather than ops * cannot establish that contract.
  for (unsigned K : {0u, 1u, 2u}) {
    SCOPED_TRACE(K);
    auto Clone = I;
    auto &S = Clone.Segments.front();
    S.Data = {0x53, 0x48, 0x89, 0xfb,        // push rbx; rbx=rdi
              0xe8, 11,   0,    0,    0,     // call apply
              0x48, 0x8b, 0x43, 8,           // rax=[rbx+8]
              0x48, 0x89, 0xdf, 0xff, 0xd0,  // rdi=rbx; call rax
              0x5b, 0xc3, 0x31, 0xc0, 0xc3}; // pop rbx; ret; apply
    if (K == 1)
      S.Data[15] = 0xf7; // rdi=rsi
    S.Size = S.FileSz = S.Data.size();
    const auto Size = S.Size - 3;
    Clone.Symbols.front().Name = "clone";
    Clone.Symbols.front().Size = Size;
    Clone.addSymbol("apply", Entry + Size, 3, true).Origin = NameOrigin::Stated;
    if (K != 2) // callback takes ops * in place of int
      llvm::support::endian::write32le(
          Clone.Segments.back().Data.data() + 24 + 8 * 4, 5);
    checkKernelProjection(Clone, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &CI = F.CallInfos.back();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), K == 0) << C.str();
    });
  }

  // A resumed WARN and a locked bit update keep a live GPR, not the
  // contents of memory. Track the ops pointer in RDI across both. A
  // partial write, even on just one edge, invalidates that proof.
  for (bool Clobber : {false, true}) {
    SCOPED_TRACE(Clobber);
    auto Across =
        linkedSiteImage(Arch::X64,
                        {// test edx,edx; jz join; ud2; nop/nop or mov dil,0
                         0x85, 0xd2, 0x74, 5, 0x0f, 0x0b, 0x90, 0x90, 0x90,
                         // join: lock bts dword ptr [rdi],1; mov rax,[rdi+8]
                         0xf0, 0x0f, 0xba, 0x2f, 1, 0x48, 0x8b, 0x47, 8,
                         // mov edi,17; mov esi,7; call rax; ret
                         0xbf, 17, 0, 0, 0, 0xbe, 7, 0, 0, 0, 0xff, 0xd0, 0xc3},
                        "__bug_table", 8);
    if (Clobber) {
      auto &Bytes = Across.Segments.front().Data;
      Bytes[6] = 0x40;
      Bytes[7] = 0xb7;
      Bytes[8] = 0;
    }
    bugRecord(Across, 0, Entry + 4, false, 1);
    Across.Symbols.front().Name = "apply";
    Across.Symbols.front().Origin = NameOrigin::Stated;
    Across.Segments.push_back(I.Segments.back());
    Across.Sections.push_back(BTF);
    Across.Sections.back().VA = Across.Segments.back().VA = SiteTable + 0x1000;
    readX86LinuxPatchSites(Across);
    checkKernelProjection(Across, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), !Clobber) << Text.str();
      if (!Clobber)
        EXPECT_EQ(CI.Args.size(), 1u) << Text.str();
      EXPECT_EQ(Text.count("661: ud2"), 1u) << Text.str();
      EXPECT_TRUE(Text.contains("lock bts")) << Text.str();
    });
  }

  // REP STOS changes DI and CX, not DX. Changing even the low byte of
  // DX invalidates the caller-to-field proof.
  for (bool Clobber : {false, true}) {
    auto Rep = I;
    auto &Text = Rep.Segments.front();
    Text.Data = {0x48, 0x8b, 0x57, 8, // mov rdx,[rdi+8]
                 0xf3, 0x48, 0xab,    // rep stosq
                 0x90, 0x90,          // nop/nop or mov dl,0
                 0xbf, 17,   0,    0, 0, 0xbe, 7, 0, 0, 0, 0xff, 0xd2, 0xc3};
    Text.Size = Text.FileSz = Rep.Symbols.front().Size = Text.Data.size();
    if (Clobber) {
      Text.Data[7] = 0xb2;
      Text.Data[8] = 0;
    }
    Check(Rep, !Clobber);
  }

  // Keep the ops pointer in R8 across a mutable page-word conversion.
  // Ordinary calls do not preserve it. An unrelated patch record cannot
  // establish the callback type even if the initial slot value matches.
  for (bool Match : {false, true}) {
    auto Across = paravirtSlotImage("_paravirt_ident_64",
                                    {0x48, 0x89, 0xf8, 0xc3}, Match);
    auto &Bytes = Across.Segments.front().Data;
    Bytes[0] = 0x49;
    Bytes[2] = 0xf8; // mov r8,rdi
    const uint8_t Invoke[] = {0x49, 0x8b, 0x40, 8, 0xff, 0xd0, 0xc3};
    std::copy(std::begin(Invoke), std::end(Invoke), Bytes.begin() + 9);
    Across.Symbols.front().Name = "apply";
    Across.Symbols.front().Origin = NameOrigin::Stated;
    Across.Segments.push_back(I.Segments.back());
    Across.Sections.push_back(BTF);
    checkKernelProjection(Across, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned InvokeCount = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL && Op.Addr == Entry + 13) {
            ++InvokeCount;
            EXPECT_EQ(bool(Op.IntegerCallSignature), Match) << C.str();
          }
      EXPECT_EQ(InvokeCount, 1u);
    });
  }

  // void apply(struct ops *p) { p->fn(17); }  A void call clobbers
  // RAX, which used to hold the dispatch pointer. Neither that pointer
  // nor an unknown result can be returned by apply.
  auto Notify = I;
  auto &Code = Notify.Segments.front().Data;
  Code = {0x48, 0x8b, 0x47, 8, 0xbf, 17, 0, 0, 0, 0xff, 0xd0, 0xc3};
  Notify.Symbols.front().Size = Notify.Segments.front().Size =
      Notify.Segments.front().FileSz = Code.size();
  auto &Table = Notify.Segments.back().Data;
  constexpr size_t Header = 24;
  Table[Header + 6 * 4] = 0;  // callback result
  Table[Header + 23 * 4] = 0; // apply result
  checkKernelProjection(Notify, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    ASSERT_TRUE(CI.IsIndirect);
    ASSERT_TRUE(CI.SourceCalleeType) << Text.str();
    EXPECT_EQ(CI.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
    EXPECT_TRUE(F.ReturnsNoValue) << Text.str();
    EXPECT_TRUE(Text.contains("void apply(")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });

  // A tail retpoline reads the same field. The synthetic RETURN does
  // not turn the dispatch pointer into an integer result.
  auto Tail = Notify;
  auto &T = Tail.Segments.front();
  T.Data = {0x48, 0x8b, 0x47, 8, 0xbf, 17, 0,    0,    0,    0xe9, 0,    0,   0,
            0,    0xe8, 1,    0, 0,    0,  0xcc, 0x48, 0x89, 4,    0x24, 0xc3};
  T.FileSz = T.Size = T.Data.size();
  Tail.Symbols.front().Size = 14;
  Tail.addSymbol("dispatch", Entry + 14, 11, true);
  readX86LinuxPatchSites(Tail);
  checkKernelProjection(Tail, [](const MedFunc &F, llvm::StringRef Text) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    ASSERT_TRUE(CI.IsIndirect);
    ASSERT_EQ(CI.Args.size(), 1u);
    EXPECT_EQ(CI.Args[0].ConstVal, 17u);
    ASSERT_TRUE(CI.SourceCalleeType) << Text.str();
    EXPECT_EQ(CI.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
    EXPECT_TRUE(F.ReturnsNoValue) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });

  const auto Extend = [](BinaryImage &Module, size_t Start, size_t Count,
                         unsigned Type) {
    auto &Data = Module.Segments.back();
    auto &Bytes = Data.Data;
    Bytes[Header + (Start + 1) * 4] += Count;
    for (size_t N = 0; N < Count; ++N)
      Bytes.insert(Bytes.begin() + Header + (Start + 5) * 4,
                   {0, 0, 0, 0, uint8_t(Type), 0, 0, 0});
    for (size_t Offset : {12, 16})
      llvm::support::endian::write32le(Bytes.data() + Offset,
                                       sizeof(Types) + Count * 8);
    Module.Sections.front().Size = Module.Sections.front().FileSz = Data.Size =
        Data.FileSz = Bytes.size();
  };
  // Call a supplied function if non-null, else ops->fn. A record pointer
  // in place of the supplied function cannot authorize the join.
  for (bool Match : {true, false}) {
    auto Joined = I;
    Extend(Joined, 21, 1, Match ? 3 : 5);
    auto &S = Joined.Segments.front();
    S.Data = {0x48, 0x85, 0xf6, 0x75, 4, 0x48, 0x8b, 0x77, 8,    0x48,
              0x89, 0xf0, 0xbf, 17,   0, 0,    0,    0xff, 0xd0, 0xc3};
    Joined.Symbols.front().Size = S.Size = S.FileSz = S.Data.size();
    Check(Joined, Match);
  }

  // Seven scalar arguments: six registers and exactly one stack slot.
  auto Stacked = I;
  Extend(Stacked, 4, 6, 1);
  auto &S = Stacked.Segments.front();
  S.Data = {0x48, 0x8b, 0x47, 8,    0x6a, 7,    0xbf, 1, 0,    0,    0, 0xbe,
            2,    0,    0,    0,    0xba, 3,    0,    0, 0,    0xb9, 4, 0,
            0,    0,    0x41, 0xb8, 5,    0,    0,    0, 0x41, 0xb9, 6, 0,
            0,    0,    0xff, 0xd0, 0x48, 0x83, 0xc4, 8, 0xc3};
  Stacked.Symbols.front().Size = S.Size = S.FileSz = S.Data.size();
  checkKernelProjection(Stacked, [](const MedFunc &F, llvm::StringRef C) {
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &CI = F.CallInfos.front();
    ASSERT_TRUE(F.Blocks[CI.BlockId].Ops[CI.OpIdx].IntegerCallSignature);
    ASSERT_EQ(CI.Args.size(), 7u) << C.str();
    EXPECT_EQ(CI.IntegerRegisterArgCount, 6);
    for (size_t N = 0; N < 6; ++N)
      EXPECT_EQ(CI.Args[N].ConstVal, N + 1) << C.str();
    const auto &Params =
        F.Blocks[CI.BlockId].Ops[CI.OpIdx].IntegerCallSignature->Parameters;
    ASSERT_EQ(Params.size(), 7u);
    EXPECT_EQ(Params.back().Kind, SourceABICarrierKind::Stack);
    EXPECT_EQ(Params.back().StackOffset, 8);
    EXPECT_EQ(Params.back().Bytes, 4u);
    EXPECT_TRUE(C.contains(", 7)") || C.contains(" = 7;")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });

  // A field with a (void) prototype consumes no register even when
  // the caller left scratch data in EDI. A variadic marker is different:
  // it is a real, trailing parameter with type ID zero.
  for (bool Variadic : {false, true}) {
    SCOPED_TRACE(Variadic);
    auto Empty = Notify;
    auto &Data = Empty.Segments.back();
    auto &Bytes = Data.Data;
    if (Variadic)
      Bytes[Header + 8 * 4] = 0;
    else {
      Bytes[Header + 5 * 4] = 0;
      Bytes.erase(Bytes.begin() + Header + 7 * 4,
                  Bytes.begin() + Header + 9 * 4);
      llvm::support::endian::write32le(Bytes.data() + 12, sizeof(Types) - 8);
      llvm::support::endian::write32le(Bytes.data() + 16, sizeof(Types) - 8);
      auto &Section = Empty.Sections.front();
      ASSERT_EQ(Section.Name, ".BTF");
      Section.Size = Section.FileSz = Data.Size = Data.FileSz = Bytes.size();
    }
    checkKernelProjection(Empty, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), !Variadic) << Text.str();
      if (!Variadic) {
        EXPECT_TRUE(CI.Args.empty()) << Text.str();
        ASSERT_TRUE(CI.SourceCalleeType) << Text.str();
        EXPECT_EQ(CI.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      }
    });
  }
}

template <size_t N, size_t L>
static void addCallbackBTF(BinaryImage &I, const uint32_t (&Types)[N],
                           const char (&Names)[L]) {
  Segment Data;
  Data.VA = Entry + 0x1000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.resize(24 + sizeof(Types));
  uint8_t *Ptr = Data.Data.data();
  for (uint32_t W : {0x1eb9fu, 24u, 0u, unsigned(sizeof(Types)),
                     unsigned(sizeof(Types)), unsigned(sizeof(Names))}) {
    llvm::support::endian::write32le(Ptr, W);
    Ptr += 4;
  }
  for (uint32_t W : Types) {
    llvm::support::endian::write32le(Ptr, W);
    Ptr += 4;
  }
  llvm::append_range(Data.Data, Names);
  Data.Size = Data.FileSz = Data.Data.size();
  Section BTF;
  BTF.Name = ".BTF";
  BTF.VA = Data.VA;
  BTF.Size = BTF.FileSz = Data.Size;
  I.Segments.push_back(std::move(Data));
  I.Sections.push_back(BTF);
}

TEST(X86LinuxKernelSource, SyscallSavesThePhysicalStackBeforeSwitching) {
  for (bool Compat : {false, true}) {
    std::vector<uint8_t> B{0x0f, 0x01, 0xf8};
    if (Compat)
      B.insert(B.end(), {0x41, 0x89, 0xe0}); // mov r8d,esp
    else
      B.insert(B.end(), {0x65, 0x48, 0x89, 0x24, 0x25, 0x14, 0x30, 0, 0});
    // An alternative can make the CR3 sequence reachable.
    B.insert(B.end(), {0xeb, 6, 0x0f, 0x20, 0xdc, 0x0f, 0x22, 0xdc, 0x65, 0x48,
                       0x8b, 0x24, 0x25, 0, 0x40, 0, 0, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
    const std::string Owner =
        Compat ? "entry_SYSCALL_compat" : "entry_SYSCALL_64";
    I.Symbols.front().Name = Owner;
    I.Symbols.front().Origin = NameOrigin::Stated;
    const auto End = Entry + I.Symbols.front().Size - 1;
    I.addSymbol(Owner + "_safe_stack", End, 0, false).Origin =
        NameOrigin::Stated;
    I.addSymbol("cpu_tss_rw", 0x3000, 256, false).Origin = NameOrigin::Stated;
    I.addSymbol("cpu_current_top_of_stack", 0x4000, 8, false).Origin =
        NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef Text) {
      EXPECT_TRUE(Text.contains("attribute__((naked))")) << Text.str();
      EXPECT_TRUE(
          Text.contains(Compat ? "%esp, %r8d" : "%rsp, %gs:cpu_tss_rw+20"));
      EXPECT_TRUE(Text.contains("%cr3, %rsp"));
      EXPECT_TRUE(Text.contains("%rsp, %cr3"));
      EXPECT_TRUE(Text.contains("%gs:cpu_current_top_of_stack, %rsp"));
      EXPECT_TRUE(Text.contains("jmp " + Owner + "_safe_stack"));
    });
    I.Segments.front().Data[End - Entry - 4] = 8; // outside the per-CPU object
    EXPECT_TRUE(x86LinuxNativeFrame(I, Entry, Owner).empty());
  }
}

TEST(X86LinuxKernelSource, SplitVectorRetainsBothStackContracts) {
  std::vector<uint8_t> B{0xfc, 0x6a, 0xff, 0xf6, 0x44, 0x24, 0x10, 3,    0x75,
                         18,   0xe8, 0,    0,    0,    0,    0x48, 0x89, 0xe7,
                         0xe8, 0,    0,    0,    0,    0xe9, 0,    0,    0,
                         0,    0xe8, 0,    0,    0,    0,    0x48, 0x89, 0xc4,
                         0x48, 0x89, 0xe7, 0xe8, 0,    0,    0,    0,    0xe9,
                         0,    0,    0,    0};
  constexpr unsigned Sites[] = {10, 18, 23, 28, 39, 44};
  constexpr const char *Names[] = {"paranoid_entry",  "exc_debug",
                                   "paranoid_exit",   "error_entry",
                                   "noist_exc_debug", "error_return"};
  const auto Size = B.size();
  for (unsigned At : Sites) {
    llvm::support::endian::write32le(B.data() + At + 1, B.size() - At - 5);
    B.push_back(0xc3);
  }
  auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
  I.Symbols.front().Name = "asm_exc_debug";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.Symbols.front().Size = Size;
  for (auto [J, Name] : llvm::enumerate(Names))
    I.addSymbol(Name, Entry + Size + J, 1, true).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  const auto Text = x86LinuxNativeFrame(I, Entry, "asm_exc_debug");
  for (auto Name : Names)
    EXPECT_NE(Text.find(Name), std::string::npos) << Text;
  EXPECT_NE(Text.find("%rax, %rsp"), std::string::npos);
  I.Segments.front().Data[9]++; // branch into the CALL
  EXPECT_TRUE(x86LinuxNativeFrame(I, Entry, "asm_exc_debug").empty());
}

TEST(X86LinuxKernelSource, NmiLabelsShareTheHardwareReturn) {
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x90, 0x85, 0xdb, 0x75, 3,    0x0f, 0x01, 0xf8, 0x41, 0x5f,
                  0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5d, 0x5b, 0x41, 0x5b,
                  0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x58, 0x59, 0x5a, 0x5e,
                  0x5f, 0x48, 0x83, 0xc4, 0x30, 0xfd, 0x48, 0xcf});
  I.Symbols.front().Name = "asm_exc_nmi";
  I.Symbols.front().Origin = NameOrigin::Stated;
  I.addSymbol("nmi_no_fsgsbase", Entry + 1, 0, false).Origin =
      NameOrigin::Stated;
  I.addSymbol("nmi_swapgs", Entry + 5, 0, false).Origin = NameOrigin::Stated;
  I.addSymbol("nmi_restore", Entry + 8, 0, false).Origin = NameOrigin::Stated;
  markLinkedKernel(I);
  auto Text = x86LinuxNativeFrame(I, Entry + 1, "nmi_no_fsgsbase");
  EXPECT_NE(Text.find("jne 1f"), std::string::npos) << Text;
  EXPECT_NE(Text.find("swapgs"), std::string::npos);
  EXPECT_NE(Text.find("1: popq %r15"), std::string::npos);
  EXPECT_NE(Text.find("iretq"), std::string::npos);
  I.Segments.front().Data.back() = 0xc3;
  EXPECT_TRUE(x86LinuxNativeFrame(I, Entry + 1, "nmi_no_fsgsbase").empty());
}

TEST(X86LinuxKernelSource, VerwSelectorIsDataEvenInExecutableStorage) {
  std::vector<uint8_t> B(64, 0xcc);
  B[0] = 0x18;
  B[1] = 0;
  auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
  auto &S = I.Symbols.front();
  S.Name = "x86_verw_sel";
  S.Origin = NameOrigin::Stated;
  S.IsFunc = false;
  checkKernelProjection(I, [](const MedFunc &, llvm::StringRef Text) {
    EXPECT_TRUE(Text.contains("x86_verw_sel: .short 0x18")) << Text.str();
    EXPECT_TRUE(Text.contains(".fill 62,1,0xcc"));
    EXPECT_FALSE(Text.contains("x86_verw_sel("));
  });
  I.Segments.front().Data.back() = 0xc3;
  EXPECT_FALSE(x86LinuxVerwSelector(I, Entry, "x86_verw_sel"));
}

TEST(X86LinuxKernelSource, SelectedXenTrampolineKeepsShortPayload) {
  // mov eax,17; xor edi,edi; xor esi,esi; call trampoline; ret
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0xb8, 17,   0, 0, 0, 0x31, 0xff, 0x31, 0xf6, 0xe8, 1, 0, 0, 0,
                  0xc3, 0xe9, 3, 0, 0, 0,    0x0f, 0xb9, 0xcc, 0xc3});
  I.Symbols.front().Size = 15;
  I.addSymbol("__SCT__xen_hypercall", Entry + 15, 8, true).Origin =
      NameOrigin::Stated;
  I.addSymbol("xen_hypercall_hvm", Entry + 23, 1, true).Origin =
      NameOrigin::Stated;
  checkKernelProjection(
      I,
      [](const MedFunc &F, llvm::StringRef C) {
        if (!F.CallInfos.empty())
          EXPECT_EQ(F.CallInfos.front().Args.size(), 3u);
        EXPECT_TRUE(C.contains("movq %rdi, %rax")) << C.str();
        EXPECT_TRUE(C.contains("movq %r8, %r10"));
        EXPECT_TRUE(C.contains("jmp xen_hypercall_hvm"));
        EXPECT_FALSE(C.contains("no recovered"));
        llvm::SmallVector<llvm::StringRef> Lines;
        C.split(Lines, '\n');
        bool Found = false;
        for (auto L : Lines)
          if (L.starts_with(" ") && L.contains("__SCT__xen_hypercall(")) {
            EXPECT_EQ(L.count(','), 2u) << C.str();
            Found = true;
          }
        EXPECT_TRUE(Found);
      },
      Entry + 15);
}

TEST(X86LinuxKernelSource, VariadicPrinterChecksEveryIncomingFormat) {
  for (unsigned Kind : {0u, 1u, 2u}) {
    // R10 = cbs->cb_print. ECX is a stale word unless the second
    // format needs it. Another member is not cbs->private_data.
    std::vector<uint8_t> B{0x4c, 0x8b, 0x17, 0x85, 0xd2, 0x74, 21};
    for (unsigned J : {0u, 1u}) {
      B.insert(B.end(), {0x48, 0x8b, 0x7f, uint8_t(J && Kind == 2 ? 16 : 24),
                         0xbe, 0, 0, 0, 0});
      llvm::support::endian::write32le(B.data() + B.size() - 4,
                                       SiteTable + 8 * J);
      B.insert(B.end(), {0xba, 2, 0, 0, 0, 0xb9, 3, 0, 0, 0});
      if (!J)
        B.insert(B.end(), {0xeb, 19});
    }
    B.insert(B.end(), {0xe9, 0, 0, 0, 0});
    const auto Size = B.size();
    // Call into the retpoline, replace the return PC and return.
    B.insert(B.end(), {0xe8, 7, 0, 0, 0, 0xf3, 0x90, 0x0f, 0xae, 0xe8, 0xeb,
                       0xf9, 0x4c, 0x89, 0x14, 0x24, 0xc3});
    auto I = linkedSiteImage(Arch::X64, std::move(B), ".rodata", 16);
    I.Symbols.front().Size = Size;
    I.Symbols.front().Name = "print_bpf_insn";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("__x86_indirect_thunk_r10", Entry + Size, 17, true).Origin =
        NameOrigin::Stated;
    auto &Data = I.Segments.back();
    Data.Flags = SegmentFlags::Readable;
    for (auto &S : I.Sections)
      if (S.Name == ".rodata")
        S.Flags = SegmentFlags::Readable;
    std::memcpy(Data.Data.data(), "a%02x", 6);
    std::memcpy(Data.Data.data() + 8, Kind == 1 ? "b%x%u" : "b%02x", 6);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      EXPECT_EQ(F.CallInfos.front().Args.size(), Kind ? 4u : 3u) << C.str();
      if (!Kind) {
        const auto &CI = F.CallInfos.front();
        ASSERT_TRUE(CI.SourceCalleeType);
        ASSERT_TRUE(CI.SourceCalleeType->FunctionVariadic);
        EXPECT_EQ(CI.SourceCalleeType->ParamTypes.size(), 2u);
        EXPECT_EQ(CI.VarArgFixedCount, 2);
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386VariadicPrinterKeepsAllWordsOnStack) {
  for (bool OtherMember : {false, true}) {
    auto I = linkedSiteImage(
        Arch::X86,
        {0x8b, 0x08,                                // mov ecx,[eax]
         0x6a, 7, 0x68, 0, 0, 0, 0,                 // push code; push format
         0xff, 0x70, uint8_t(OtherMember ? 8 : 12), // push [eax+off]
         0xff, 0xd1, 0x83, 0xc4, 12, 0xc3},
        ".rodata", 8);
    I.Symbols.front().Name = "print_bpf_insn";
    I.Symbols.front().Origin = NameOrigin::Stated;
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 5,
                                     SiteTable);
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &Sec : I.Sections)
      if (Sec.Name == ".rodata")
        Sec.Flags = SegmentFlags::Readable;
    std::memcpy(I.Segments.back().Data.data(), "%02x", 5);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(CI.VarArgFixedCount, OtherMember ? -1 : 2) << C.str();
      if (!OtherMember) {
        ASSERT_EQ(CI.Args.size(), 3u);
        EXPECT_EQ(CI.Args[1].Provenance,
                  ConstantAddressProvenance::DataAddress);
        EXPECT_TRUE(C.contains(", ...)")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, ColdXenPayloadMustAgreeAcrossParentPaths) {
  for (unsigned Variant : {0u, 1u, 2u}) {
    SCOPED_TRACE(Variant);
    // The two entry paths agree on the depth, but may disagree on
    // the selector or the frame pointer. Neither word is a C argument.
    const uint8_t Selector = Variant == 1 ? 32 : 33;
    const uint8_t Offset = Variant == 2 ? 16 : 8;
    // clang-format off
    std::vector<uint8_t> B{
        0x48, 0x83, 0xec, 24,              // sub rsp,24
        0x41, 0xbe, 33, 0, 0, 0,           // mov r14d,33
        0x48, 0x8d, 0x6c, 0x24, 8,         // lea rbp,[rsp+8]
        0x85, 0xc9, 0x74, 13,              // test ecx,ecx; jz cold
        0x41, 0xbe, Selector, 0, 0, 0,     // mov r14d,selector
        0x48, 0x8d, 0x6c, 0x24, Offset,    // lea rbp,[rsp+offset]
        0xeb, 0};                          // jmp cold
    const auto Cold = B.size();
    B.insert(B.end(), {
        0xbf, 24, 0, 0, 0,                 // mov edi,24
        0x48, 0x89, 0xee,                  // mov rsi,rbp
        0x48, 0x89, 0x54, 0x24, 8,         // mov [rsp+8],rdx
        0x44, 0x89, 0xf0,                  // mov eax,r14d
        0xe8, 5, 0, 0, 0,                  // call trampoline
        0x48, 0x83, 0xc4, 24, 0xc3});      // add rsp,24; ret
    // clang-format on
    const auto Thunk = B.size();
    B.insert(B.end(), {0xe9, 3, 0, 0, 0, 0x0f, 0xb9, 0xcc, 0xc3});
    auto I = linkedSiteImage(Arch::X64, std::move(B), ".data", 4);
    I.Symbols.front().Name = "notify";
    I.Symbols.front().Size = Cold;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Entry = Entry + Cold;
    I.addSymbol("notify.cold", I.Entry, Thunk - Cold, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("__SCT__xen_hypercall", Entry + Thunk, 8, true).Origin =
        NameOrigin::Stated;
    I.addSymbol("xen_hypercall_hvm", Entry + Thunk + 8, 1, true).Origin =
        NameOrigin::Stated;
    readX86LinuxPatchSites(I);
    ASSERT_TRUE(x86LinuxColdPart(I, I.Entry));
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      // The fixed register contract is on the call itself, including
      // when the source pipeline no longer retains a CallInfo.
      const unsigned Count = Variant ? 6 : 3;
      unsigned Found = 0;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL)
            continue;
          ++Found;
          ASSERT_TRUE(Op.IntegerCallSignature);
          EXPECT_EQ(Op.IntegerCallSignature->Parameters.size(), Count);
          ASSERT_EQ(Op.NumInputs, Count + 1);
          if (!Variant) {
            ASSERT_TRUE(Op.Inputs[1].isConst());
            EXPECT_EQ(Op.Inputs[1].ConstVal, 33u);
            EXPECT_TRUE(llvm::any_of(Block.Ops, [&](const MedOp &Store) {
              return Store.Opcode == NdOp::STORE && !Store.Dead &&
                     Store.Inputs[0] == Op.Inputs[3];
            })) << C.str();
          }
        }
      EXPECT_EQ(Found, 1u) << C.str();
      llvm::SmallVector<llvm::StringRef> Lines;
      C.split(Lines, '\n');
      const auto Call = llvm::find_if(Lines, [](llvm::StringRef L) {
        return L.starts_with(" ") && L.contains("__SCT__xen_hypercall(");
      });
      ASSERT_NE(Call, Lines.end()) << C.str();
      EXPECT_EQ(Call->count(','), Count - 1) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, I386PrivateDataProofChecksTheReachingSpill) {
  for (bool Overlap : {false, true}) {
    SCOPED_TRACE(Overlap);
    std::vector<uint8_t> B{0x8b, 0x08,           // mov ecx,[eax]
                           0x83, 0xec, 8,        // sub esp,8
                           0x8b, 0x50, 12,       // mov edx,[eax+12]
                           0x89, 0x54, 0x24, 4}; // mov [esp+4],edx
    if (Overlap)
      B.insert(B.end(), {0xc6, 0x44, 0x24, 5, 0});
    B.insert(B.end(), {0x6a, 7, 0x68, 0, 0, 0, 0});
    llvm::support::endian::write32le(B.data() + B.size() - 4, SiteTable);
    B.insert(B.end(), {0xff, 0x74, 0x24, 12, // push [esp+12]
                       0xff, 0xd1, 0x83, 0xc4, 20, 0xc3});
    auto I = linkedSiteImage(Arch::X86, std::move(B), ".rodata", 8);
    I.Symbols.front().Name = "print_bpf_insn";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Segments.back().Flags = SegmentFlags::Readable;
    for (auto &Sec : I.Sections)
      if (Sec.Name == ".rodata")
        Sec.Flags = SegmentFlags::Readable;
    std::memcpy(I.Segments.back().Data.data(), "%02x", 5);
    readX86LinuxPatchSites(I);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u) << C.str();
      EXPECT_EQ(F.CallInfos.front().VarArgFixedCount, Overlap ? -1 : 2)
          << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFSpilledDecompressorErrorIsUnary) {
  for (unsigned Kind : {0u, 1u, 2u, 3u}) {
    std::vector<uint8_t> B{0x48,
                           0x83,
                           0xec,
                           0x18, // sub rsp,24
                           0x48,
                           0x8b,
                           0x44,
                           0x24,
                           uint8_t(Kind == 1 ? 40 : 32), // incoming stack word
                           0x48,
                           0x89,
                           0x44,
                           0x24,
                           8};
    if (Kind == 3)
      B.insert(B.begin() + 9, {0x48, 0x8b, 0x44, 0x24, 40}); // replace RAX
    if (Kind == 2)
      B.insert(B.end(), {0xc6, 0x44, 0x24, 9, 0}); // overlapping byte
    B.insert(B.end(),
             {0xbe, 1,    0,    0,    0,    0xba, 2,    0,    0,   0,
              0x48, 0x8b, 0x44, 0x24, 8,    0x48, 0xc7, 0xc7, 0,   0x30,
              0,    0,    0xff, 0xd0, 0x48, 0x83, 0xc4, 0x18, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Name = "unlzma";
    I.Symbols.front().Origin = NameOrigin::Stated;
    addCallbackBTF(I, {0, 0x02000000, 0,       // void *
                       0, 0x0d000001, 0, 0, 1, // void (*)(void *)
                       0, 0x02000000, 2, 0, 0x0d000007, 0,          0, 1,
                       0, 1,          0, 1, 0,          1,          0, 1,
                       0, 1,          0, 3, 1,          0x0c000000, 4},
                   "\0unlzma");
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Kind == 0) << C.str();
      if (!Kind)
        EXPECT_EQ(CI.Args.size(), 1u);
    });
  }
}

TEST(X86LinuxKernelSource, EarlyVmRegistrationRelocatesTheRecordNotAlignment) {
  enum Case { Match, OtherCall, Interior, NotLinked, NoObject };
  for (auto K : {Match, OtherCall, Interior, NotLinked, NoObject}) {
    SCOPED_TRACE(K);
    // The alignment has the same bits as a real data symbol.
    constexpr uint32_t Object = 0x200000;
    std::vector<uint8_t> B{0x48, 0xc7, 0xc7, 0,    0,    0, 0,   0xbe,
                           0,    0,    0,    0,    0xe8, 1, 0,   0,
                           0,    0xc3, 0x48, 0x89, 0x77, 8, 0xc3};
    llvm::support::endian::write32le(B.data() + 3,
                                     Object + (K == Interior ? 8 : 0));
    llvm::support::endian::write32le(B.data() + 8, Object);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
    I.LoadsAtLinkAddress = K != NotLinked;
    I.Symbols.front().Size = 18;
    I.addSymbol(K == OtherCall ? "other" : "vm_area_register_early", Entry + 18,
                5, true)
        .Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0vm_area_register_early\0other\0word";
    const uint32_t Types[] = {
        0,          0x02000000, 0, 30,         0x01000000,
        8,          64,         0, 0x0d000002, 0,
        0,          1,          0, 2,          K == OtherCall ? 24u : 1u,
        0x0c000001, 3};
    addCallbackBTF(I, Types, Names);
    Segment Data;
    Data.VA = Object;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(64);
    Data.Size = Data.FileSz = Data.Data.size();
    I.Segments.push_back(std::move(Data));
    if (K != NoObject)
      I.addSymbol("early_area", Object, 64, false).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Seen = 0;
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.Opcode == NdOp::CALL) {
            ++Seen;
            ASSERT_EQ(Op.NumInputs, 3u) << C.str();
            EXPECT_EQ(Op.Inputs[1].Provenance ==
                          ConstantAddressProvenance::DataAddress,
                      K == Match)
                << C.str();
            EXPECT_NE(Op.Inputs[2].Provenance,
                      ConstantAddressProvenance::DataAddress);
          }
      EXPECT_EQ(Seen, 1u) << C.str();
      if (K == Match) {
        const auto Call =
            C.rsplit("vm_area_register_early(").second.split(';').first;
        const auto [Area, Alignment] = Call.split(',');
        // LLVMC shares the linked image storage. HighC names the object.
        EXPECT_TRUE(Area.contains("early_area") ||
                    (Area.contains("unk_" + llvm::utohexstr(Entry)) &&
                     Area.contains("0x" + llvm::utohexstr(Object - Entry))))
            << C.str();
        EXPECT_TRUE(Alignment.contains("0x" + llvm::utohexstr(Object)))
            << C.str();
        EXPECT_FALSE(Alignment.contains("early_area") ||
                     Alignment.contains("unk_"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, EmbeddedTableRequiresTheRequestAndItsBase) {
  enum Case {
    Match,
    Moved,
    OtherRequest,
    OtherBase,
    OtherArgument,
    OtherLink,
    Gap,
    Partial
  };
  for (auto K : {Match, Moved, OtherRequest, OtherBase, OtherArgument,
                 OtherLink, Gap, Partial}) {
    SCOPED_TRACE(K);
    // The offset in the instruction is relative to the embedded object,
    // not to the start of the operations table. RSI is scratch.
    const uint8_t Back = K == Moved     ? 24
                         : K == Gap     ? 8
                         : K == Partial ? 15
                                        : 16;
    auto I = image(
        Arch::X64, BinaryFormat::ELF,
        {0x48, 0x8b, 0x42, 8, // mov rax,[rdx+8]
         0x48, 0x89, uint8_t(K == OtherArgument ? 0xf7 : 0xd7), // mov rdi,rdx
         0x48, 0x8b, 0x40, uint8_t(-Back),     // mov rax,[rax-Back]
         0xbe, 7, 0, 0, 0, 0xff, 0xd0, 0xc3}); // mov esi,7; call rax; ret
    I.Symbols.front().Name = "dispatch";
    I.Symbols.front().Origin = NameOrigin::Stated;
    constexpr char Names[] =
        "\0dispatch\0ahash_request\0crypto_ahash\0crypto_tfm\0tfm\0different";
    // clang-format off
    const uint32_t Types[] = {
      0, 0x02000000, 0, // 1 void *
      37, 0x04000000, 8, // 2 crypto_tfm
      0, 0x02000000, 2, // 3 crypto_tfm *
      K == OtherRequest ? 52u : 10u, 0x04000001, 16, K == OtherLink ? 52u : 48u,
      3, 64, // 4 request
      0, 0x02000000, 4, // 5 request *
      0, 0x0d000001, 1, 0, 5, // 6 method
      0, 0x02000000, 6, // 7 method *
      24, 0x04000002, 32, 0, 7, 0, 0, K == OtherBase ? 4u : 2u,
      K == Moved ? 192u : 128u, // 8 table
      0, 0x0d000003, 1, 0, 1, 0, 1, 0, 5, // 9 caller
      1, 0x0c000001, 9
    };
    // clang-format on
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      const bool Bound = K == Match || K == Moved;
      ASSERT_EQ(bool(Op.IntegerCallSignature), Bound) << C.str();
      if (Bound) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, SavedTableRequiresEveryPathToKeepThePrivateWord) {
  enum Case {
    Match,
    Moved,
    Overlap,
    Escaped,
    ChangedSP,
    UnknownCall,
    Wider,
    WrongReceiver,
    TooSmall
  };
  for (auto K : {Match, Moved, Overlap, Escaped, ChangedSP, UnknownCall, Wider,
                 WrongReceiver, TooSmall}) {
    SCOPED_TRACE(K);
    const uint8_t Slot = K == Moved ? 16 : 8;
    // clang-format off
    std::vector<uint8_t> B = {
      0x53, 0x48, 0x89, 0xfb, // push rbx; mov rbx,rdi
      0x48, 0x83, 0xec, uint8_t(K == TooSmall ? 8 : 48), // sub rsp,frame
      0x48, 0x8b, 0x47, 16, // mov rax,[rdi+16]
      0x48, 0x89, 0x44, 0x24, Slot, // mov [rsp+slot],rax
      0x48, 0x8d, 0x7c, 0x24, uint8_t(K == Escaped ? Slot + 1 : 32),
      0xe8, 0, 0, 0, 0, // call observe
      0x85, 0xc0, 0x74, 5, // test eax,eax; je join
      0xc6, 0x44, 0x24, uint8_t(K == Overlap ? Slot + 7 : Slot + 8),
      0, 0x48, 0x8b, 0x44, 0x24, Slot, // join: mov rax,[rsp+slot]
      0x48, 0x8b, 0x40, 8, // mov rax,[rax+8]
      0x48, 0x89, uint8_t(K == WrongReceiver ? 0xf7 : 0xdf), // mov rdi,rbx
      0xbe, 9, 0, 0, 0, // mov esi,9
      0xff, 0xd0, 0x48, 0x83, 0xc4, uint8_t(K == TooSmall ? 8 : 48),
      0x5b, 0xc3
    };
    // clang-format on
    if (K == ChangedSP) {
      constexpr uint8_t Adjust[] = {0x48, 0x83, 0xc4, 8, 0x90};
      llvm::copy(Adjust, B.begin() + 31);
    }
    const auto Observer = B.size();
    llvm::support::endian::write32le(B.data() + 23, Observer - 27);
    B.insert(B.end(), {0x8b, 0x07, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Name = "dispatch";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = Observer;
    I.addSymbol(K == UnknownCall ? "other" : "observe", Entry + Observer, 3,
                true)
        .Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0dispatch\0observe\0ops\0device";
    // clang-format off
    const uint32_t Types[] = {
      0, 0x02000000, 0, // 1 void *
      0, 0x0d000001, 1, 0, 7, // 2 method
      0, 0x02000000, 2, // 3 method *
      18, 0x04000001, 16, 0, 3, 64, // 4 ops
      0, 0x02000000, 4, // 5 ops *
      22, 0x04000001, 24, 0, 5, 128, // 6 device
      0, 0x02000000, 6, // 7 device *
      0, 0x0d000001, 1, 0, 7, // 8 caller
      1, 0x0c000001, 8, 0, 0x0d000007, 1, 0, 1, 0,
      1, 0, 1, 0, 1, 0, 1, 0, 1,
      0, 1, // 10 stack user
      0, 0x0d000001, 1, 0, 1, // 11 observer
      10, 0x0c000001, K == Wider ? 10u : 11u
    };
    // clang-format on
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Found = 0;
      for (const auto &CI : F.CallInfos) {
        if (!CI.IsIndirect)
          continue;
        ++Found;
        const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
        const bool Bound = K == Match || K == Moved;
        ASSERT_EQ(bool(Op.IntegerCallSignature), Bound) << C.str();
        if (Bound)
          EXPECT_EQ(CI.Args.size(), 1u);
      }
      EXPECT_EQ(Found, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, CapturedFallthroughMustBeAnObservedIP) {
  enum Case { Match, OtherObserver, OtherSlot, OtherValue, NamedEntry };
  for (auto K : {Match, OtherObserver, OtherSlot, OtherValue, NamedEntry}) {
    SCOPED_TRACE(K);
    // clang-format off
    std::vector<uint8_t> B = {
      0x53, 0x48, 0x83, 0xec, 0x20, // push rbx; sub rsp,32
      0x48, 0x89, 0xfb, // mov rbx,rdi
      0x48, 0x8d, 0x05, 0, 0, 0, 0, // lea rax,[rip]
      0x48, 0x89, uint8_t(K == OtherValue ? 0x4c : 0x44),
      0x24, 8, 0x48, 0x8b, 0x43, 0x10, // mov rax,[rbx+16]
      0xbe, 7, 0, 0, 0, 0xff, 0xd0, // mov esi,7; call rax
      0x48, 0x8b, 0x7c, 0x24, uint8_t(K == OtherSlot ? 16 : 8),
      0xbe, 0, 2, 0, 0, 0xe8, 6, 0, 0, 0, // mov esi,512; call observer
      0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0xc3
    };
    // clang-format on
    const auto Observe = B.size() - 1;
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(B));
    I.Symbols.front().Name = "dispatch";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Size = Observe;
    I.addSymbol(K == OtherObserver ? "other" : "__local_bh_enable_ip",
                Entry + Observe, 1, true)
        .Origin = NameOrigin::Stated;
    if (K == NamedEntry)
      I.addSymbol("separate", Entry + 15, 0, false).Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0dispatch\0record";
    // clang-format off
    const uint32_t Types[] = {
      0, 0x02000000, 0, // 1 void *
      0, 0x0d000001, 1, 0, 1, // 2 method
      0, 0x02000000, 2, // 3 method *
      10, 0x04000001, 24, 0, 3, 128, // 4 record
      0, 0x02000000, 4, // 5 record *
      0, 0x0d000001, 1, 0, 5, 1, 0x0c000001, 6
    };
    // clang-format on
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      unsigned Found = 0;
      for (const auto &CI : F.CallInfos) {
        if (!CI.IsIndirect)
          continue;
        ++Found;
        const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
        ASSERT_EQ(bool(Op.IntegerCallSignature), K == Match) << C.str();
        if (K == Match)
          EXPECT_EQ(CI.Args.size(), 1u);
      }
      EXPECT_EQ(Found, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, IndexedMapCheckNeedsABoundedSlotAndANamedMethod) {
  enum Case {
    Match,
    Moved,
    OtherMember,
    Short,
    OtherIndex,
    OtherTable,
    NoMask
  };
  for (auto K :
       {Match, Moved, OtherMember, Short, OtherIndex, OtherTable, NoMask}) {
    SCOPED_TRACE(K);
    constexpr va_t Table = Entry + 0x2000;
    const uint8_t Field = K == Moved ? 8 : 0;
    // The comparison is on the zero-extended copy of the index. Mask
    // that same index, then load a pointer and its mutable method.
    const uint8_t MaskOp = K == NoMask ? 0x09 : 0x21;
    const uint8_t MaskDst = K == OtherIndex ? 0xd1 : 0xd0;
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x8b,   7,                // mov eax,[rdi]
                    0x89,   0xc2,             // mov edx,eax
                    0x48,   0x83,    0xfa, 4, // cmp rdx,4
                    0x48,   0x19,    0xd2,    // sbb rdx,rdx
                    MaskOp, MaskDst,          // and eax,edx
                    0x48,   0x8b,    4,    0xc5,  0,
                    0,      0,       0,              // mov rax,[table+rax*8]
                    0x48,   0x8b,    0x40, Field,    // mov rax,[rax+field]
                    0xbe,   7,       0,    0,     0, // mov esi,7 (scratch)
                    0xff,   0xd0,                    // call rax
                    0xc3});                          // ret
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 17,
                                     Table);
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.LoadsAtLinkAddress = true;
    I.Symbols.front().Name = "map_create";
    Segment Data;
    Data.VA = Table;
    Data.Flags = SegmentFlags::Readable;
    Data.Size = Data.FileSz = 4 * 8;
    Data.Data.resize(Data.Size);
    I.Segments.push_back(std::move(Data));
    I.addSymbol(K == OtherTable ? "other_types" : "bpf_map_types", Table,
                (K == Short ? 3 : 4) * 8, false)
        .Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0bpf_map_ops\0map_alloc_check\0other\0int\0";
    const uint32_t Types[] = {
        35, 0x01000000,         4,  32, // 1 int
        0,  0x02000000,         0,      // 2 void *
        0,  0x0d000001,         1,  0,
        2,                         // 3 int(void *)
        0,  0x02000000,         3, // 4 function pointer
        1,  0x04000001,         16, K == OtherMember ? 29u : 13u,
        4,  unsigned(Field) * 8 // 5 bpf_map_ops
    };
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      const bool Bound = K == Match || K == Moved;
      ASSERT_EQ(bool(Op.IntegerCallSignature), Bound) << C.str();
      if (Bound) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_EQ(Op.IntegerCallSignature->Parameters.front().Register,
                  x86reg::RDI);
        EXPECT_EQ(Op.Output.Size, 8u); // full physical RAX
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, ProtocolDispatchNeedsABoundedIndexOnEveryPath) {
  enum Case { Match, Moved, WideArm, Scale, Short, Other, WrongMember };
  for (Case K : {Match, Moved, WideArm, Scale, Short, Other, WrongMember}) {
    SCOPED_TRACE(K);
    constexpr va_t Table = Entry + 0x2000;
    const uint8_t Field = K == Moved ? 8 : 0;
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x0f, 0xb6,
                    0x0f, // movzx ecx,byte [rdi]
                    0x85, 0xf6,
                    0x74, 4, // test esi,esi; jz lookup
                    0x0f, uint8_t(K == WideArm ? 0xb7 : 0xb6),
                    0x4f, 1,
                    0x48, 0x8b,
                    4,    uint8_t(K == Scale ? 0x8d : 0xcd),
                    0,    0,
                    0,    0, // mov rax,[table+rcx*8]
                    0x48, 0x8b,
                    0x40, Field, // mutable method
                    0xba, 7,
                    0,    0,
                    0,    0xff,
                    0xd0, 0xc3}); // scratch edx; call rax; ret
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 15,
                                     Table);
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "inet_gso_segment";
    Segment Data;
    Data.VA = Table;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = Data.FileSz = 256 * 8;
    Data.Data.resize(Data.Size);
    I.Segments.push_back(std::move(Data));
    I.addSymbol(K == Other ? "other" : "inet_offloads", Table,
                (K == Short ? 255 : 256) * 8, false)
        .Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0inet_add_offload\0net_offload\0gso_segment";
    const uint32_t Types[] = {
        0,  0x02000000, 0, // 1 void *
        0,  0x0d000002, 1,  0,  1, 0,
        1,                 // 2 method
        0,  0x02000000, 2, // 3 method *
        18, 0x04000001, 16, 30, 3, K == WrongMember ? 64u : unsigned(Field) * 8,
        0,  0x02000000, 4, // 5 net_offload *
        0,  0x0d000002, 0,  0,  5, 0,
        1, // 6 registrar
        1,  0x0c000001, 6};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      const bool Bound = K == Match || K == Moved;
      ASSERT_EQ(bool(Op.IntegerCallSignature), Bound) << C.str();
      if (Bound) {
        EXPECT_EQ(CI.Args.size(), 2u);
        EXPECT_EQ(Op.Output.Size, 8u);
        EXPECT_FALSE(C.contains("no recovered"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, ForwardedParavirtSlotKeepsTheOutputPointer) {
  constexpr va_t Slot = Entry + 0x2000;
  enum Case { Full, Extend, Sibling, Clobber, WrongSite, WrongABI, NotReturn };
  for (Case K :
       {Full, Extend, Sibling, Clobber, WrongSite, WrongABI, NotReturn}) {
    SCOPED_TRACE(K);
    // Caller: pass a selector and the address of an independent result.
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0x48, 0x89, 0xfe, 0xbf, 7, 0, 0, 0, 0xe8, 3, 0, 0, 0, 0xc3});
    auto &Text = I.Segments.front();
    Text.Data.resize(16);
    if (K == Sibling)
      Text.Data[8] = 0xe9; // Same register contract on a tail jump.
    if (K != Full)
      Text.Data.insert(Text.Data.end(),
                       {0x89, uint8_t(K == Clobber ? 0xfe : 0xff)});
    const va_t Site = Entry + Text.Data.size();
    Text.Data.insert(Text.Data.end(), {0xff, 0x15, 0, 0, 0, 0,
                                       uint8_t(K == NotReturn ? 0xcc : 0xc3)});
    Text.Size = Text.FileSz = Text.Data.size();
    llvm::support::endian::write32le(Text.Data.data() + Site - Entry + 2,
                                     Slot - (Site + 6));
    I.addSymbol("wrapper.constprop.12", Entry + 16, Text.Size - 16, true)
        .Origin = NameOrigin::Stated;
    Segment Data;
    Data.VA = Slot;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(24);
    Data.Size = Data.FileSz = Data.Data.size();
    llvm::support::endian::write64le(Data.Data.data() + 8, Site);
    Data.Data[16] = K == WrongSite ? 1 : 0;
    Data.Data[17] = 6;
    I.Segments.push_back(std::move(Data));
    I.addSymbol("pv_ops", Slot, 8, false).Origin = NameOrigin::Stated;
    Section Record;
    Record.Name = ".parainstructions";
    Record.VA = Slot + 8;
    Record.Size = Record.FileSz = 16;
    I.Sections.push_back(Record);

    constexpr char Names[] = "\0int\0wrapper\0paravirt_patch_template";
    const uint32_t Types[] = {
        1,          0x01000000, 4,
        0x01000020,                // int
        0,          0x02000000, 1, // int *
        0,          0x0d000002, 1,
        0,          1,          0,
        2,                         // int(int, int *)
        0,          0x02000000, 3, // pointer to function
        13,         0x04000001, 8,
        0,          4,          0, // table
        0,          0x0d000001, 1,
        0,          1,                                    // int(int)
        5,          0x0c000001, K == WrongABI ? 6u : 3u}; // wrapper definition
    addCallbackBTF(I, Types, Names);
    markLinkedKernel(I);
    const auto Calls = x86LinuxCalls(I);
    ASSERT_TRUE(Calls);
    const auto ABI = Calls->paravirtWrapper(I, Entry + 16);
    ASSERT_EQ(bool(ABI), K == Full || K == Extend || K == Sibling);
    if (!ABI)
      continue;
    checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef C) {
      const MedOp *Call = nullptr;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && !Op.Dead)
            Call = &Op;
      ASSERT_NE(Call, nullptr) << C.str();
      ASSERT_TRUE(Call->IntegerCallSignature) << C.str();
      const auto &Args = Call->IntegerCallSignature->Parameters;
      ASSERT_EQ(Args.size(), 2u);
      EXPECT_EQ(Args[0].Bytes, 4u);
      EXPECT_EQ(Args[1].Bytes, 8u);
      EXPECT_EQ(Args[1].Register, x86reg::RSI);
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
    });
  }
}

TEST(X86LinuxKernelSource, PacketDeliveryUsesTheRegisteredMember) {
  // The same R8 value reaches RCX. Do not deduplicate operands by value:
  // the prototype and the receiver copy must both identify the method.
  enum Case { Match, WrongReceiver, WrongOwner, WrongMember, Overlap };
  for (Case K : {Match, WrongReceiver, WrongOwner, WrongMember, Overlap}) {
    SCOPED_TRACE(K);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x8b, 0x46, uint8_t(K == WrongMember ? 16 : 8), 0x48,
                    0x89, uint8_t(K == WrongReceiver ? 0xfa : 0xf2), 0x4c, 0x89,
                    0xc1,             // mov rcx,r8
                    0x48, 0x8b, 0x37, // mov rsi,[rdi]
                    0xff, 0xd0, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = K == WrongOwner ? "other" : "dev_queue_xmit_nit";
    constexpr char Names[] = "\0int\0dev_add_pack";
    const uint32_t Types[] = {
        1,          0x01000000, 4,
        0x01000020, // 1 int
        0,          0x0d000004, 1,
        0,          5,          0,
        5,          0,          5,
        0,          5,             // 2 callback
        0,          0x02000000, 2, // 3 pointer to callback
        0,          0x04000002, 24,
        0,          8,          64,
        0,          3,          64, // 4 packet_type
        0,          0x02000000, 4,  // 5 packet_type *
        0,          0x0d000001, 0,
        0,          5,             // 6 void(packet_type *)
        5,          0x0c000001, 6, // 7 dev_add_pack
        0,          0x04000000, K == Overlap ? 8u : 0u}; // 8 netdevice_tracker
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), K == Match) << Text.str();
      if (K == Match)
        EXPECT_EQ(CI.Args.size(), 4u);
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksTheHotplugTraceArm) {
  for (bool Multi : {false, true})
    for (bool Match : {true, false}) {
      SCOPED_TRACE(Multi);
      SCOPED_TRACE(Match);
      std::vector<uint8_t> Code = {
          0x41, 0x56, 0x49, 0x89, 0xfe, // save r14; callback
          0xba, 7,    0,    0,    0,    0x66, 0x90};
      if (Multi)
        Code.insert(Code.end(), {0x48, 0x89, 0xce}); // mov rsi,rcx
      Code.insert(Code.end(), {0x89, 0xdf, 0x41, 0xff, 0xd6, 0x41, 0x5e, 0xc3});
      const auto Done = Entry + Code.size() - 3;
      auto I = linkedSiteImage(Arch::X64, std::move(Code), "__jump_table", 16);
      I.Symbols.front().Name = "cpuhp_invoke_callback";
      I.Symbols.front().Origin = NameOrigin::Stated;
      I.addSymbol(Multi == Match ? "__tracepoint_cpuhp_multi_enter"
                                 : "__tracepoint_cpuhp_enter",
                  SiteData, 16, false)
          .Origin = NameOrigin::Stated;
      jumpRecord(I, 0, Entry + 10, Done);
      llvm::support::endian::write64le(I.Segments.back().Data.data() + 8,
                                       SiteData + 10 - (SiteTable + 8));
      constexpr char Names[] =
          "\0__traceiter_cpuhp_enter\0__traceiter_cpuhp_multi_enter";
      const uint32_t Types[] = {
          0,          0x01000000, 4, 32,                   // 1 int
          0,          0x02000000, 0,                       // 2 pointer
          0,          0x0d000001, 1, 0,  1,                // 3 single
          0,          0x0d000002, 1, 0,  1,          0, 2, // 4 multi
          0,          0x02000000, 3, 0,  0x02000000, 4,    // 5 and 6
          0,          0x0d000005, 1, 0,  2,          0, 1, 0, 1, 0, 1, 0, 5, 0,
          0x0d000006, 1,          0, 2,  0,          1, 0, 1, 0, 1, 0, 6, 0, 2,
          1,          0x0c000001, 7, 25, 0x0c000001, 8};
      addCallbackBTF(I, Types, Names);
      I.Segments.back().VA = I.Sections.back().VA = SiteTable + 0x1000;
      readX86LinuxPatchSites(I);
      checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        const auto &CI = F.CallInfos.front();
        ASSERT_TRUE(CI.IsIndirect);
        const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
        EXPECT_EQ(bool(Op.IntegerCallSignature), Match) << C.str();
        if (Match)
          EXPECT_EQ(CI.Args.size(), 1u + Multi);
        EXPECT_TRUE(C.contains("__jump_table"));
      });
    }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksTheGuardedDestinationMember) {
  // A guarded output call already has all three parameters. The fourth
  // register is unrelated scratch. Disagreeing guards and members must
  // not authorize a shorter call.
  enum Case { Match, WrongField, Clobber, WrongPredicate, WrongType };
  for (auto K : {Match, WrongField, Clobber, WrongPredicate, WrongType}) {
    SCOPED_TRACE(K);
    std::vector<uint8_t> Code = {0x49,
                                 0x8b,
                                 0x40,
                                 8, // mov rax,[r8+8]
                                 0x48,
                                 0x3d,
                                 0,
                                 0,
                                 0,
                                 0, // cmp rax,ip_output
                                 uint8_t(K == WrongPredicate ? 0x74 : 0x75),
                                 6,
                                 0xe8,
                                 0,
                                 0,
                                 0,
                                 0,
                                 0xc3}; // call ip_output; ret
    if (K == Clobber)
      Code.insert(Code.end(), {0x31, 0xc0});
    Code.insert(Code.end(), {0xff, 0xd0, 0xc3});
    const auto Target = Code.size();
    llvm::support::endian::write32le(Code.data() + 6, Entry + Target);
    llvm::support::endian::write32le(Code.data() + 13, Target - 17);
    Code.push_back(0xc3);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Target;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("ip_output", Entry + Target, 1, true).Origin =
        NameOrigin::Stated;
    constexpr char Names[] = "\0dst_entry\0output\0input\0ip_output";
    const uint32_t Types[] = {0,          0x01000000,
                              4,          32, // 1 int
                              0,          0x02000000,
                              0, // 2 void *
                              0,          0x0d000003,
                              1,          0,
                              2,          0,
                              2,          0,
                              2, // 3 int(void *,void *,void *)
                              0,          0x02000000,
                              3, // 4 pointer to callback
                              1,          0x04000001,
                              16,         K == WrongField ? 18u : 11u,
                              4,          64,
                              0,          0x0d000001,
                              1,          0,
                              2,          24,
                              0x0c000001, K == WrongType ? 6u : 3u};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      const auto Site = llvm::find_if(
          F.CallInfos, [](const auto &CI) { return CI.IsIndirect; });
      ASSERT_NE(Site, F.CallInfos.end()) << C.str();
      const auto &Op = F.Blocks[Site->BlockId].Ops[Site->OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), K == Match) << C.str();
      if (K == Match)
        EXPECT_EQ(Site->Args.size(), 3u);
    });
    if (K != Match)
      continue;

    // Only the indirect arm depends on the comparison. An extra root
    // on the direct arm is disjoint, but one inside the comparison or
    // at the dispatch itself invalidates the proof.
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OnlyFunctionEntries.insert(I.Entry);
    auto Result = Pipeline().run(I, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.LowFuncs.size(), 1u);
    auto &Low = Result.LowFuncs.front();
    auto Calls = x86LinuxCalls(I);
    ASSERT_TRUE(Calls && Calls->Callbacks);
    const auto Block = llvm::find_if(Low.Blocks, [](const LowBlock &B) {
      return B.StartAddr == Entry + 18;
    });
    ASSERT_NE(Block, Low.Blocks.end());
    ASSERT_FALSE(Block->Ops.empty());
    ASSERT_EQ(Block->Ops.front().Opcode, NdOp::INDIR_CALL);
    for (auto *Roots :
         {&Low.ModuleAnalysisRoots, &Low.OrdinaryModuleAnalysisRoots})
      for (va_t Offset : {12u, 4u, 18u}) {
        SCOPED_TRACE(Offset);
        Roots->insert(Entry + Offset);
        size_t Work = limits::ir::kConstantRegisterCallOperations;
        X86LinuxCalls::UnchangedGPRs Passes;
        auto ABI = Calls->callback(I, Low, *Block, 0,
                                   Block->Ops.front().Inputs[0], Work, Passes);
        EXPECT_EQ(ABI.has_value(), Offset == 12);
        Roots->erase(Entry + Offset);
      }
  }
}

TEST(X86LinuxKernelSource, LinkedBTFDisambiguatesTraceIteratorCallbacks) {
  // Duplicate file-local seq_operations names do not establish a receiver.
  for (bool Trace : {false, true}) {
    SCOPED_TRACE(Trace);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x8b, 0x47, 8, // rax = iter->trace
                    0x48, 0x8b, 0x40, 16, 0xff, 0xd0, 0xe8, 1, 0, 0, 0, 0xc3,
                    0xc3, 0xc3});
    I.Symbols.front().Size = 16;
    I.Symbols.front().Name = "s_start";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol(Trace ? "tracing_iter_reset" : "other", Entry + 16, 1, true)
        .Origin = NameOrigin::Stated;
    I.addSymbol("s_start", Entry + 17, 1, true).Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0trace_iterator\0trace\0close";
    const uint32_t Types[] = {
        1, 0x04000001, 16, 16, 2, 64,  0,          0x02000000, 3,
        0, 0x04000001, 24, 22, 4, 128, 0,          0x02000000, 5,
        0, 0x0d000001, 0,  0,  6, 0,   0x02000000, 1};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Trace) << C.str();
      if (Trace) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_FALSE(Op.Output.Size);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksTheSelectedSchedulingClass) {
  // Both arms must select a declared scheduling class of the recorded
  // size. A matching function pointer offset in unrelated data is not
  // enough. A store of the class pointer is not a fourth argument.
  for (unsigned Kind : {0u, 1u, 2u}) {
    SCOPED_TRACE(Kind);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x85, 0xff, 0x74, 9,    0x48, 0xc7, 0xc2, 0,   0,
                    0,    0,    0xeb, 7,    0x48, 0xc7, 0xc2, 0,   0,
                    0,    0,    0x48, 0x89, 0x56, 0x18, // save class
                    0x48, 0x8b, 0x0a,                   // rcx = [rdx]
                    0xba, 7,    0,    0,    0,    0xff, 0xd1, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "rt_mutex_setprio";
    Segment Classes;
    Classes.VA = Entry + 0x400;
    Classes.Flags = SegmentFlags::Readable;
    Classes.Size = Classes.FileSz = 32;
    Classes.Data.resize(Classes.Size);
    auto *Data = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Data + 7, Classes.VA);
    llvm::support::endian::write32le(Data + 16, Classes.VA + 16);
    I.addSymbol("fair_sched_class", Classes.VA, 16, false).Origin =
        NameOrigin::Stated;
    I.addSymbol(Kind == 1 ? "unrelated" : "rt_sched_class", Classes.VA + 16,
                Kind == 2 ? 8 : 16, false)
        .Origin = NameOrigin::Stated;
    I.Segments.push_back(std::move(Classes));
    constexpr char Names[] = "\0sched_class\0enqueue_task\0int";
    const uint32_t Types[] = {
        1, 0x04000001, 16, 13, 2,          0, // sched_class
        0, 0x02000000, 3,  0,  0x0d000003, 0, 0,         4, 0, 4, 0, 5,
        0, 0x02000000, 0,  26, 0x01000000, 4, 0x01000020};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Kind == 0) << C.str();
      if (!Kind) {
        ASSERT_EQ(CI.Args.size(), 3u);
        EXPECT_EQ(CI.Args[2].ConstVal, 7u);
        EXPECT_FALSE(Op.Output.Size);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFSeparatesDMAResultScratchFromTheReceiver) {
  for (bool Adjacent : {false, true}) {
    SCOPED_TRACE(Adjacent);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48,
                    0x83,
                    0xec,
                    0x38,
                    0x48,
                    0x8b,
                    0x07,
                    0x48,
                    0x89,
                    0x44,
                    0x24,
                    16,
                    0x48,
                    0x89,
                    0x7c,
                    0x24,
                    uint8_t(Adjacent ? 24 : 32),
                    0x48,
                    0x8b,
                    0x44,
                    0x24,
                    16, // method
                    0x48,
                    0xc7,
                    0x44,
                    0x24,
                    40,
                    0,
                    0,
                    0,
                    0, // default result
                    0x48,
                    0x85,
                    0xc0,
                    0x74,
                    19,
                    0x48,
                    0x8d,
                    0x54,
                    0x24,
                    40,
                    0x48,
                    0x8b,
                    0x7c,
                    0x24,
                    uint8_t(Adjacent ? 24 : 32),
                    0x48,
                    0x85,
                    0xf6,
                    0x48,
                    0x0f,
                    0x44,
                    0xf2, // cmovz rsi,rdx
                    0xff,
                    0xd0,
                    0x48,
                    0x83,
                    0xc4,
                    0x38,
                    0xc3});
    I.Symbols.front().Name = "vchan_complete";
    I.Symbols.front().Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0dmaengine_desc_callback\0callback_result";
    const uint32_t Types[] = {1,          0x04000001, 24, 25,         2, 64, 0,
                              0x02000000, 3,          0,  0x0d000002, 0, 0,  4,
                              0,          4,          0,  0x02000000, 0};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Adjacent) << C.str();
      if (Adjacent) {
        EXPECT_EQ(CI.Args.size(), 2u);
        EXPECT_FALSE(Op.Output.Size);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksBothArmsOfALocalMethodSelect) {
  for (bool Agree : {false, true}) {
    SCOPED_TRACE(Agree);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x8b, 0x47, 8,                   // rax = [rdi+8]
                    0x48, 0xc7, 0xc2, 0,    0,    0,    0, // default
                    0x48, 0x8b, 0x40, 16,   0x48, 0x85, 0xc0, 0x48,
                    0x0f, 0x44, 0xc2, 0xff, 0xd0, 0xc3, 0xc3});
    llvm::support::endian::write32le(I.Segments.front().Data.data() + 7,
                                     Entry + 24);
    I.Symbols.front().Size = 24;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "alloc_fs_context";
    I.addSymbol("fallback", Entry + 24, 1, true).Origin = NameOrigin::Stated;
    constexpr char Names[] =
        "\0fs_context\0ops\0init_fs_context\0fallback\0int";
    const uint32_t Types[] = {
        1,          0x04000001, 16,         12,         2,
        64,         0,          0x02000000, 3,          0,
        0x04000001, 24,         16,         4,          128,
        0,          0x02000000, 5,          0,          0x0d000001,
        7,          0,          6,          0,          0x02000000,
        1,          41,         0x01000000, 4,          0x01000020,
        0,          0x0d000002, 7,          0,          6,
        0,          7,          32,         0x0c000001, Agree ? 5u : 8u};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Agree) << C.str();
      if (Agree)
        EXPECT_EQ(CI.Args.size(), 1u);
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFKeepsTheSavedMethodAcrossRCUEntry) {
  // Get the method through an incoming record, spill, enter RCU,
  // reload. An unknown observer or a partial overlap breaks the proof.
  for (unsigned Kind : {0u, 1u, 2u, 3u, 4u}) {
    SCOPED_TRACE(Kind);
    std::vector<uint8_t> Code{
        0x48, 0x83, 0xec, 0x18, 0x48, 0x8b, 0x47,
        0x18, 0x48, 0x89, 0x44, 0x24, 8}; // [rsp+8] = [rdi+24]
    if (Kind == 2)
      Code.insert(Code.end(), {0xc6, 0x44, 0x24, 9, 0});
    // The label either starts the epilogue or enters after the spill.
    if (Kind == 3 || Kind == 4)
      Code.insert(Code.end(),
                  {0x4c, 0x8d, 5, uint8_t(Kind == 3 ? 17 : 0), 0, 0, 0});
    Code.insert(Code.end(), {0xe8, 17,   0,    0,    0, // observer
                             0x48, 0x8b, 0x44, 0x24, 8, // reload
                             0xbf, 7,    0,    0,    0,    0xff, 0xd0,
                             0x48, 0x83, 0xc4, 0x18, 0xc3, 0xc3});
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    const auto Stub = --I.Symbols.front().Size;
    I.Symbols.front().Name = "reader";
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol(Kind == 1 ? "unknown" : "__rcu_read_lock", Entry + Stub, 1,
                true)
        .Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0reader\0record\0func\0int";
    const uint32_t Types[] = {
        20, 0x01000000, 4, 0x01000020,    // int
        0,  0x0d000001, 1, 0,          1, // int(int)
        0,  0x02000000, 2, 8,          0x04000001, 32, 15,
        3,  192,        0, 0x02000000, 4,          0,  0x0d000001,
        1,  0,          5, 1,          0x0c000001, 6};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 2u) << C.str();
      const auto &CI = F.CallInfos.back();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Kind == 0 || Kind == 3)
          << C.str();
      if (!Kind || Kind == 3) {
        ASSERT_EQ(CI.Args.size(), 1u);
        EXPECT_EQ(CI.Args[0].ConstVal, 7u);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFRequiresTheWalkContextOnEveryPath) {
  // The outer loop spills walk->ops. A later scratch spill at call-SP
  // is not a fifth argument. The last register must forward the walk.
  for (bool Forward : {false, true}) {
    SCOPED_TRACE(Forward);
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0x48, 0x83, 0xec,
               0x18, 0x4c, 0x8b,
               0x12, // r10 = [rdx]
               0x4c, 0x89, 0x54,
               0x24, 8,    0x4c,
               0x8b, 0x54, 0x24,
               8,    0x4d, 0x85,
               0xd2, 0x74, 20,
               0x49, 0x8b, 0x02, // rax = [r10]
               0x48, 0x85, 0xc0,
               0x74, 12,   0x4c,
               0x89, 0x04, 0x24,                           // [rsp] = r8
               0x48, 0x89, uint8_t(Forward ? 0xd1 : 0xf1), // rcx = rdx or rsi
               0x48, 0x89, 0xf2,                           // rdx = rsi
               0xff, 0xd0, 0x48,
               0x83, 0xc4, 0x18,
               0xc3});
    I.Symbols.front().Name = "walk_pgd_range";
    I.Symbols.front().Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0walk_pgd_range\0mm_walk\0ops\0pgd_entry\0int";
    const uint32_t Types[] = {
        38, 0x01000000, 4,          0x01000020, 16,         0x04000001,
        8,  24,         3,          0,          0,          0x02000000,
        4,  0,          0x04000001, 8,          28,         5,
        0,  0,          0x02000000, 6,          0,          0x0d000004,
        1,  0,          7,          0,          7,          0,
        7,  0,          7,          0,          0x02000000, 2,
        0,  0x0d000003, 1,          0,          7,          0,
        7,  0,          7,          1,          0x0c000001, 8};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Forward) << C.str();
      if (Forward)
        EXPECT_EQ(CI.Args.size(), 4u);
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksTheSecondArgumentReceiver) {
  // pipe_buf_release(pipe, buf) takes its method from buf, not pipe.
  // Clearing buf->ops after the load does not change the loaded target.
  for (bool Same : {true, false}) {
    SCOPED_TRACE(Same);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x8b, 0x36, // mov rsi,[rsi]
                    0x48, 0x8b, 0x46,
                    8, // mov rax,[rsi+8]
                    0x31, 0xc9, 0x48,
                    0x89, 0x4e, 8, // clear the saved field
                    0x48, 0x8b, 0x40,
                    16, // mov rax,[rax+16]
                    0x48, 0x89, uint8_t(Same ? 0xf6 : 0xfe),
                    0xff, 0xd0, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "iov_iter_advance";
    constexpr char Names[] = "\0pipe_buffer\0ops\0release";
    const uint32_t Types[] = {1, 0x04000001, 16, 13, 2,          64, // 1 buffer
                              0, 0x02000000, 3,                      // 2 ops *
                              0, 0x04000001, 24, 17, 4,          128, // 3 ops
                              0, 0x02000000, 5, // 4 method pointer
                              0, 0x0d000002, 0,  0,  6,          0,
                              7, // 5 void(void *, buffer *)
                              0, 0x02000000, 0,  0,  0x02000000, 1};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      EXPECT_EQ(bool(F.Blocks[CI.BlockId].Ops[CI.OpIdx].IntegerCallSignature),
                Same)
          << C.str();
      if (Same) {
        EXPECT_EQ(CI.Args.size(), 2u);
        EXPECT_FALSE(C.contains("no recovered")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, I386DentryVisitReloadsItsContextUnderLock) {
  for (unsigned K : {0u, 1u, 2u, 3u, 4u}) {
    SCOPED_TRACE(K);
    std::vector<uint8_t> Code = {0x55,
                                 0x89,
                                 0xe5,
                                 0x83,
                                 0xec,
                                 16, // push ebp; mov ebp,esp; sub esp,16
                                 0x89,
                                 0x55,
                                 0xfc,
                                 0x89,
                                 0x4d,
                                 0xf8,
                                 0x89,
                                 0x45,
                                 0xf4, // save data, visitor and parent
                                 0x85,
                                 0xc0,
                                 0x74,
                                 0x10, // test eax,eax; jz leave
                                 0xe8,
                                 13,
                                 0,
                                 0,
                                 0, // lock
                                 0x8b,
                                 0x45,
                                 0xfc, // mov eax,[ebp-4]
                                 0x8b,
                                 0x4d,
                                 uint8_t(K == 2 ? 0xfc : 0xf8),
                                 0x8b,
                                 uint8_t(K == 3 ? 0x5d : 0x55),
                                 0xf4, // edx or ebx
                                 0xff,
                                 0xd1,
                                 0xc9,
                                 0xc3}; // call ecx; leave; ret
    const auto Size = Code.size();
    Code.insert(Code.end(), {0xff, 0, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, Code);
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = K == 1 ? "other" : "d_walk";
    I.Symbols.front().Size = Size;
    I.addSymbol(K == 4 ? "other_lock" : "_raw_spin_lock", Entry + Size, 3, true)
        .Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      const auto It = llvm::find_if(
          F.CallInfos, [](const MedCallInfo &CI) { return CI.IsIndirect; });
      ASSERT_NE(It, F.CallInfos.end()) << Text.str();
      const auto &Op = F.Blocks[It->BlockId].Ops[It->OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), K == 0) << Text.str();
      if (!K) {
        EXPECT_EQ(It->Args.size(), 2u);
        EXPECT_EQ(Op.Output.Size, 4u);
        EXPECT_FALSE(Text.contains("no recovered"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFRequiresANamedUnambiguousUnionMethod) {
  enum Case { Match, OtherArm, WrongName, NamedArm, ShortArm, WrongReceiver };
  for (Case K :
       {Match, OtherArm, WrongName, NamedArm, ShortArm, WrongReceiver}) {
    SCOPED_TRACE(K);
    // A single load crosses an anonymous union and its anonymous struct.
    // The receiver, field name and byte range must all match.
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48, 0x89, 0xfa, // mov rdx,rdi
                    0x48, 0x8b, 0x42,
                    0x10,             // mov rax,[rdx+16]
                    0x48, 0x85, 0xc0, // test rax,rax
                    0x74, 0x0a,       // jz ret
                    0x48, 0x89, uint8_t(K == WrongReceiver ? 0xf7 : 0xd7),
                    0xbe, 3,    0,
                    0,    0, // unrelated scratch value
                    0xff, 0xd0, 0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = "ip_rcv_core";
    constexpr char Names[] = "\0sk_buff\0destructor\0other";
    const uint32_t Types[] = {1,
                              0x04000001,
                              24,
                              0,
                              2,
                              64, // 1 sk_buff
                              0,
                              0x05000002,
                              16,
                              K == NamedArm ? 20u : 0u,
                              3,
                              0,
                              K == OtherArm ? 0u : 20u,
                              3,
                              0, // 2 anonymous union
                              0,
                              0x04000001,
                              K == ShortArm ? 12u : 16u,
                              K == WrongName ? 20u : 9u,
                              4,
                              64, // 3 embedded record
                              0,
                              0x02000000,
                              5, // 4 pointer
                              0,
                              0x0d000001,
                              0,
                              0,
                              6, // 5 void(sk_buff *)
                              0,
                              0x02000000,
                              1}; // 6 sk_buff *
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      ASSERT_EQ(bool(Op.IntegerCallSignature), K == Match) << Text.str();
      if (K == Match) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_EQ(Op.Output.Size, 0u);
        EXPECT_FALSE(Text.contains("no recovered"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFLooksThroughLocalReceiver) {
  // A locally loaded vma is not an incoming parameter. Follow the two
  // pointer loads and require the *same* vma to be passed as the receiver.
  enum Case {
    Match,
    Moved,
    WrongBase,
    WrongOwner,
    WrongMember,
    Clobber,
    Disagree
  };
  for (Case K :
       {Match, Moved, WrongBase, WrongOwner, WrongMember, Clobber, Disagree}) {
    SCOPED_TRACE(K);
    const uint8_t Offset = K == Moved ? 16 : 8;
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x48,
                    0x8b,
                    0x17, // mov rdx,[rdi]
                    0x48,
                    0x8b,
                    0x42,
                    8, // mov rax,[rdx+8]
                    0x48,
                    0x8b,
                    0x40,
                    Offset, // mov rax,[rax+offset]
                    0x48,
                    0x85,
                    0xc0,
                    0x74,
                    0x0c, // test rax,rax; jz ret
                    uint8_t(K == Clobber ? 0xb2 : 0xb1),
                    1, // dl or cl
                    0x48,
                    0x89,
                    uint8_t(K == WrongBase ? 0xf7 : 0xd7),
                    0xbe,
                    3,
                    0,
                    0,
                    0, // scratch esi
                    0xff,
                    0xd0,
                    0xc3});
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.Symbols.front().Name = K == WrongOwner ? "other" : "perf_event_mmap";
    constexpr char Names[] = "\0vm_area_struct\0vm_ops\0name\0other";
    const uint32_t Types[] = {1,
                              0x04000001,
                              16,
                              16,
                              2,
                              64, // 1 vma
                              0,
                              0x02000000,
                              3, // 2 ops *
                              0,
                              0x04000001,
                              24,
                              K == WrongMember ? 28u : 23u,
                              4,
                              K == Disagree ? 128u
                                            : unsigned(Offset) * 8, // 3 ops
                              0,
                              0x02000000,
                              5, // 4 callback pointer
                              0,
                              0x0d000001,
                              7,
                              0,
                              6, // 5 void *(vma *)
                              0,
                              0x02000000,
                              1, // 6 vma *
                              0,
                              0x02000000,
                              0}; // 7 void *
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      ASSERT_TRUE(CI.IsIndirect);
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      const bool Bound = K == Match || K == Moved;
      ASSERT_EQ(bool(Op.IntegerCallSignature), Bound) << Text.str();
      if (Bound) {
        EXPECT_EQ(CI.Args.size(), 1u);
        EXPECT_EQ(Op.Output.Size, 8u);
        EXPECT_FALSE(Text.contains("no recovered"));
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksEverySelectedFunctionAddress) {
  // Two constants reach the same indirect call through distinct arms.
  // An unrelated RSI write is not evidence for a second parameter.
  for (bool Agree : {false, true}) {
    SCOPED_TRACE(Agree);
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0x85, 0xff, 0x74, 9,    0x48, 0xc7, 0xc0, 0,   0, 0,    0,
                    0xeb, 7,    0x48, 0xc7, 0xc0, 0,    0,    0,   0, 0xbe, 3,
                    0,    0,    0,    0xff, 0xd0, 0xc3, 0xc3, 0xc3});
    auto *Data = I.Segments.front().Data.data();
    llvm::support::endian::write32le(Data + 7, Entry + 28);
    llvm::support::endian::write32le(Data + 16, Entry + 29);
    I.Symbols.front().Size = 28;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("first", Entry + 28, 1, true).Origin = NameOrigin::Stated;
    I.addSymbol("other", Entry + 29, 1, true).Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0int\0first\0other";
    const uint32_t Types[] = {1, 0x01000000, 4,          0x01000020,
                              0, 0x0d000001, 0,          0,
                              1, 0,          0x0d000001, 1,
                              0, 1,          5,          0x0c000001,
                              2, 11,         0x0c000001, Agree ? 2u : 3u};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_TRUE(CI.IsIndirect);
      ASSERT_EQ(bool(Op.IntegerCallSignature), Agree) << Text.str();
      if (Agree) {
        ASSERT_EQ(CI.Args.size(), 1u);
        ASSERT_TRUE(CI.SourceCalleeType);
        EXPECT_EQ(CI.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFTracksMethodsOfReturnedRecords) {
  for (bool Full : {false, true}) {
    SCOPED_TRACE(Full);
    // The result, not the caller's own first argument, owns this table.
    // A write to AL between the call and the load invalidates that proof.
    auto I = image(Arch::X64, BinaryFormat::ELF,
                   {0xe8,
                    19,
                    0,
                    0,
                    0,
                    uint8_t(Full ? 0x66 : 0xb0),
                    uint8_t(Full ? 0x90 : 1),
                    0x48,
                    0x8b,
                    0x40,
                    8,
                    0xbf,
                    17,
                    0,
                    0,
                    0,
                    0xbe,
                    7,
                    0,
                    0,
                    0,
                    0xff,
                    0xd0,
                    0xc3,
                    0x48,
                    0x89,
                    0xf8,
                    0xc3});
    I.Symbols.front().Size = 24;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("lookup", Entry + 24, 4, true).Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0int\0ops\0fn\0lookup";
    const uint32_t Types[] = {
        1, 0x01000000, 4,          0x01000020, 0, 0x0d000001, 1,          0,
        1, 0,          0x02000000, 2,          5, 0x04000001, 16,         9,
        3, 64,         0,          0x02000000, 4, 0,          0x0d000001, 5,
        0, 5,          12,         0x0c000001, 6};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 2u);
      const auto &CI = F.CallInfos.back();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_TRUE(CI.IsIndirect);
      ASSERT_EQ(bool(Op.IntegerCallSignature), Full) << Text.str();
      if (Full) {
        ASSERT_EQ(CI.Args.size(), 1u);
        EXPECT_EQ(CI.Args[0].ConstVal, 17u);
      }
    });
  }
}

TEST(X86LinuxKernelSource, LinkedBTFChecksGuardedSelfDispatch) {
  // The handler lives in the first field of the receiver. Compare it with
  // a linked implementation before calling the other implementations. A
  // scratch ECX is not part of that prototype.
  enum Case { Match, OtherSlot, Alias, OtherPrototype, DifferentPredicate };
  for (Case K : {Match, OtherSlot, Alias, OtherPrototype, DifferentPredicate}) {
    SCOPED_TRACE(K);
    const uint8_t Branch = K == DifferentPredicate ? 0x72 : 0x74;
    const uint8_t Store = K == Alias ? 20 : 8;
    const uint8_t Reload = K == OtherSlot ? 16 : 24;
    std::vector<uint8_t> Bytes = {
        0x48,   0x83, 0xec, 32,                       // sub rsp,32
        0x48,   0x89, 0x7c, 0x24, 24,                 // save receiver
        0x48,   0x8b, 0x44, 0x24, 24,                 // reload into rax
        0x48,   0x85, 0xc0, 0x74, 35,                 // test rax,rax; jz done
        0x48,   0x8b, 0,                              // mov rax,[rax]
        0x48,   0x3d, 0,    0,    0,      0,          // cmp rax,handler
        Branch, 24,                                   // je done
        0x48,   0x89, 0x7c, 0x24, Store,              // spill
        0x48,   0x8b, 0x74, 0x24, Reload,             // reload rsi
        0xba,   1,    0,    0,    0,      0x31, 0xff, // edx=1; edi=0
        0xb9,   7,    0,    0,    0,      0xff, 0xd0, // ecx=7; call rax
        0x48,   0x83, 0xc4, 32,   0xc3};              // add rsp,32; ret
    const auto Handler = Entry + Bytes.size();
    llvm::support::endian::write32le(Bytes.data() + 24, Handler);
    Bytes.push_back(0xc3);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Bytes));
    I.Symbols.front().Size = Handler - Entry;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("handler", Handler, 1, true).Origin = NameOrigin::Stated;
    constexpr char Names[] = "\0int\0handler";
    const uint32_t Types[] = {
        1, 0x01000000, 4, 0x01000020,                // 1 int
        0, 0x0d000003, 0, 0,          1, 0, 5, 0, 1, // 2 void(int,node *,int)
        0, 0x02000000, 2,                            // 3 pointer to callback
        0, 0x04000001, 8, 0,          3, 0,          // 4 node
        0, 0x02000000, 4,                            // 5 node *
        0, 0x0d000003, 0, 0,          1, 0, 5, 0, K == OtherPrototype ? 5u : 1u,
        5, 0x0c000001, 6};
    addCallbackBTF(I, Types, Names);
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef Text) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &CI = F.CallInfos.front();
      const auto &Op = F.Blocks[CI.BlockId].Ops[CI.OpIdx];
      EXPECT_TRUE(CI.IsIndirect);
      ASSERT_EQ(bool(Op.IntegerCallSignature), K == Match) << Text.str();
      if (K == Match) {
        ASSERT_EQ(CI.Args.size(), 3u);
        ASSERT_TRUE(CI.SourceCalleeType);
        EXPECT_EQ(CI.SourceCalleeType->RetType->Kind, NdTypeKind::Void);
        EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
      }
    });
  }
}

static BinaryImage linkedBTFConsumer(bool Empty) {
  // A second argument register is initialized but is not a parameter.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0xbf, 7, 0, 0, 0, 0xbe, 11, 0, 0, 0, 0xe8, 1, 0, 0, 0, 0xc3,
                  0x89, 0xf8, 0xc3});
  I.Symbols.front().Size = 16;
  auto S = Symbol::makeFunc(Entry + 16, 3);
  S.Origin = NameOrigin::Stated;
  S.Name = "consume";
  I.Symbols.push_back(S);

  Segment Data;
  Data.VA = Entry + 0x1000;
  Data.Flags = SegmentFlags::Readable;
  // A legacy producer can label even global definitions FUNC_STATIC.
  for (uint32_t Word :
       {0x1eb9fu, 24u, 0u, 48u, 48u, 13u, 1u, 0x01000000u, 4u, 0x01000020u, 0u,
        0x0d000001u, 1u, 0u, 1u, 5u, 0x0c000000u, 2u})
    for (unsigned Shift = 0; Shift != 32; Shift += 8)
      Data.Data.push_back(static_cast<uint8_t>(Word >> Shift));
  for (char C : "\0int\0consume")
    Data.Data.push_back(C);
  Data.Size = Data.FileSz = Data.Data.size();
  Section BTF;
  BTF.Name = ".BTF";
  BTF.VA = Data.VA;
  BTF.Size = BTF.FileSz = Data.Size;
  I.Segments.push_back(std::move(Data));
  I.Sections.push_back(BTF);
  if (!Empty)
    return I;
  // A zero-arity placeholder for an assembly routine must not erase
  // an input that its code reads. Shorten FUNC_PROTO by one parameter.
  auto &Table = I.Segments.back();
  Table.Data[12] = Table.Data[16] = 40;
  Table.Data[44] = 0;
  Table.Data.erase(Table.Data.begin() + 52, Table.Data.begin() + 60);
  Table.Size = Table.FileSz = Table.Data.size();
  I.Sections.back().Size = I.Sections.back().FileSz = Table.Size;
  return I;
}

TEST(X86LinuxKernelSource, LinkedBTFIdentifiesTheRegisterParameter) {
  auto I = linkedBTFConsumer(false);
  auto Placeholder = linkedBTFConsumer(true);
  checkKernelProjection(Placeholder,
                        [](const MedFunc &F, llvm::StringRef Text) {
                          if (!F.CallInfos.empty()) {
                            ASSERT_EQ(F.CallInfos.size(), 1u);
                            const auto &Call = F.CallInfos.front();
                            EXPECT_FALSE(Call.Args.empty());
                          }
                          EXPECT_TRUE(Text.contains("consume(7")) << Text.str();
                        });
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    if (!F.CallInfos.empty()) {
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      EXPECT_EQ(Call.Args.size(), 1u);
      const auto &Op = F.Blocks[Call.BlockId].Ops[Call.OpIdx];
      ASSERT_TRUE(Op.IntegerCallSignature);
      ASSERT_EQ(Op.IntegerCallSignature->Parameters.size(), 1u);
      EXPECT_EQ(Op.IntegerCallSignature->Parameters.front().Bytes, 4u);
    }
    EXPECT_TRUE(Text.contains("consume(7)")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, LinkedBTFRequiresExplicitEmptyCPrototype) {
  // A matching C subprogram with an explicit (void) parameter list
  // distinguishes a real nullary prototype from the assembly placeholder.
  // Omitted debug signatures, a formal, an ellipsis and a different
  // function extent are not evidence of zero arguments.
  enum class Shape { Empty, Split, Untyped, Formal, Varargs, Short };
  for (auto Kind : {Shape::Empty, Shape::Split, Shape::Untyped, Shape::Formal,
                    Shape::Varargs, Shape::Short}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    auto Linked = linkedBTFConsumer(true);
    // xor eax,eax; ret
    auto &Code = Linked.Segments.front().Data;
    Code[16] = 0x31;
    Code[17] = 0xc0;
    auto Add = [&](const char *Name, std::vector<uint8_t> Bytes) {
      Section S;
      S.Name = Name;
      S.FileOff = Linked.Raw.size();
      S.FileSz = S.Size = Bytes.size();
      Linked.Raw.insert(Linked.Raw.end(), Bytes.begin(), Bytes.end());
      Linked.Sections.push_back(std::move(S));
    };
    // DWARF 4, C unit, consume at Entry+16. A child DIE (when
    // present) is either DW_TAG_formal_parameter or unspecified_parameters.
    const bool Child = Kind == Shape::Formal || Kind == Shape::Varargs;
    const bool Empty = Kind == Shape::Empty || Kind == Shape::Split;
    std::vector<uint8_t> Abbrev = {1, 0x11, 1,    0x13,           5, 0,
                                   0, 2,    0x2e, uint8_t(Child), 3, 8};
    if (Kind == Shape::Split)
      Abbrev.insert(Abbrev.end(), {0x55, 0x17}); // ranges, sec_offset
    else
      Abbrev.insert(Abbrev.end(), {0x11, 1, 0x12, 6});
    if (Kind != Shape::Untyped)
      Abbrev.insert(Abbrev.end(), {0x27, 0x19});
    Abbrev.insert(Abbrev.end(),
                  {0x49, 0x13, 0, 0, 3, 0x24, 0, 0xb, 0xb, 0x3e, 0xb, 0, 0, 4,
                   uint8_t(Kind == Shape::Formal ? 5 : 0x18), 0, 0, 0, 0});
    Add(".debug_abbrev", std::move(Abbrev));
    std::vector<uint8_t> Info = {0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 8, 1, 2, 0, 2};
    for (char C : "consume")
      Info.push_back(C);
    if (Kind == Shape::Split) {
      // The cold part precedes the entry in memory, not in the range list.
      std::vector<uint8_t> Ranges(48);
      llvm::support::endian::write64le(Ranges.data(), Entry + 16);
      llvm::support::endian::write64le(Ranges.data() + 8, Entry + 19);
      llvm::support::endian::write64le(Ranges.data() + 16, Entry - 8);
      llvm::support::endian::write64le(Ranges.data() + 24, Entry - 5);
      Add(".debug_ranges", std::move(Ranges));
      Info.insert(Info.end(), {0, 0, 0, 0});
    } else {
      Info.insert(Info.end(), {0x10, 0x10, 0, 0, 0, 0, 0, 0,
                               uint8_t(Kind == Shape::Short ? 2 : 3), 0, 0, 0});
    }
    Info.insert(Info.end(), {uint8_t(Info.size() + 4 + 2 * Child), 0, 0, 0});
    if (Child)
      Info.insert(Info.end(), {4, 0});
    Info.insert(Info.end(), {3, 4, 5, 0});
    Info[0] = uint8_t(Info.size() - 4);
    Add(".debug_info", std::move(Info));
    std::vector<uint8_t> Aranges(48);
    Aranges[0] = 44;
    Aranges[4] = 2;
    Aranges[10] = 8;
    Aranges[16] = Aranges[17] = 0x10;
    Aranges[24] = 3;
    Add(".debug_aranges", std::move(Aranges));
    checkKernelProjection(Linked, [&](const MedFunc &F, llvm::StringRef Text) {
      if (Empty)
        EXPECT_TRUE(Text.contains("consume()")) << Text.str();
      if (F.CallInfos.empty())
        return; // HighC has moved the call into its statement tree.
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Call = F.CallInfos.front();
      const auto &Op = F.Blocks[Call.BlockId].Ops[Call.OpIdx];
      EXPECT_EQ(bool(Op.IntegerCallSignature), Empty);
      if (Empty)
        EXPECT_TRUE(Call.Args.empty());
    });
  }
}

TEST(X86LinuxKernelSource, ProbeBeforeOverwrittenReservationIsNotAParameter) {
  // call probe; push ecx; mov dword ptr [esp],17; pop eax; ret; probe: ret
  auto I = image(Arch::X86, BinaryFormat::ELF,
                 {0xe8, 10, 0, 0, 0, 0x51, 0xc7, 0x04, 0x24, 17, 0, 0, 0, 0x58,
                  0xc3, 0xc3});
  I.Symbols.front().Size = 15;
  I.Symbols.push_back(Symbol::makeFunc(Entry + 15, 1));
  I.Symbols.back().Name = "probe";
  checkKernelProjection(I, [](const MedFunc &F, llvm::StringRef Text) {
    EXPECT_TRUE(F.Params.empty());
    EXPECT_TRUE(Text.contains("probe")) << Text.str();
    EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
  });
}

TEST(X86LinuxKernelSource, KernelLogKeepsOnlyProvenFormatOperands) {
  // A variadic callee can spill registers the format does not consume.
  // mov edi,fmt; mov esi,7; mov edx,11; call log; ret
  auto I =
      image(Arch::X64, BinaryFormat::ELF,
            {0xbf, 0, 0x20, 0, 0, 0xbe, 7, 0,    0,    0,    0xba, 11,   0,
             0,    0, 0xe8, 1, 0, 0,    0, 0xc3, 0x01, 0xd6, 0x01, 0xf7, 0xc3});
  I.Symbols.front().Size = 21;
  auto S = Symbol::makeFunc(Entry + 21, 5);
  S.Origin = NameOrigin::Stated;
  S.Name = "__warn_printk";
  I.Symbols.push_back(S);
  RelocationEntry Rel;
  Rel.Address = Entry + 16;
  Rel.Type = llvm::ELF::R_X86_64_PLT32;
  Rel.SymbolName = S.Name;
  Rel.ELF.emplace();
  auto &Target = Rel.ELF->Symbol.emplace();
  Target.SectionIndex = 1;
  Target.Type = llvm::ELF::STT_FUNC;
  Target.Value = S.Addr;
  Target.Name = S.Name;
  I.Relocations.push_back(Rel);
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data = {'%', 'u', 0};
  Data.Size = Data.FileSz = Data.Data.size();
  Section Sec;
  Sec.Name = ".rodata";
  Sec.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Sec.VA = Data.VA;
  Sec.Size = Sec.FileSz = Data.Size;
  I.Segments.push_back(std::move(Data));
  I.Sections.push_back(Sec);
  auto LinkerBound = [&](const char *Name, va_t Address) {
    Symbol Bound;
    Bound.Name = Name;
    Bound.Addr = Address;
    I.Symbols.push_back(Bound);
  };
  LinkerBound("__start_rodata", Sec.VA);
  LinkerBound("__end_ro_after_init", Sec.VA + Sec.Size);
  LinkerBound("__end_rodata", Sec.VA + Sec.Size);
  for (bool MutableTerminator : {false, true}) {
    auto Trial = I;
    Symbol Bound;
    Bound.Name = "__start_ro_after_init";
    Bound.Addr = Sec.VA + Sec.Size - MutableTerminator;
    Trial.Symbols.push_back(Bound);
    checkKernelProjection(Trial, [=](const MedFunc &F, llvm::StringRef Text) {
      if (!F.CallInfos.empty()) {
        ASSERT_EQ(F.CallInfos.size(), 1u);
        EXPECT_EQ(F.CallInfos.front().Args.size(), MutableTerminator ? 3u : 2u);
        EXPECT_EQ(F.CallInfos.front().VarArgFixedCount, 1);
      }
      EXPECT_TRUE(Text.contains("__warn_printk")) << Text.str();
      EXPECT_FALSE(Text.contains("__builtin_trap")) << Text.str();
    });
  }
}

TEST(X86LinuxKernelSource, Code32RegisterStateReachesLongMode) {
  // Both control-register moves are dword operations. REP uses ESI/EDI
  // and ECX; after the selector reload the first register move is 64-bit.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0xfc, 0x89, 0xde, 0xbf, 0x20, 0,    0,    0,    0xb9,
                  4,    0,    0,    0,    0xf3, 0xa5, 0x0f, 0x20, 0xe0,
                  0x83, 0xc8, 0x20, 0x0f, 0x22, 0xe0, 0xea, 31,   0,
                  2,    0,    8,    0,    0x48, 0x89, 0xf8, 0xc3});
  markLinkedKernel(I);
  Section Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Flags = I.Segments[0].Flags;
  Text.Size = Text.FileSz = I.Segments[0].Size;
  I.Sections.insert(I.Sections.begin(), Text);
  I.ELFMetadata->XenPhysical32Entry =
      ELFImageMetadata::XenEntry{Entry, 0x20000};
  for (bool NoOpt : {false, true}) {
    std::string H, L;
    sourceRoutes(I, NoOpt, Entry + 24, "ljmp", &H, &L);
    for (const auto *C : {&H, &L}) {
      EXPECT_NE(C->find("cr4"), std::string::npos) << *C;
      EXPECT_NE(C->find("movsl"), std::string::npos) << *C;
    }
  }
}

TEST(X86LinuxKernelSource, PhysicalBootJumpRequiresTheMappedElfEntry) {
  // Code32 copies the PVH start-info from EBX, sets a boot stack and
  // reloads CS. Long mode supplies the boot parameters in RSI and jumps
  // through RAX. The physical and virtual text bases are distinct.
  for (bool Mismatch : {false, true}) {
    auto I =
        image(Arch::X64, BinaryFormat::ELF,
              {0xfc, 0x89, 0xde, 0xbf, 0x20, 0,    4,    0,    0xb9, 4,    0,
               0,    0,    0xf3, 0xa5, 0xbc, 0,    0x80, 4,    0,    0xea, 27,
               0,    2,    0,    8,    0,    0x48, 0xc7, 0xc6, 0x80, 0,    4,
               0,    0x48, 0xc7, 0xc0, 0,    0,    2,    0,    0xff, 0xe0});
    Section Text;
    Text.Name = ".text";
    Text.VA = Entry;
    Text.Flags = I.Segments[0].Flags;
    Text.Size = Text.FileSz = I.Segments[0].Size;
    I.Sections.push_back(Text);
    I.Entry = 0x20000 + Mismatch;
    I.ELFMetadata.emplace().XenPhysical32Entry =
        ELFImageMetadata::XenEntry{Entry, 0x20000};
    checkKernelProjection(I, [=](const MedFunc &F, llvm::StringRef C) {
      ASSERT_EQ(F.Blocks.size(), 2u);
      EXPECT_EQ(F.Blocks.back().Ops.back().Opcode, NdOp::INDIR_BR);
      EXPECT_TRUE(C.contains("mov{l %%ebx,")) << C.str();
      EXPECT_TRUE(C.contains("ljmp"));
      EXPECT_TRUE(C.contains("movsl"));
      EXPECT_EQ(C.contains("indirect targets not proved"), Mismatch) << C.str();
      EXPECT_EQ(C.contains("jmp {*%0|%0}"), !Mismatch);
      if (!Mismatch) {
        EXPECT_TRUE(C.contains("\"S\"((uint64_t)0x40080)"));
        EXPECT_TRUE(C.contains("\"a\"((uint64_t)0x20000)"));
        EXPECT_TRUE(C.contains("__builtin_unreachable()"));
        EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      }
    });
  }
}

TEST(X86LinuxKernelSource, EntryProbePreservesSecondRegparmSlot) {
  // GCC may omit all reads of the first slot. The profiling call still
  // executes, but its target is a plain ret, not a producer of EDX.
  for (bool NoOpt : {false, true}) {
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0xe8, 4, 0, 0, 0, 0x8d, 0x42, 3, 0xc3, 0xc3});
    markLinkedKernel(I);
    I.Symbols.front().Size = 9;
    auto Probe = Symbol::makeFunc(Entry + 9, 1);
    Probe.Name = "entry_probe";
    I.Symbols.push_back(std::move(Probe));
    std::string HighC, LLVMC;
    sourceRoutes(I, NoOpt, Entry, {}, &HighC, &LLVMC);
    EXPECT_NE(HighC.find("entry_probe();"), std::string::npos) << HighC;
    EXPECT_NE(LLVMC.find("sub_" + llvm::utohexstr(Entry + 9) + "();"),
              std::string::npos)
        << LLVMC;
    for (const auto *C : {&HighC, &LLVMC}) {
      EXPECT_EQ(C->find("__builtin_trap"), std::string::npos) << *C;
      EXPECT_NE(C->find("arg1"), std::string::npos) << *C;
    }
  }
}

TEST(X86LinuxKernelSource, EntryProbeBeforeFrameSaveIsNotASpillOverwrite) {
  // call probe; push ebp; mov ebp,esp; lea eax,[edx+3]; leave; ret; probe: ret
  auto I = image(
      Arch::X86, BinaryFormat::ELF,
      {0xe8, 8, 0, 0, 0, 0x55, 0x89, 0xe5, 0x8d, 0x42, 3, 0xc9, 0xc3, 0xc3});
  markLinkedKernel(I);
  I.Symbols.front().Size = 13;
  auto Probe = Symbol::makeFunc(Entry + 13, 1);
  Probe.Name = "entry_probe";
  I.Symbols.push_back(std::move(Probe));
  for (bool NoOpt : {false, true}) {
    std::string HighC, LLVMC;
    sourceRoutes(I, NoOpt, Entry, {}, &HighC, &LLVMC);
    EXPECT_EQ(LLVMC.find("var_m4"), std::string::npos) << LLVMC;
    EXPECT_NE(HighC.find("entry_probe();"), std::string::npos) << HighC;
    EXPECT_NE(LLVMC.find("sub_" + llvm::utohexstr(Entry + 13) + "();"),
              std::string::npos)
        << LLVMC;
    for (const auto *C : {&HighC, &LLVMC}) {
      EXPECT_EQ(C->find("__builtin_trap"), std::string::npos) << *C;
      EXPECT_NE(C->find("arg1"), std::string::npos) << *C;
    }
  }
}

TEST(X86LinuxKernelSource, BootWritableDataInExecutableLoadRetainsBothPaths) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    // mov eax,[data]; test eax,eax; je done; serialize; done: ret
    auto Bytes = A == Arch::X86
                     ? std::vector<uint8_t>{0xa1, 0, 0x20, 0, 0}
                     : std::vector<uint8_t>{0x8b, 5, 0xfa, 0xf, 0, 0};
    auto Fence = Entry + Bytes.size() + 4;
    Bytes.insert(Bytes.end(), {0x85, 0xc0, 0x74, 3, 0x0f, 1, 0xe8, 0xc3});
    auto I = image(A, BinaryFormat::ELF, std::move(Bytes));
    I.LoadsAtLinkAddress = true;
    auto &Load = I.Segments.front();
    Load.Data.resize(0x1010);
    Load.Size = Load.FileSz = Load.Data.size();
    Section Data;
    Data.Name = ".rodata";
    Data.VA = 0x2000;
    Data.Size = Data.FileSz = 16;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    I.Sections.push_back(Data);
    EXPECT_TRUE(I.readOnlyAfterRelocations(Data.VA, 4));
    markLinkedKernel(I);
    EXPECT_FALSE(I.readOnlyAfterRelocations(Data.VA, 4));
    EXPECT_FALSE(I.readOnlyAfterRelocations(Data.VA - 1, 2));
    EXPECT_TRUE(I.readOnlyAfterRelocations(Data.VA - 4, 4));
    for (bool NoOpt : {false, true}) {
      std::string HighC, LLVMC;
      sourceRoutes(I, NoOpt, Fence, "serialize", &HighC, &LLVMC);
      EXPECT_NE(HighC.find("neverd.image:"), std::string::npos) << HighC;
      EXPECT_EQ(LLVMC.find("static const uint8_t"), std::string::npos) << LLVMC;
      for (const auto *C : {&HighC, &LLVMC}) {
        EXPECT_EQ(C->find("__builtin_trap"), std::string::npos) << *C;
        EXPECT_NE(C->find("if ("), std::string::npos) << *C;
      }
    }
  }
}

TEST(X86LinuxKernelSource, ZeroBasedPerCpuOffsetsDoNotNameFlatFields) {
  // The incoming pointer carries a struct with a buffer, its size
  // and an adjacent pointer. The size is also a real per-CPU offset.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0xc7, 0x87, 8, 0x10, 0, 0, 0, 0x10, 0, 0, 0x48, 0x8d,
                  0x87, 0, 0x10, 0, 0, 0xc3});
  I.Base = I.Entry = I.Segments.front().VA = I.Symbols.front().Addr = SiteTable;
  I.LoadsAtLinkAddress = true;
  Segment Area;
  Area.VA = 0;
  Area.Size = Area.FileSz = 0x1100;
  Area.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Area.Data.resize(Area.Size);
  Section Template;
  Template.Name = ".data..percpu";
  Template.VA = Area.VA;
  Template.Size = Template.FileSz = Area.Size;
  Template.Flags = Area.Flags;
  I.Segments.insert(I.Segments.begin(), std::move(Area));
  I.Sections.push_back(Template);
  I.addSymbol("cpu_buffer", 0x1000, 64, false).Origin = NameOrigin::Stated;
  checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
    // The image declaration can still be present; neither the store
    // nor the returned address may depend on it.
    unsigned Stores = 0;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::STORE) {
          ++Stores;
          ASSERT_TRUE(Op.Inputs[1].isConst());
          EXPECT_EQ(Op.Inputs[1].ConstVal, 0x1000u);
          EXPECT_EQ(Op.Inputs[1].Provenance, ConstantAddressProvenance::Scalar);
        }
    EXPECT_EQ(Stores, 1u);
    const auto Body = C.rsplit("virtualization_test(").second;
    ASSERT_FALSE(Body.empty()) << C.str();
    EXPECT_FALSE(Body.contains("cpu_buffer")) << C.str();
    EXPECT_FALSE(Body.contains("unk_0")) << C.str();
    EXPECT_TRUE(Body.contains("0x1000") || Body.contains("4096")) << C.str();
    EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, PerCpuRelocationDoesNotRebaseAnIntegerJoin) {
  // One mask coincides with a relocation elsewhere in the image. Neither
  // immediate at this join carries an address relocation of its own.
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x85, 0xff, 0x74, 7, 0xb8, 0, 0x24, 0,    0, 0xeb,
                  5,    0xb8, 0,    2, 0,    0, 0x48, 0x89, 6, 0xc3});
  I.Base = I.Entry = I.Segments.front().VA = I.Symbols.front().Addr = 0x8000;
  I.LoadsAtLinkAddress = true;
  Segment Area;
  Area.VA = 0;
  Area.Size = Area.FileSz = 0x3000;
  Area.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Area.Data.resize(Area.Size);
  Section Template;
  Template.Name = ".data..percpu";
  Template.VA = Area.VA;
  Template.Size = Template.FileSz = Area.Size;
  Template.Flags = Area.Flags;
  I.Segments.insert(I.Segments.begin(), std::move(Area));
  I.Sections.push_back(Template);
  I.WritableRelocDataAddrs.insert(0x2400);
  I.RelocDataAddrs.insert(0x2400);
  checkKernelProjection(I, [&](const MedFunc &, llvm::StringRef C) {
    const auto Body = C.rsplit("virtualization_test(").second;
    ASSERT_FALSE(Body.empty()) << C.str();
    EXPECT_FALSE(Body.contains("unk_0")) << C.str();
    EXPECT_TRUE(Body.contains("0x2400") || Body.contains("9216")) << C.str();
    EXPECT_TRUE(Body.contains("0x200") || Body.contains("512")) << C.str();
    EXPECT_FALSE(Body.contains("__builtin_trap")) << C.str();
  });
}

TEST(X86LinuxKernelSource, HighDataDoesNotShareAnArrayWithPerCpuStorage) {
  constexpr va_t Data = 0xffffffff94200000;
  auto I = image(Arch::X64, BinaryFormat::ELF,
                 {0x48, 0x8b, 0x04, 0xfd, 0x48, 0, 0x20, 0x94, 0xc3});
  I.LoadsAtLinkAddress = true;
  Segment PerCpu;
  PerCpu.VA = 0;
  PerCpu.Size = PerCpu.FileSz = 0x100;
  PerCpu.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  PerCpu.Data.resize(PerCpu.Size);
  I.Segments.insert(I.Segments.begin(), std::move(PerCpu));
  Segment High;
  High.VA = Data;
  High.Size = High.FileSz = 0x400;
  High.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  High.Data.resize(High.Size);
  I.Segments.push_back(std::move(High));
  Section Table;
  Table.Name = ".rodata";
  Table.VA = Data;
  Table.Size = Table.FileSz = 0x400;
  Table.Flags = SegmentFlags::Readable;
  I.Sections.push_back(Table);
  for (bool NoOpt : {false, true}) {
    std::string HighC, LLVMC, IR;
    sourceRoutes(I, NoOpt, Entry, "", &HighC, &LLVMC, {}, {}, &IR, nullptr, 0,
                 nullptr, true);
    EXPECT_NE(IR.find("[1024 x i8]"), std::string::npos) << IR;
    EXPECT_NE(LLVMC.find("[1024]"), std::string::npos) << LLVMC;
    for (const auto *C : {&HighC, &LLVMC}) {
      EXPECT_EQ(C->find("1844674407"), std::string::npos) << *C;
      EXPECT_EQ(C->find("__builtin_trap"), std::string::npos) << *C;
    }
  }
}

TEST(X86LinuxKernelSource, SourceUnitsKeepLinkedStorageInBothEmissionPlans) {
  for (unsigned Count : {1u, 8u}) {
    // Load from a per-CPU template selected by the incoming index.
    const std::vector<uint8_t> Body = {0x8b, 0x04, 0x85, 0x10,
                                       0,    0x60, 0xc2, 0xc3};
    auto I = image(Arch::X86, BinaryFormat::ELF, Body);
    markLinkedKernel(I);
    I.Base = I.Entry = I.Segments.front().VA = I.Symbols.front().Addr =
        0xc1200000;
    I.LoadsAtLinkAddress = true;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.SourceProjection = O.LiftMode = true;
    O.OnlyFunctionEntries.insert(I.Entry);
    auto &Code = I.Segments.front();
    for (unsigned N = 1; N < Count; ++N) {
      const va_t Start = Code.VA + Code.Data.size();
      I.Symbols.push_back(Symbol::makeFunc(Start, Body.size()));
      O.OnlyFunctionEntries.insert(Start);
      Code.Data.insert(Code.Data.end(), Body.begin(), Body.end());
    }
    Code.Size = Code.FileSz = Code.Data.size();
    Segment Template;
    Template.VA = 0xc2600000;
    Template.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Template.Size = Template.FileSz = 256;
    Template.Data.resize(Template.Size);
    I.Segments.push_back(std::move(Template));
    for (bool NoOpt : {false, true}) {
      llvm::LLVMContext Context;
      O.NoOpt = NoOpt;
      auto R = Pipeline().run(I, Context, O);
      ASSERT_TRUE(R.Success) << R.Error;
      ASSERT_NE(R.LlvmModule, nullptr);
      EXPECT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
      EXPECT_EQ(llvm::count_if(
                    *R.LlvmModule,
                    [](const llvm::Function &F) { return !F.isDeclaration(); }),
                Count);
      EXPECT_TRUE(llvm::any_of(R.LlvmModule->globals(), [](const auto &G) {
        return G.isDeclaration() && G.getName().ends_with(".image");
      }));
    }
  }
}

TEST(X86LinuxKernelSource, ZeroBasedIndexedStorageDoesNotRebindNull) {
  for (auto A : {Arch::X86, Arch::X64}) {
    auto I = image(A, BinaryFormat::ELF, {0xc3, 0xc3, 0xc3, 0xc3});
    markLinkedKernel(I);
    I.LoadsAtLinkAddress = true;
    Segment Data;
    Data.VA = 0;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(128);
    Data.Size = Data.FileSz = Data.Data.size();
    Section S;
    S.Name = ".data..percpu";
    S.VA = Data.VA;
    S.Size = S.FileSz = Data.Size;
    S.Flags = Data.Flags;
    I.Segments.insert(I.Segments.begin(), std::move(Data));
    I.Sections.push_back(S);
    auto Ty = NdType::makeInt(I.getPointerSize(), false);
    const auto Make = [&](unsigned Offset, const char *Name, ExprPtr Value) {
      HighFunc F;
      F.Entry = Entry + Offset;
      F.Name = Name;
      F.ReturnType = Ty;
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = std::move(Value);
      F.Body.push_back(std::move(Return));
      return F;
    };
    MedVar Index;
    Index.Kind = MedVar::Param;
    Index.Id = 0;
    Index.Size = I.getPointerSize();
    auto Address = [&](va_t VA) {
      return HighExpr::makeConst(VA, Index.Size,
                                 ConstantAddressProvenance::DataAddress);
    };
    // Only the indexed access makes the entire section a shared backing.
    // The numeric zero and the address of the first byte remain distinct.
    auto Table = Make(
        2, "value_at",
        HighExpr::makeLoad(HighExpr::makeBinop(NdOp::INT_ADD, Address(16),
                                               HighExpr::makeVar(Index, Ty)),
                           Ty));
    Table.Params.push_back({"arg0", Ty});
    CEmitterOptions Options;
    Options.TheArch = A;
    Options.Format = I.Format;
    Options.Image = &I;
    Options.WholeProgram = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    auto Null = Make(
        0, "no_value",
        HighExpr::makeConst(0, Index.Size, ConstantAddressProvenance::Unknown));
    auto Base = Make(1, "backing", Address(0));
    // A return PHI can have a full-width, unowned integer on an edge.
    // It shares its bits with the explicit address above, not its owner.
    auto Size = Make(3, "record_size",
                     HighExpr::makeConst(16, Index.Size,
                                         ConstantAddressProvenance::Unknown));
    ASSERT_TRUE(HighCEmitter().emit({Null, Base, Table, Size}, OS, Options))
        << Text;
    EXPECT_NE(Text.find("return 0x10;"), std::string::npos) << Text;
    EXPECT_NE(Text.find("return 0;"), std::string::npos) << Text;
    EXPECT_EQ(llvm::StringRef(Text).count("&g_0_bytes[0]"), 1u) << Text;
    EXPECT_NE(Text.find("&g_0_bytes[16]"), std::string::npos) << Text;
  }
}

TEST(X86LinuxKernelSource, LargeUnsizedDataLabelUsesItsMappedAddress) {
  for (auto A : {Arch::X86, Arch::X64}) {
    auto I = image(A, BinaryFormat::ELF, {0xc3});
    markLinkedKernel(I);
    Segment Data;
    Data.VA = SiteData;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = limits::kMaxSingleGlobalEmbedLen + 1;
    I.Segments.push_back(std::move(Data));
    I.addSymbol("table_begin", SiteData, 0, false).Origin = NameOrigin::Stated;
    HighFunc F;
    F.Entry = Entry;
    F.Name = "table_address";
    F.ReturnType = NdType::makeInt(I.getPointerSize(), false);
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeConst(SiteData, I.getPointerSize(),
                                        ConstantAddressProvenance::DataAddress);
    F.Body.push_back(std::move(Return));
    CEmitterOptions Options;
    Options.TheArch = I.Arch;
    Options.Format = I.Format;
    Options.Image = &I;
    // Only the bytes through the last nonzero byte count against the
    // initializer limit. Keep the mapped extent fixed in all three cases.
    auto &Table = I.Segments.back();
    const std::string Declaration =
        "table_begin[" + std::to_string(Table.Size) + "]";
    for (bool WithPrefix : {false, true}) {
      if (WithPrefix) {
        Table.Data = {'Z'};
        Table.FileSz = Table.Data.size();
      }
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
      EXPECT_NE(Text.find(Declaration + (WithPrefix ? " = \"Z\";" : ";")),
                std::string::npos)
          << Text;
      EXPECT_NE(Text.find("&table_begin[0]"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("original image, unknown extent"), std::string::npos);
    }
    Table.Data.resize(Table.Size);
    Table.Data.back() = 0xA5;
    Table.FileSz = Table.Data.size();
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_THROW(HighCEmitter().emit({F}, OS, Options), std::invalid_argument);
    Text.clear();
    I.X86LinuxSites = std::make_shared<X86LinuxPatchSites>();
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    EXPECT_NE(Text.find("original image, unknown extent"), std::string::npos)
        << Text;
    EXPECT_NE(Text.find("0x2100"), std::string::npos) << Text;
  }
}

TEST(X86LinuxKernelSource, InteriorStringInWordDeclarationKeepsItsAddress) {
  auto I = image(Arch::X86, BinaryFormat::ELF, {0xc3, 0xc3});
  markLinkedKernel(I);
  auto Callee = Symbol::makeFunc(Entry + 1, 1);
  Callee.Name = "strsep";
  I.Symbols.push_back(Callee);
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data = {'i', 'n', 'p', 'u', 't', 0, 0};
  Data.Size = Data.FileSz = Data.Data.size();
  I.Segments.push_back(Data);
  HighFunc F;
  F.Entry = Entry;
  F.Name = "test_word_call";
  F.ReturnType = NdType::makeInt(4, true);
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeCall(
      Callee.Name, Callee.Addr,
      {HighExpr::makeConst(11, 4), HighExpr::makeConst(Data.VA + 5, 4)});
  F.Body.push_back(std::move(Return));
  CEmitterOptions Options;
  Options.TheArch = I.Arch;
  Options.Format = I.Format;
  Options.Image = &I;
  Options.WholeProgram = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options)) << Text;
  EXPECT_NE(Text.find("(uintptr_t)(\"input\" + 5)"), std::string::npos) << Text;
}

TEST(X86LinuxKernelSource, ConfigAccessKeepsThirdRegparmInputBeforeFrameSetup) {
  for (const auto &[Name, Width] : {std::pair{"pci_write_config_byte", 1u},
                                    std::pair{"pci_write_config_word", 2u},
                                    std::pair{"pci_write_config_dword", 4u},
                                    std::pair{"pci_read_config_byte", 4u},
                                    std::pair{"pci_read_config_word", 4u},
                                    std::pair{"pci_read_config_dword", 4u}}) {
    SCOPED_TRACE(Name);
    // The device is incoming EAX. ECX is set before EBP is established,
    // not a local saved for the following call.
    auto I = image(Arch::X86, BinaryFormat::ELF,
                   {0x55, 0xb9, 7, 0, 0, 0, 0xba, 0x14, 0,    0,    0,   0x89,
                    0xe5, 0xe8, 2, 0, 0, 0, 0x5d, 0xc3, 0x31, 0xc0, 0xc3});
    I.Symbols.front().Size = 20;
    I.addSymbol(Name, Entry + 20, 3, true).Origin = NameOrigin::Stated;
    checkKernelProjection(I, [&](const MedFunc &F, llvm::StringRef C) {
      EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
      unsigned Calls = 0;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL) {
            ++Calls;
            ASSERT_TRUE(Op.IntegerCallSignature) << C.str();
            const auto &P = Op.IntegerCallSignature->Parameters;
            ASSERT_EQ(P.size(), 3u);
            EXPECT_EQ(P[2].Register, x86reg::RCX);
            EXPECT_EQ(P[2].Bytes, Width);
            EXPECT_EQ(Op.NumInputs, 4u) << C.str();
          }
      EXPECT_EQ(Calls, 1u);
    });
  }
}

TEST(X86LinuxKernelSource, UnselectedLocalCallKeepsAllThreeRegparmWords) {
  // This routine has the name of a library function, not its stack ABI.
  auto I =
      image(Arch::X86, BinaryFormat::ELF,
            {0xb8, 11,   0, 0, 0, 0xba, 22,   0,    0,    0,    0xb9, 33,  0, 0,
             0,    0xe8, 1, 0, 0, 0,    0xc3, 0x01, 0xd0, 0x01, 0xc8, 0xc3});
  markLinkedKernel(I);
  I.Symbols.front().Size = 21;
  // Only the retained relocation names the omitted definition.
  RelocationEntry Rel;
  Rel.Address = Entry + 16;
  Rel.Type = llvm::ELF::R_386_PC32;
  Rel.SymbolName = "memcmp";
  Rel.ELF.emplace();
  auto &Sym = Rel.ELF->Symbol.emplace();
  Sym.SectionIndex = 1;
  Sym.Type = llvm::ELF::STT_FUNC;
  Sym.Value = Entry + 21;
  Sym.Name = Rel.SymbolName;
  I.Relocations.push_back(Rel);
  for (bool NoOpt : {false, true}) {
    llvm::LLVMContext Context;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.NoOpt = NoOpt;
    O.SourceProjection = true;
    O.OnlyFunctionEntries.insert(Entry);
    auto R = Pipeline().run(I, Context, O);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    const auto &Calls = R.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    ASSERT_EQ(Calls.front().Args.size(), 3u);
    EXPECT_TRUE(Calls.front().ArgumentsInCalleeRegisterOrder);
    std::string H, L;
    sourceRoutes(I, NoOpt, Entry + 15, {}, &H, &L);
    for (const auto *C : {&H, &L}) {
      // The libc prototype can add pointer conversions in the source writer.
      const llvm::StringRef Text(*C);
      EXPECT_TRUE(Text.contains("(0xB, 0x16, 0x21)") ||
                  Text.contains("memcmp((void *)(uintptr_t)(0xB), "
                                "(void *)(uintptr_t)(0x16), 0x21)"))
          << *C;
      EXPECT_EQ(C->find("__builtin_trap"), std::string::npos) << *C;
    }
  }
  for (bool Undefined : {true, false}) {
    auto &S = *I.Relocations.front().ELF->Symbol;
    S.SectionIndex = Undefined ? llvm::ELF::SHN_UNDEF : 1;
    S.Value = Entry + (Undefined ? 21 : 22);
    llvm::LLVMContext Context;
    PipelineOptions O;
    O.EmitDumpOutput = false;
    O.SourceProjection = true;
    O.OnlyFunctionEntries.insert(Entry);
    auto R = Pipeline().run(I, Context, O);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    const auto &Calls = R.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    EXPECT_FALSE(Calls.front().ArgumentsInCalleeRegisterOrder);
  }
}

TEST(X86LinuxKernelSource, PropagatedFirstPairWordSurvivesSharedExit) {
  // The sum observes both halves. RAX is a constant RETURN operand at
  // the branch target; the RDX write remains in its predecessor.
  for (bool Zero : {false, true}) {
    SCOPED_TRACE(Zero);
    std::vector<uint8_t> Code = {0x55, 0x48, 0x89, 0xe5};
    if (Zero)
      Code.insert(Code.end(), {0x31, 0xc0}); // xor eax,eax
    else
      Code.insert(Code.end(), {0xb8, 0x23, 0x01, 0, 0}); // mov eax,0x123
    Code.insert(Code.end(), {0x48, 0xc7, 0xc2, 0x78, 0x56, 0x34, 0x12, 0x5d,
                             0xeb, 0, 0xc3}); // pop rbp; jmp exit; ret
    const unsigned Caller = Code.size();
    Code.insert(Code.end(), {0xe8, 0, 0, 0, 0, 0x48, 0x01, 0xd0, 0xc3});
    llvm::support::endian::write32le(Code.data() + Caller + 1, 0u - Caller - 5);
    auto I = image(Arch::X64, BinaryFormat::ELF, std::move(Code));
    I.Symbols.front().Size = Caller;
    I.Symbols.front().Origin = NameOrigin::Stated;
    I.addSymbol("sum", Entry + Caller, 9, true).Origin = NameOrigin::Stated;
    checkKernelProjection(
        I,
        [&](const MedFunc &F, llvm::StringRef C) {
          ASSERT_EQ(F.MultiReturn.size(), 2u) << C.str();
          EXPECT_TRUE(C.contains("0x12345678")) << C.str();
          if (!Zero)
            EXPECT_TRUE(C.contains("0x123)") || C.contains("0x123,"))
                << C.str();
          EXPECT_FALSE(C.contains("__builtin_trap")) << C.str();
        },
        Entry + Caller);
  }
}

TEST(X86LinuxKernelSource, MixedCallersShareOneIntegerPairDeclaration) {
  for (bool WideFirst : {false, true}) {
    // A narrow caller uses EAX; its peer reads both EAX and EDX. The
    // callee is mapped but explicitly outside this source selection.
    std::vector<uint8_t> B;
    for (bool Pair : {WideFirst, !WideFirst}) {
      B.insert(B.end(), {0xe8, uint8_t(16 - B.size() - 5), 0, 0, 0});
      if (Pair)
        B.insert(B.end(), {0x01, 0xd0}); // add eax, edx
      else
        B.insert(B.end(), {0x40, 0x90}); // inc eax; nop
      B.push_back(0xc3);
    }
    B.insert(B.end(), {0xb8, 7, 0, 0, 0, 0xba, 3, 0, 0, 0, 0xc3});
    auto I = image(Arch::X86, BinaryFormat::ELF, B);
    markLinkedKernel(I);
    I.Symbols.front().Size = 8;
    I.Symbols.push_back(Symbol::makeFunc(Entry + 8, 8));
    auto Callee = Symbol::makeFunc(Entry + 16, 11);
    Callee.Name = "read_pair";
    I.Symbols.push_back(std::move(Callee));
    for (bool NoOpt : {false, true}) {
      llvm::LLVMContext Context;
      PipelineOptions O;
      O.EmitDumpOutput = false;
      O.NoOpt = NoOpt;
      O.SourceProjection = O.LiftMode = true;
      O.OnlyFunctionEntries = {Entry, Entry + 8};
      auto R = Pipeline().run(I, Context, O);
      ASSERT_TRUE(R.Success) << R.Error;
      ASSERT_TRUE(R.LlvmModule);
      EXPECT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
      const auto *Target =
          R.LlvmModule->getFunction("sub_" + llvm::utohexstr(Entry + 16));
      ASSERT_NE(Target, nullptr);
      ASSERT_TRUE(Target->isDeclaration());
      ASSERT_TRUE(Target->getReturnType()->isIntegerTy(64));
      unsigned Seen = 0, HighWords = 0;
      for (const auto *U : Target->users()) {
        const auto *Call = llvm::dyn_cast<llvm::CallInst>(U);
        ASSERT_NE(Call, nullptr);
        EXPECT_EQ(Call->getFunctionType(), Target->getFunctionType());
        ++Seen;
        for (const auto *Use : Call->users())
          if (const auto *Shift = llvm::dyn_cast<llvm::BinaryOperator>(Use);
              Shift && Shift->getOpcode() == llvm::Instruction::LShr) {
            const auto *Amount =
                llvm::dyn_cast<llvm::ConstantInt>(Shift->getOperand(1));
            ASSERT_NE(Amount, nullptr);
            EXPECT_EQ(Amount->getZExtValue(), 32u);
            ++HighWords;
          }
      }
      EXPECT_EQ(Seen, 2u);
      EXPECT_EQ(HighWords, 1u);
      CEmitterOptions Options;
      Options.TheArch = Arch::X86;
      Options.Format = BinaryFormat::ELF;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      ASSERT_TRUE(LLVMCEmitter().emit(*R.LlvmModule, OS, Options)) << Text;
      EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
    }
  }
}

TEST(X86LinuxKernelSource, LLVMQueryJoinRetainsBothOrderedEffects) {
  for (bool Mixed : {false, true}) {
    llvm::LLVMContext C;
    llvm::Module M("query-join", C);
    M.setDataLayout("e-p:32:32");
    llvm::IRBuilder<> B(C);
    auto *Word = B.getInt32Ty();
    auto *F =
        llvm::Function::Create(llvm::FunctionType::get(Word, {Word}, false),
                               llvm::GlobalValue::ExternalLinkage, "query", M);
    auto *EntryBlock = llvm::BasicBlock::Create(C, "entry", F);
    auto *Left = llvm::BasicBlock::Create(C, "left", F);
    auto *Join = llvm::BasicBlock::Create(C, "join", F);
    auto *Right = llvm::BasicBlock::Create(C, "right", F);
    auto *Result = llvm::StructType::get(C, {Word, Word, Word, Word});
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(Result, {Word, Word}, false), "cpuid",
        "={eax},={ebx},={ecx},={edx},{eax},{ecx},~{memory}", true);
    B.SetInsertPoint(EntryBlock);
    B.CreateCondBr(B.CreateIsNull(F->getArg(0)), Left, Right);
    B.SetInsertPoint(Left);
    auto *A = B.CreateCall(Asm, {B.getInt32(7), B.getInt32(0)});
    B.CreateBr(Join);
    B.SetInsertPoint(Right);
    llvm::Value *D = llvm::Constant::getNullValue(Result);
    if (!Mixed)
      D = B.CreateCall(Asm, {B.getInt32(7), B.getInt32(1)});
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    auto *Merged = B.CreatePHI(Result, 2);
    Merged->addIncoming(A, Left);
    Merged->addIncoming(D, Right);
    B.CreateRet(B.CreateExtractValue(Merged, 2));
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X86;
    Options.Format = BinaryFormat::ELF;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    if (Mixed) {
      EXPECT_THROW(LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
      continue;
    }
    ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options)) << Text;
    EXPECT_EQ(llvm::StringRef(Text).count("volatile(\"cpuid\""), 2u) << Text;
    EXPECT_EQ(llvm::StringRef(Text).count("__builtin_memcpy("), 2u) << Text;
    EXPECT_NE(Text.find("[2]"), std::string::npos) << Text;
  }
}

TEST(X86LinuxKernelSource, MaterializesRegisterPairBeforeSelectingOneWord) {
  llvm::LLVMContext C;
  llvm::Module M("i386-pair", C);
  M.setDataLayout("e-p:32:32");
  llvm::IRBuilder<> B(C);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "low_word", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
  auto *Pair = llvm::StructType::get(B.getInt32Ty(), B.getInt32Ty());
  auto *Call = B.CreateCall(llvm::FunctionType::get(Pair, false), F->getArg(0),
                            {}, "pair");
  B.CreateRet(B.CreateExtractValue(Call, 0));
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::X86;
  Options.Format = BinaryFormat::ELF;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options)) << Text;
  EXPECT_EQ(llvm::StringRef(Text).count("__builtin_bit_cast("), 1u) << Text;
  const auto Cast = Text.find(" = __builtin_bit_cast(");
  ASSERT_NE(Cast, std::string::npos) << Text;
  const auto Field = Text.find(".field_0", Cast);
  ASSERT_NE(Field, std::string::npos) << Text;
  EXPECT_LT(Text.find(';', Cast), Field) << Text;
}

TEST(X86LinuxKernelSource, FrozenRegisterAfterGuestResultJoin) {
  // An optimizer can sink a register extract past a PHI and freeze the low
  // word before a quotient/remainder pair. Both producers must be checked.
  for (bool PoisonInput : {false, true}) {
    llvm::LLVMContext C;
    llvm::Module M("exchange-join", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "exchange", M);
    auto *Start = llvm::BasicBlock::Create(C, "entry", F);
    auto *Left = llvm::BasicBlock::Create(C, "left", F);
    auto *Right = llvm::BasicBlock::Create(C, "right", F);
    auto *Join = llvm::BasicBlock::Create(C, "join", F);
    B.SetInsertPoint(Start);
    B.CreateCondBr(B.CreateIsNull(F->getArg(0)), Left, Right);
    std::vector<llvm::Type *> Parts(8, B.getInt64Ty());
    auto *Result = llvm::StructType::get(C, Parts);
    auto *Signature = llvm::FunctionType::get(Result, Parts, false);
    B.SetInsertPoint(Join);
    auto *Merged = B.CreatePHI(Result, 2);
    for (auto *Block : {Left, Right}) {
      const auto Plan =
          x86SystemStateAsm(Block == Left ? Intrinsic::X86GuestVmcall
                                          : Intrinsic::X86GuestVmmcall,
                            Arch::X64, 64, NdMemoryAddressSpace::Default);
      ASSERT_TRUE(Plan);
      auto *Asm =
          llvm::InlineAsm::get(Signature, Plan->Text, Plan->Constraints, true);
      std::vector<llvm::Value *> Args(8, F->getArg(0));
      if (Block == Right && PoisonInput)
        Args.back() = llvm::PoisonValue::get(B.getInt64Ty());
      B.SetInsertPoint(Block);
      Merged->addIncoming(B.CreateCall(Asm, Args), Block);
      B.CreateBr(Join);
    }
    B.SetInsertPoint(Join);
    auto *Low = B.CreateTrunc(B.CreateExtractValue(Merged, 2), B.getInt32Ty());
    auto *Frozen = B.CreateFreeze(Low, "chosen");
    B.CreateRet(B.CreateUDiv(Frozen, B.getInt32(250)));
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    if (PoisonInput) {
      EXPECT_THROW(LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
      continue;
    }
    ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options)) << Text;
    EXPECT_EQ(llvm::StringRef(Text).count("volatile(\"vmcall\""), 1u) << Text;
    EXPECT_EQ(llvm::StringRef(Text).count("volatile(\"vmmcall\""), 1u) << Text;
    EXPECT_NE(Text.find("chosen"), std::string::npos) << Text;
  }
}

TEST(X86LinuxKernelSource, SystemEffectsReachBothSourceRoutes) {
  struct Example {
    Arch A;
    std::vector<uint8_t> Bytes;
    const char *Mnemonic;
  };
  for (const auto &E : {
           Example{Arch::X86, {0xf0, 0x80, 0x08, 1}, "lock or"},
           Example{Arch::X86, {0x0f, 0xb2, 0x10}, "lssl"},
           Example{Arch::X86, {0x0f, 0xae, 0x26}, "xsave"},
           Example{Arch::X86, {0x0f, 0xae, 0x2e}, "xrstor"},
           Example{Arch::X64, {0x48, 0x0f, 0xae, 0x26}, "xsave64"},
           Example{Arch::X64, {0x48, 0x0f, 0xae, 0x2e}, "xrstor64"},
           Example{Arch::X86, {0x0f, 0x01, 0xd1}, "xsetbv"},
           Example{Arch::X86, {0x0f, 0x01, 0xc8}, "monitor"},
           Example{Arch::X86, {0x0f, 0x01, 0xc9}, "mwait"},
           Example{Arch::X64,
                   {0xf3, 0x0f, 0x01, 0xd9},
                   "__builtin_ia32_vmgexit_sev"},
           Example{Arch::X86, {0x0f, 0xae, 0x3e}, "clflush"},
           Example{Arch::X86, {0x66, 0x0f, 0x38, 0x82, 0x08}, "_invpcid"},
           Example{Arch::X86, {0x9a, 0, 0, 0, 0, 0x48, 0}, "lcalll"},
           Example{Arch::X86, {0xff, 0x1e}, "lcalll"},
           Example{Arch::X64, {0xff, 0x28}, "ljmpl"},
           Example{Arch::X86, {0x0f, 0x01, 0xe8}, "serialize"},
           Example{Arch::X64, {0x0f, 0x01, 0xe8}, "serialize"},
           Example{Arch::X64, {0x0f, 0x77}, "emms"},
           Example{Arch::X64, {0xf2, 0x0f, 0x01, 0xff}, "pvalidate"},
           Example{Arch::X64, {0xf3, 0x0f, 0x01, 0xfe}, "rmpadjust"},
           Example{Arch::X86, {0x0f, 0x01, 0xc1}, "vmcall"},
           Example{Arch::X64, {0x0f, 0x01, 0xd9}, "vmmcall"},
       }) {
    SCOPED_TRACE(E.Mnemonic);
    std::vector<uint8_t> B;
    for (uint8_t Reg : {0u, 1u, 2u, 3u, 6u, 7u})
      B.insert(B.end(), {uint8_t(0xb8 + Reg), uint8_t(Reg + 1), 0, 0, 0});
    if (E.A == Arch::X64)
      B.insert(B.end(), {0x41, 0xb8, 9, 0, 0, 0, 0x41, 0xba, 11, 0, 0, 0});
    const auto Site = Entry + B.size();
    B.insert(B.end(), E.Bytes.begin(), E.Bytes.end());
    B.push_back(0xc3);
    auto I = image(E.A, BinaryFormat::ELF, B);
    markLinkedKernel(I);
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(NoOpt);
      std::string H, L;
      sourceRoutes(I, NoOpt, Site, E.Mnemonic, &H, &L);
      for (const auto *C : {&H, &L}) {
        EXPECT_NE(C->find(E.Mnemonic), std::string::npos) << *C;
        EXPECT_EQ(C->find("no recovered semantics"), std::string::npos) << *C;
        if (E.Mnemonic == llvm::StringRef("_invpcid"))
          EXPECT_NE(C->find("#include <immintrin.h>"), std::string::npos) << *C;
      }
    }
  }
}

TEST(X86SystemStateSource, EveryOwnedInstructionSurvivesBothSourceRoutes) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (const auto &E : systemEncodings(A)) {
          SCOPED_TRACE(E.Mnemonic);
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          size_t Offset;
          auto Image = image(A, Format, function(A, E.Bytes, Offset));
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic);
          if (::testing::Test::HasFailure())
            return;
        }
}

namespace {
struct SystemInstructionCase {
  Arch TheArch;
  SystemEncoding Encoding;
  std::string Name;
};

std::vector<SystemInstructionCase> systemInstructionCases() {
  std::vector<SystemInstructionCase> Cases;
  for (const auto A : {Arch::X86, Arch::X64}) {
    size_t Index = 0;
    for (const auto &Encoding : systemEncodings(A))
      Cases.push_back({A, Encoding,
                       std::string(A == Arch::X86 ? "X86_" : "X64_") +
                           Encoding.Mnemonic + "_" + std::to_string(Index++)});
  }
  return Cases;
}

class X86SystemStateAssembly
    : public testing::TestWithParam<SystemInstructionCase> {};
} // namespace

TEST_P(X86SystemStateAssembly, EveryRouteCompilesAtO0AndO2) {
  const auto &Case = GetParam();
  size_t Offset;
  auto Image = image(Case.TheArch, BinaryFormat::ELF,
                     function(Case.TheArch, Case.Encoding.Bytes, Offset));
  compileRoutes(Image, false, Entry + Offset, Case.Encoding.Mnemonic);
}

// Each instruction retains both C routes and LLVM at O0/O2. Giving each
// encoding its own CTest deadline keeps a growing matrix from timing out
// while also reporting the exact failing architecture and encoding.
INSTANTIATE_TEST_SUITE_P(
    SystemInstructions, X86SystemStateAssembly,
    testing::ValuesIn(systemInstructionCases()),
    [](const testing::TestParamInfo<SystemInstructionCase> &Info) {
      return Info.param.Name;
    });

namespace {
std::vector<uint8_t> implicitMsrFunction(const SystemEncoding &E, bool Dead,
                                         bool EmptyMask, size_t &Offset) {
  std::vector<uint8_t> Bytes;
  auto Move = [&](uint8_t Opcode, uint64_t Value) {
    Bytes.insert(Bytes.end(), {0x48, Opcode});
    for (unsigned I = 0; I < 8; ++I)
      Bytes.push_back(Value >> (8 * I));
  };
  if (E.Id == Intrinsic::X86WriteMsrNonSerializing) {
    Move(0xb8, UINT64_C(0x1122334455667788));
    Move(0xb9, UINT64_C(0x88776655ffffffff));
    Move(0xba, UINT64_C(0xfedcba98cafebabe));
  } else {
    // Invalid full-width addresses expose accidental preloads and truncation.
    Move(0xbe, UINT64_C(0x1122334455667788));
    Move(0xbf, UINT64_C(0x8877665544332211));
    Move(0xb9, EmptyMask ? 0 : UINT64_C(0x8000000000000003));
  }
  Offset = Bytes.size();
  Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
  if (Dead)
    Bytes.insert(Bytes.end(), {0x31, 0xc0});
  else if (E.Id == Intrinsic::X86WriteMsrNonSerializing)
    Bytes.insert(Bytes.end(), {0x48, 0x31, 0xd0, 0x48, 0x31, 0xc8});
  else
    Bytes.insert(Bytes.end(), {0x48, 0x89, 0xc8});
  Bytes.push_back(0xc3);
  return Bytes;
}

std::string implicitMsrDriver(const BinaryImage &Image, const SystemEncoding &E,
                              bool Dead, bool EmptyMask) {
  std::string Driver = faultDriver(Image);
  for (const auto Name : {"virtualization_test", "neverd_original"}) {
    const auto Declaration = "extern void " + std::string(Name);
    Driver.replace(Driver.find(Declaration), Declaration.size(),
                   "extern unsigned long long " + std::string(Name));
  }
  const std::string FunctionPointer = "void (*fn)(void)";
  Driver.replace(Driver.find(FunctionPointer), FunctionPointer.size(),
                 "unsigned long long (*fn)(void)");
  const std::string Main = "int main(void)";
  Driver.replace(Driver.find(Main), Main.size(),
                 "static int compare_faults(void)");
  Driver = "#define _GNU_SOURCE\n#include <stdint.h>\n#include <ucontext.h>\n" +
           Driver;
  llvm::raw_string_ostream OS(Driver);
  OS << "\nstatic const unsigned char instruction[] = {";
  for (auto Byte : E.Bytes)
    OS << unsigned(Byte) << ',';
  OS << "};\nstatic const int list = "
     << (E.Id != Intrinsic::X86WriteMsrNonSerializing)
     << ";\nstatic const int dead = " << Dead
     << ";\nstatic const uint64_t initial_mask = "
     << (EmptyMask ? "0" : "UINT64_C(0x8000000000000003)") << ";\n";
  // The real fault comparison is independent of this completion oracle. The
  // oracle checks register transport and sigreturn at the same instruction,
  // not successful privileged accesses or a software model of the MSR list.
  OS << R"C(
static volatile sig_atomic_t events, restart;
static uintptr_t restart_ip;
static void complete(int signal, siginfo_t *info, void *context) {
  ucontext_t *uc = context;
  greg_t *g = uc->uc_mcontext.gregs;
  const unsigned char *ip = (const unsigned char *)(uintptr_t)g[REG_RIP];
  (void)signal; (void)info;
  for (unsigned i = 0; i < sizeof(instruction); ++i)
    if (ip[i] != instruction[i]) _exit(21);
  if (list) {
    uint64_t mask = events ? initial_mask & ~UINT64_C(1) : initial_mask;
    if ((uint64_t)g[REG_RSI] != UINT64_C(0x1122334455667788) ||
        (uint64_t)g[REG_RDI] != UINT64_C(0x8877665544332211) ||
        (uint64_t)g[REG_RCX] != mask) _exit(22);
    if (restart && !events) {
      restart_ip = (uintptr_t)ip;
      g[REG_RCX] = (greg_t)(mask & ~UINT64_C(1));
      ++events;
      return;
    }
    if (restart && restart_ip != (uintptr_t)ip) _exit(23);
    // A distinctive completion detects replacing the returned RCX with zero.
    g[REG_RCX] = restart ? 0 : (greg_t)UINT64_C(0xfedcba9876543210);
  } else if ((uint32_t)g[REG_RAX] != UINT32_C(0x55667788) ||
             (uint32_t)g[REG_RDX] != UINT32_C(0xcafebabe) ||
             (uint32_t)g[REG_RCX] != UINT32_MAX) {
    _exit(24);
  }
  g[REG_RIP] += sizeof(instruction);
  ++events;
}
int main(void) {
  if (compare_faults()) return 10;
  struct sigaction action = {0};
  action.sa_sigaction = complete;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGILL, &action, 0) || sigaction(SIGSEGV, &action, 0)) return 11;
  for (restart = 0; restart <= (list && initial_mask != 0); ++restart) {
    uint64_t expected = dead ? 0 : list ? (restart ? 0 : UINT64_C(0xfedcba9876543210)) :
      UINT64_C(0x1122334455667788) ^ UINT64_C(0x88776655ffffffff) ^ UINT64_C(0xfedcba98cafebabe);
    unsigned count = restart ? 2 : 1;
    events = 0;
    if (neverd_original() != expected || events != count) return 12;
    events = 0;
    if (virtualization_test() != expected || events != count) return 13;
  }
  return 0;
}
)C";
  return Driver;
}
} // namespace

TEST(X86ImplicitMsrSource, FaultsRegisterTransportAndRestartMatchEveryRoute) {
  for (const auto &E : systemEncodings(Arch::X64)) {
    const auto Kind = x86SystemStateContract(E.Id).Kind;
    if (Kind != X86SystemStateKind::MsrList &&
        Kind != X86SystemStateKind::WriteMsr)
      continue;
    for (bool NoOpt : {false, true})
      for (bool Dead : {false, true})
        for (bool EmptyMask : {false, true}) {
          if (EmptyMask && (Kind == X86SystemStateKind::WriteMsr || Dead))
            continue;
          SCOPED_TRACE(E.Mnemonic);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(Dead);
          SCOPED_TRACE(EmptyMask);
          size_t Offset;
          auto Image = image(Arch::X64, BinaryFormat::ELF,
                             implicitMsrFunction(E, Dead, EmptyMask, Offset));
          compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                        false, false,
                        implicitMsrDriver(Image, E, Dead, EmptyMask), E.Bytes,
                        Dead ? 0 : 8);
          if (::testing::Test::HasFailure())
            return;
        }
  }
}

TEST(X86ImplicitMsrSource, NeverCRetainsNativeCompletionAndRestart) {
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  for (const auto &E : systemEncodings(Arch::X64)) {
    const auto Kind = x86SystemStateContract(E.Id).Kind;
    if (Kind != X86SystemStateKind::MsrList &&
        Kind != X86SystemStateKind::WriteMsr)
      continue;
    for (const bool NoOpt : {false, true})
      for (const bool Dead : {false, true})
        for (const bool EmptyMask : {false, true}) {
          if (EmptyMask && (Kind == X86SystemStateKind::WriteMsr || Dead))
            continue;
          SCOPED_TRACE(E.Mnemonic);
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(Dead);
          SCOPED_TRACE(EmptyMask);
          size_t Offset;
          auto Image = image(Arch::X64, BinaryFormat::ELF,
                             implicitMsrFunction(E, Dead, EmptyMask, Offset));
          compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                        false, false,
                        implicitMsrDriver(Image, E, Dead, EmptyMask), E.Bytes,
                        Dead ? 0 : 8, false, Compiler);
          if (::testing::Test::HasFailure())
            return;
        }
  }
}

TEST(X86ImplicitMsrSource, CompletionSurvivesEveryNativeObjectFormat) {
  for (const auto &E : systemEncodings(Arch::X64)) {
    const auto Kind = x86SystemStateContract(E.Id).Kind;
    if (Kind != X86SystemStateKind::MsrList &&
        Kind != X86SystemStateKind::WriteMsr)
      continue;
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (bool Dead : {false, true}) {
          SCOPED_TRACE(E.Mnemonic);
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          SCOPED_TRACE(Dead);
          size_t Offset;
          auto Image = image(Arch::X64, Format,
                             implicitMsrFunction(E, Dead, false, Offset));
          std::vector<uint8_t> Object;
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, nullptr,
                       nullptr, {}, {}, nullptr, &Object, Dead ? 0 : 8);
          EXPECT_NE(std::search(Object.begin(), Object.end(), E.Bytes.begin(),
                                E.Bytes.end()),
                    Object.end());
          if (::testing::Test::HasFailure())
            return;
        }
  }
}

TEST(X86ImplicitMsrSource, MalformedNativeContractsAreRejected) {
  for (auto Id : {Intrinsic::X86WriteMsrNonSerializing,
                  Intrinsic::X86ReadMsrList, Intrinsic::X86WriteMsrList})
    for (auto A : {Arch::X86, Arch::X64})
      for (unsigned Mutation = 0; Mutation < 13; ++Mutation) {
        const bool List = Id != Intrinsic::X86WriteMsrNonSerializing;
        SCOPED_TRACE(static_cast<unsigned>(Id));
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(Mutation);
        const auto P = x86SystemStateAsm(Id, Arch::X64, List ? 8 : 0,
                                         NdMemoryAddressSpace::Default);
        ASSERT_TRUE(P);
        llvm::LLVMContext Context;
        llvm::Module Module("implicit-msr-contract", Context);
        Module.setDataLayout(A == Arch::X64 ? "e-p:64:64" : "e-p:32:32");
        llvm::IRBuilder<> B(Context);
        std::vector<llvm::Type *> Types;
        for (unsigned I = 0; I < P->InputBytes.size(); ++I)
          Types.push_back(List && I < 2
                              ? static_cast<llvm::Type *>(B.getPtrTy())
                              : B.getIntNTy(8 * P->InputBytes[I]));
        if (Mutation == 4)
          Types[0] = B.getInt16Ty();
        if (Mutation == 11 && List)
          Types[1] = B.getPtrTy(256);
        llvm::Type *Return = List ? B.getInt64Ty() : B.getVoidTy();
        if (Mutation == 9)
          Return = List ? B.getInt32Ty() : B.getInt64Ty();
        auto *Signature = llvm::FunctionType::get(Return, Types, false);
        auto *Function = llvm::Function::Create(
            Signature, llvm::GlobalValue::ExternalLinkage, "effect", Module);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
        std::vector<llvm::Value *> Values;
        for (auto &Arg : Function->args())
          Values.push_back(&Arg);
        std::string Constraints = P->Constraints;
        // Keep the malformed owned contract valid LLVM assembly so the
        // emitter, rather than InlineAsm's constructor, rejects the result.
        if (Mutation == 9 && !List)
          Constraints = "=r," + Constraints;
        if (Mutation == 1)
          Constraints.erase(Constraints.find(",~{memory}"));
        if (Mutation == 10)
          Constraints.replace(Constraints.find("{cx}"), 4, "{ax}");
        auto *Asm = llvm::InlineAsm::get(
            Signature, P->Text + (Mutation == 3 ? "\n\tnop" : ""), Constraints,
            Mutation != 2, Mutation == 12,
            Mutation == 7 ? llvm::InlineAsm::AD_Intel
                          : llvm::InlineAsm::AD_ATT);
        auto *Call = B.CreateCall(Asm, Values);
        if (Mutation == 5)
          Call->setOnlyReadsMemory();
        if (Mutation == 6)
          Call->setOnlyWritesMemory();
        if (Mutation == 8)
          Call->setDoesNotReturn();
        if (Return->isVoidTy())
          B.CreateRetVoid();
        else
          B.CreateRet(Call);
        CEmitterOptions Options;
        Options.TheArch = A;
        Options.EmitIncludes = false;
        std::string Text;
        llvm::raw_string_ostream OS(Text);
        if ((Mutation == 0 || (Mutation == 11 && !List)) &&
            !(A == Arch::X86 && List))
          EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Text;
        else
          EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                       std::invalid_argument);
      }
}

TEST(X86SystemMemorySource, BothSourceRoutesRetainEffectsAcrossAllFormats) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true})
        for (const auto &E : systemMemoryEncodings(A)) {
          SCOPED_TRACE(E.Mnemonic);
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(NoOpt);
          size_t Offset;
          auto Image = image(A, Format, function(A, E.Bytes, Offset));
          std::string High, LLVM;
          sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, &High, &LLVM);
          const bool Segmented =
              E.Bytes.front() == 0x64 || E.Bytes.front() == 0x65;
          for (const auto *Source : {&High, &LLVM}) {
            if (Format == BinaryFormat::COFF && Source == &High && !Segmented &&
                (E.Id == Intrinsic::CetWrss || E.Id == Intrinsic::CetWruss)) {
              EXPECT_NE(Source->find("_" + std::string(E.Mnemonic) + "("),
                        std::string::npos)
                  << *Source;
              EXPECT_NE(Source->find("#include <intrin.h>"), std::string::npos);
              continue;
            }
            EXPECT_NE(Source->find("__asm__ volatile"), std::string::npos);
            EXPECT_NE(Source->find("\"memory\""), std::string::npos);
            if (Segmented)
              EXPECT_NE(
                  Source->find(E.Bytes.front() == 0x64 ? "%%fs:" : "%%gs:"),
                  std::string::npos)
                  << *Source;
          }
          if (::testing::Test::HasFailure())
            return;
        }
}

TEST(X86SystemMemorySource, GeneratedInstructionsCompileAtO0AndO2) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto &E : systemMemoryEncodings(A)) {
      SCOPED_TRACE(E.Mnemonic);
      SCOPED_TRACE(static_cast<unsigned>(A));
      size_t Offset;
      auto Image = image(A, BinaryFormat::ELF, function(A, E.Bytes, Offset));
      compileRoutes(Image, false, Entry + Offset, E.Mnemonic);
      if (::testing::Test::HasFailure())
        return;
    }
}

TEST(X86SystemMemorySource, WindowsShadowWritesCompileWithMsvcIntrinsics) {
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-cet-coff", Directory));
  auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  llvm::SmallString<128> Input(Directory), Object(Directory),
      ErrorFile(Directory);
  llvm::sys::path::append(Input, "shadow.c");
  llvm::sys::path::append(Object, "shadow.obj");
  llvm::sys::path::append(ErrorFile, "clang.err");
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto &E : systemMemoryEncodings(A)) {
      if ((E.Id != Intrinsic::CetWrss && E.Id != Intrinsic::CetWruss) ||
          E.Bytes.front() == 0x64 || E.Bytes.front() == 0x65)
        continue;
      SCOPED_TRACE(E.Mnemonic);
      SCOPED_TRACE(static_cast<unsigned>(A));
      size_t Offset;
      auto Image = image(A, BinaryFormat::COFF, function(A, E.Bytes, Offset));
      std::string High;
      sourceRoutes(Image, false, Entry + Offset, E.Mnemonic, &High);
      std::error_code Error;
      llvm::raw_fd_ostream OS(Input, Error);
      ASSERT_FALSE(Error);
      OS << freestandingC(High);
      OS.close();
      ASSERT_FALSE(OS.has_error());
      for (const char *Optimization : {"-O0", "-O2"}) {
        const std::vector<llvm::StringRef> Arguments = {
            Compiler,
            A == Arch::X64 ? "--target=x86_64-pc-windows-msvc"
                           : "--target=i686-pc-windows-msvc",
            "-ffreestanding",
            "-fno-strict-aliasing",
            "-mshstk",
            "-Werror=implicit-function-declaration",
            Optimization,
            "-c",
            Input,
            "-o",
            Object};
        const std::optional<llvm::StringRef> Redirects[] = {
            std::nullopt, std::nullopt, ErrorFile.str()};
        const int Status = llvm::sys::ExecuteAndWait(Compiler, Arguments,
                                                     std::nullopt, Redirects);
        const auto Diagnostics = llvm::MemoryBuffer::getFile(ErrorFile);
        ASSERT_EQ(Status, 0)
            << (Diagnostics ? (*Diagnostics)->getBuffer().str() : "") << High;
      }
    }
}

TEST(X86SystemMemorySource, FaultsMatchOriginalInstructionsAcrossEveryRoute) {
  // Feature/privilege/enablement checks must precede ordinary operand faults.
  // 0x8000000000000000 is noncanonical for both 48- and 57-bit addressing.
  for (const auto &E : std::vector<SystemEncoding>{
           {{0x0f, 0x38, 0xf6, 0x08}, Intrinsic::CetWrss, "wrssd"},
           {{0x48, 0x0f, 0x38, 0xf6, 0x08}, Intrinsic::CetWrss, "wrssq"},
           {{0x66, 0x0f, 0x38, 0xf5, 0x08}, Intrinsic::CetWruss, "wrussd"},
           {{0x66, 0x48, 0x0f, 0x38, 0xf5, 0x08},
            Intrinsic::CetWruss,
            "wrussq"},
           {{0xf2, 0x0f, 0x38, 0xf8, 0x08}, Intrinsic::Enqcmd, "enqcmd"},
           {{0xf3, 0x0f, 0x38, 0xf8, 0x08}, Intrinsic::Enqcmds, "enqcmds"},
           {{0x0f, 0x38, 0xf9, 0x08}, Intrinsic::X86DirectStore, "movdiri"},
           {{0x48, 0x0f, 0x38, 0xf9, 0x08},
            Intrinsic::X86DirectStore,
            "movdiri"},
           {{0x66, 0x0f, 0x38, 0xf8, 0x08},
            Intrinsic::X86DirectStore64B,
            "movdir64b"}}) {
    SCOPED_TRACE(E.Mnemonic);
    std::vector<uint8_t> Bytes = {0x48, 0xb8, 0,    0, 0, 0, 0, 0,
                                  0,    0x80, 0xb9, 1, 0, 0, 0};
    const auto Offset = Bytes.size();
    Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
    Bytes.push_back(0xc3);
    auto Image = image(Arch::X64, BinaryFormat::ELF, Bytes);
    for (bool NoOpt : {false, true}) {
      compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                    false, true);
      if (::testing::Test::HasFailure())
        return;
    }
  }
}

TEST(X86SystemMemorySource, MalformedLLVMAssemblyCannotBypassTheContract) {
  for (const auto Id :
       {Intrinsic::CetWrss, Intrinsic::CetWruss, Intrinsic::Enqcmd,
        Intrinsic::Enqcmds, Intrinsic::X86DirectStore,
        Intrinsic::X86DirectStore64B})
    for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
      SCOPED_TRACE(static_cast<unsigned>(Id));
      SCOPED_TRACE(Mutation);
      const bool Enqueue = Id == Intrinsic::Enqcmd || Id == Intrinsic::Enqcmds;
      const auto P =
          x86SystemStateAsm(Id, Arch::X64, 8, NdMemoryAddressSpace::Default);
      ASSERT_TRUE(P);
      llvm::LLVMContext Context;
      llvm::Module Module("system-memory-contract", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(Context);
      auto *Pointer = llvm::PointerType::getUnqual(Context);
      std::vector<llvm::Type *> Types = {
          Mutation == 4 ? static_cast<llvm::Type *>(B.getInt64Ty()) : Pointer,
          isX86SystemStateAddressArgument(Id, 1)
              ? static_cast<llvm::Type *>(Pointer)
              : B.getInt64Ty()};
      llvm::Type *Return = Enqueue ? B.getInt8Ty() : B.getVoidTy();
      auto *Signature = llvm::FunctionType::get(Return, Types, false);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, "effect", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
      std::string Constraints = P->Constraints;
      if (Mutation == 1)
        Constraints.erase(Constraints.find(",~{memory}"));
      auto *Assembly = llvm::InlineAsm::get(
          Signature, P->Text + (Mutation == 3 ? "\n\tnop" : ""), Constraints,
          Mutation != 2, false,
          Mutation == 6 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
      auto *Call =
          B.CreateCall(Assembly, {Function->getArg(0), Function->getArg(1)});
      if (Mutation == 5)
        Call->setOnlyReadsMemory();
      if (Mutation == 7)
        Call->setOnlyWritesMemory();
      if (Enqueue)
        B.CreateRet(Call);
      else
        B.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.EmitIncludes = false;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      if (Mutation == 0)
        EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Text;
      else
        EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                     std::invalid_argument);
    }
}

namespace {

std::vector<uint8_t> directStoreFunction(Arch A, bool Block, bool Wide,
                                         size_t &Offset) {
  std::vector<uint8_t> Bytes;
  if (A == Arch::X86)
    Bytes = {0x8b, 0x54, 0x24, 0x04, 0x8b, 0x4c, 0x24, 0x08};
  // Set CF/ZF before the direct store; both it and SFENCE preserve flags.
  Bytes.insert(Bytes.end(), {0x31, 0xc0, 0xf9});
  Offset = Bytes.size();
  if (Block)
    Bytes.insert(Bytes.end(), {0x66, 0x0f, 0x38, 0xf8, 0x3e}); // rdi, [rsi]
  else {
    if (Wide)
      Bytes.push_back(0x48);
    Bytes.insert(
        Bytes.end(),
        {0x0f, 0x38, 0xf9, static_cast<uint8_t>(A == Arch::X86 ? 0x0a : 0x37)});
  }
  // Read completion only after an architecturally explicit store fence.
  Bytes.insert(Bytes.end(), {0x0f, 0xae, 0xf8, 0x0f, 0x92, 0xc0, 0x0f,
                             0x94, 0xc2, 0x0f, 0xb6, 0xc0, 0x0f, 0xb6,
                             0xd2, 0xc1, 0xe2, 0x08, 0x09, 0xd0, 0xc3});
  return Bytes;
}

std::string directStoreDriver(Arch A, bool Block, unsigned Width) {
  std::string Driver = "#define STORE_BYTES " + std::to_string(Width) + "\n";
  Driver += R"C(
static unsigned char bytes[256] __attribute__((aligned(64)));
static unsigned char expected[256];
)C";
  if (Block)
    Driver += R"C(
extern unsigned virtualization_test(void *, const void *);
static int check(void) {
  const unsigned sources[] = {0, 1, 8, 64, 65, 127};
  const unsigned destinations[] = {0, 64, 128};
  for (unsigned s = 0; s != sizeof(sources) / sizeof(*sources); ++s)
    for (unsigned d = 0; d != sizeof(destinations) / sizeof(*destinations); ++d) {
      for (unsigned i = 0; i != sizeof(bytes); ++i)
        expected[i] = bytes[i] = (unsigned char)(i * 13 + s * 31 + d * 7);
      for (unsigned i = 0; i != 64; ++i)
        expected[destinations[d] + i] = bytes[sources[s] + i];
      if (virtualization_test(bytes + destinations[d], bytes + sources[s]) != 0x101)
        return 1;
      for (unsigned i = 0; i != sizeof(bytes); ++i)
        if (bytes[i] != expected[i]) return 2;
    }
  return 0;
}
)C";
  else
    Driver += R"C(
extern unsigned virtualization_test(void *, __UINTPTR_TYPE__);
static int check(void) {
  const unsigned offsets[] = {0, 1, 3, 7, 15, 60, 63};
  const __UINTPTR_TYPE__ values[] = {0, (__UINTPTR_TYPE__)-1,
      (__UINTPTR_TYPE__)0xfedcba9876543210ULL, (__UINTPTR_TYPE__)0x8000000180000000ULL};
  for (unsigned o = 0; o != sizeof(offsets) / sizeof(*offsets); ++o)
    for (unsigned v = 0; v != sizeof(values) / sizeof(*values); ++v) {
      for (unsigned i = 0; i != sizeof(bytes); ++i)
        expected[i] = bytes[i] = (unsigned char)(i * 13 + o * 7);
      for (unsigned i = 0; i != STORE_BYTES; ++i)
        expected[offsets[o] + i] = (unsigned char)(values[v] >> (8 * i));
      if (virtualization_test(bytes + offsets[o], values[v]) != 0x101) return 1;
      for (unsigned i = 0; i != sizeof(bytes); ++i)
        if (bytes[i] != expected[i]) return 2;
    }
  return 0;
}
)C";
  if (A == Arch::X86)
    Driver += R"C(
void *memcpy(void *dst, const void *src, unsigned size) {
  for (unsigned i = 0; i != size; ++i)
    ((unsigned char *)dst)[i] = ((const unsigned char *)src)[i];
  return dst;
}
void _start(void) {
  unsigned status = check();
  __asm__ volatile("int $0x80" : : "a"(1), "b"(status) : "memory");
  __builtin_unreachable();
}
)C";
  else
    Driver += "int main(void) { return check(); }\n";
  return Driver;
}

} // namespace

TEST(X86DirectStoreSource, ScalarStoresMatchOriginalBytesAndPreserveFlags) {
  const auto Features = llvm::sys::getHostCPUFeatures();
  if (!Features.lookup("movdiri"))
    GTEST_SKIP() << "Original-byte execution requires host MOVDIRI";
  for (const auto A : {Arch::X86, Arch::X64})
    for (const bool Wide : {false, true}) {
      if (A == Arch::X86 && Wide)
        continue;
      size_t Offset;
      auto Image = image(A, BinaryFormat::ELF,
                         directStoreFunction(A, false, Wide, Offset));
      for (const bool NoOpt : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(Wide);
        SCOPED_TRACE(NoOpt);
        compileRoutes(Image, NoOpt, Entry + Offset, "movdiri", std::nullopt,
                      true, false, directStoreDriver(A, false, Wide ? 8 : 4));
        if (::testing::Test::HasFailure())
          return;
      }
    }
}

TEST(X86DirectStoreSource, BlockStoresMatchOriginalBytesIncludingOverlap) {
  const auto Features = llvm::sys::getHostCPUFeatures();
  if (!Features.lookup("movdir64b"))
    GTEST_SKIP() << "Original-byte execution requires host MOVDIR64B";
  size_t Offset;
  auto Image = image(Arch::X64, BinaryFormat::ELF,
                     directStoreFunction(Arch::X64, true, false, Offset));
  for (const bool NoOpt : {false, true}) {
    SCOPED_TRACE(NoOpt);
    compileRoutes(Image, NoOpt, Entry + Offset, "movdir64b", std::nullopt, true,
                  false, directStoreDriver(Arch::X64, true, 64));
    if (::testing::Test::HasFailure())
      return;
  }
}

TEST(X86DirectStoreSource, StackWritesInvalidateEarlierValuesAcrossRoutes) {
  if (!llvm::sys::getHostCPUFeatures().lookup("movdiri"))
    GTEST_SKIP() << "Original-byte execution requires host MOVDIRI";
  for (const auto A : {Arch::X86, Arch::X64})
    for (const bool Wide : {false, true}) {
      if (A == Arch::X86 && Wide)
        continue;
      const uint64_t Value = Wide ? UINT64_C(0xfedcba9876543210) : 0x87654321;
      std::vector<uint8_t> Bytes;
      if (A == Arch::X64)
        Bytes.push_back(0x48);
      Bytes.insert(Bytes.end(), {0x83, 0xec, 0x10});
      if (Wide)
        Bytes.push_back(0x48);
      Bytes.insert(Bytes.end(), {0xc7, 0x04, 0x24, 0x55, 0, 0, 0});
      if (Wide)
        Bytes.push_back(0x48);
      Bytes.push_back(0xb9);
      for (unsigned I = 0; I != (Wide ? 8u : 4u); ++I)
        Bytes.push_back(Value >> (8 * I));
      const auto Offset = Bytes.size();
      if (Wide)
        Bytes.push_back(0x48);
      Bytes.insert(Bytes.end(),
                   {0x0f, 0x38, 0xf9, 0x0c, 0x24, 0x0f, 0xae, 0xf8});
      if (Wide)
        Bytes.push_back(0x48);
      Bytes.insert(Bytes.end(), {0x8b, 0x04, 0x24});
      if (A == Arch::X64)
        Bytes.push_back(0x48);
      Bytes.insert(Bytes.end(), {0x83, 0xc4, 0x10, 0xc3});
      auto Image = image(A, BinaryFormat::ELF, Bytes);
      for (const bool NoOpt : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(Wide);
        SCOPED_TRACE(NoOpt);
        compileRoutes(Image, NoOpt, Entry + Offset, "movdiri", Value, true);
        if (::testing::Test::HasFailure())
          return;
      }
    }
}

TEST(X86FenceSource, HardwareBarriersSurviveNativeLLVMOptimization) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto &E : std::vector<SystemEncoding>{
             {{0x0f, 0xae, 0xe8}, Intrinsic::Lfence, "lfence"},
             {{0x0f, 0xae, 0xf0}, Intrinsic::Mfence, "mfence"},
             {{0x0f, 0xae, 0xf8}, Intrinsic::Sfence, "sfence"}})
      for (const bool NoOpt : {false, true}) {
        size_t Offset;
        auto Image = image(A, BinaryFormat::ELF, function(A, E.Bytes, Offset));
        std::string Native;
        std::vector<uint8_t> Object;
        sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, nullptr, nullptr,
                     {}, {}, &Native, &Object);
        EXPECT_NE(Native.find("asm sideeffect \"" + std::string(E.Mnemonic) +
                              "\", \"~{memory}\""),
                  std::string::npos)
            << Native;
        EXPECT_NE(std::search(Object.begin(), Object.end(), E.Bytes.begin(),
                              E.Bytes.end()),
                  Object.end());
        compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic);
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86SHA512Source, BothCAndLLVMExecuteWithoutSHA512Hardware) {
  const Words D = {0x0123456789abcdef, 0x8899aabbccddeeff, 0x1020304050607080,
                   0xfedcba9876543210};
  const Words S = {0xa1b2c3d4e5f60718, 0xf1e2d3c4b5a69788, 0x1122334455667788,
                   0x9988776655443322};
  const Words W = {0xffffffffffffffff, 0x55555555aaaaaaaa};
  for (const unsigned Opcode : {0xcc, 0xcd, 0xcb})
    for (const bool NoOpt : {false, true}) {
      SCOPED_TRACE(Opcode);
      SCOPED_TRACE(NoOpt);
      std::vector<uint8_t> Bytes = {0x48, 0x83, 0xec, 0x50};
      unsigned Offset = 0;
      for (const auto V :
           {D[0], D[1], D[2], D[3], S[0], S[1], S[2], S[3], W[0], W[1]}) {
        Bytes.insert(Bytes.end(), {0x48, 0xb8}); // movabs rax, value
        for (unsigned I = 0; I != 8; ++I)
          Bytes.push_back(V >> (8 * I));
        Bytes.insert(Bytes.end(),
                     {0x48, 0x89, 0x44, 0x24, static_cast<uint8_t>(Offset)});
        Offset += 8;
      }
      Bytes.insert(Bytes.end(),
                   {0xc5, 0xfe, 0x6f, 0x14, 0x24,         // ymm2 <- D
                    0xc5, 0xfe, 0x6f, 0x5c, 0x24, 0x20,   // ymm3 <- S
                    0xc5, 0xfa, 0x6f, 0x64, 0x24, 0x40}); // xmm4 <- W
      Bytes.insert(Bytes.end(),
                   {0xc4, 0xe2,
                    static_cast<uint8_t>(Opcode == 0xcb ? 0x67 : 0x7f),
                    static_cast<uint8_t>(Opcode),
                    static_cast<uint8_t>(Opcode == 0xcb ? 0xd4 : 0xd3), 0xc5,
                    0xfe, 0x7f, 0x14, 0x24,   // store ymm2
                    0x48, 0x8b, 0x04, 0x24}); // rax <- lane 0
      for (const uint8_t Disp : {8, 16, 24})
        Bytes.insert(Bytes.end(), {0x48, 0x33, 0x44, 0x24, Disp});
      Bytes.insert(Bytes.end(), {0x48, 0x83, 0xc4, 0x50, 0xc3});
      const auto R = sha512Reference(Opcode, D, S, W);
      auto Image = image(Arch::X64, BinaryFormat::ELF, std::move(Bytes));
      compileRoutes(Image, NoOpt, 0, {}, R[0] ^ R[1] ^ R[2] ^ R[3]);
      if (::testing::Test::HasFailure())
        return;
    }
}

TEST(X86SystemStateSource, FailedLarPreservesUpperDestinationInExecutableCode) {
  for (const bool NoOpt : {false, true}) {
    // A null selector fails LAR at CPL3 without touching privileged state.
    // The 32-bit destination must preserve *all* of RAX on failure.
    auto Image = image(Arch::X64, BinaryFormat::ELF,
                       {0x48, 0xb8, 0x89, 0x67, 0x45, 0x23, 0x01, 0xef, 0xcd,
                        0xab, 0x31, 0xc9, 0x0f, 0x02, 0xc1, 0xc3});
    compileRoutes(Image, NoOpt, Entry + 12, "lar",
                  UINT64_C(0xabcdef0123456789));
    if (::testing::Test::HasFailure())
      return;
  }
}

TEST(X86SystemStateSource, FailedLslPreservesUpperDestinationInExecutableCode) {
  for (const bool NoOpt : {false, true}) {
    // The null selector fails without a fault. LSL r32 must preserve all
    // 64 destination bits on failure, just as the original instruction does.
    auto Image = image(Arch::X64, BinaryFormat::ELF,
                       {0x48, 0xb8, 0x89, 0x67, 0x45, 0x23, 0x01, 0xef, 0xcd,
                        0xab, 0x31, 0xc9, 0x0f, 0x03, 0xc1, 0xc3});
    compileRoutes(Image, NoOpt, Entry + 12, {}, UINT64_C(0xabcdef0123456789),
                  true);
    if (::testing::Test::HasFailure())
      return;
  }
}

namespace {
struct DescriptorQueryCase {
  uint8_t Opcode;
  uint8_t Width;
};

class X86DescriptorQueryCompletion
    : public testing::TestWithParam<DescriptorQueryCase> {};

void checkDescriptorQueryCompletion(const DescriptorQueryCase &Case,
                                    llvm::StringRef NativeCCompiler = {}) {
  const auto Opcode = Case.Opcode;
  const auto Width = Case.Width;
  for (const bool Memory : {false, true})
    for (const bool Success : {false, true})
      for (const bool NoOpt : {false, true}) {
        SCOPED_TRACE(Opcode);
        SCOPED_TRACE(Width);
        SCOPED_TRACE(Memory);
        SCOPED_TRACE(Success);
        SCOPED_TRACE(NoOpt);
        std::vector<uint8_t> Bytes = {
            0x48, 0x83, 0xec, 0x10, // Own a selector slot.
            0x48, 0xb8, 0x89, 0x67, 0x45, 0x23,
            0x01, 0xef, 0xcd, 0xab, 0x31, 0xc9}; // Full-width prior and a null
                                                 // selector.
        if (Success)
          Bytes.insert(Bytes.end(), {0x8c, 0xc9}); // mov cx, cs
        if (Memory)
          Bytes.insert(Bytes.end(), {0x66, 0x89, 0x0c, 0x24});
        // Establish all arithmetic flags immediately before the query.
        Bytes.insert(Bytes.end(), {0x39, 0xc9}); // cmp ecx, ecx
        const auto Offset = Bytes.size();
        if (Width == 2)
          Bytes.push_back(0x66);
        else if (Width == 8)
          Bytes.push_back(0x48);
        Bytes.insert(Bytes.end(), {0x0f, Opcode});
        if (Memory)
          Bytes.insert(Bytes.end(), {0x04, 0x24});
        else
          Bytes.push_back(0xc1);
        // Mix the result with the actual arithmetic flags, keeping high
        // destination bits visible on failed and narrow writes.
        Bytes.insert(Bytes.end(), {0x9c, 0x5a, 0x81, 0xe2, 0xd5, 0x08, 0,
                                   0,    0x48, 0xc1, 0xe2, 0x20, 0x48, 0x31,
                                   0xd0, 0x48, 0x83, 0xc4, 0x10, 0xc3});
        auto Image = image(Arch::X64, BinaryFormat::ELF, std::move(Bytes));
        // Successful wide LAR leaves result bits 19:16 undefined. Keep
        // every failed/narrow destination bit in the comparison.
        std::string Driver = Opcode == 0x02 && Width != 2 && Success
                                 ? "#define RESULT_MASK (~0xf0000ULL)\n"
                                 : "#define RESULT_MASK (~0ULL)\n";
        Driver += R"c(
extern unsigned long long virtualization_test(void);
extern unsigned long long neverd_original(void);
int main(void) {
  return ((virtualization_test() ^ neverd_original()) & RESULT_MASK) != 0;
}
__asm__(".text\n.globl neverd_original\nneverd_original:\n"
)c";
        llvm::raw_string_ostream OS(Driver);
        for (const auto Byte : Image.Segments.front().Data)
          OS << "\".byte " << unsigned(Byte) << "\\n\"\n";
        OS << ");\n";
        compileRoutes(Image, NoOpt, Entry + Offset,
                      Opcode == 0x02 ? "lar" : "lsl", std::nullopt, false,
                      false, Driver, {}, 8, false, NativeCCompiler);
        if (::testing::Test::HasFailure())
          return;
      }
}
} // namespace

TEST_P(X86DescriptorQueryCompletion, ResultsAndFlagsMatchOriginalInstructions) {
  checkDescriptorQueryCompletion(GetParam());
}

TEST_P(X86DescriptorQueryCompletion,
       NeverCResultsAndFlagsMatchOriginalInstructions) {
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  checkDescriptorQueryCompletion(GetParam(), Compiler);
}

INSTANTIATE_TEST_SUITE_P(
    DescriptorWidths, X86DescriptorQueryCompletion,
    testing::Values(DescriptorQueryCase{0x02, 2}, DescriptorQueryCase{0x02, 4},
                    DescriptorQueryCase{0x02, 8}, DescriptorQueryCase{0x03, 2},
                    DescriptorQueryCase{0x03, 4}, DescriptorQueryCase{0x03, 8}),
    [](const testing::TestParamInfo<DescriptorQueryCase> &Info) {
      return std::string(Info.param.Opcode == 0x02 ? "LAR" : "LSL") +
             std::to_string(8 * Info.param.Width);
    });

TEST(X86MaskedStoreSource, AllFourStoreFamiliesCompileThroughEveryRoute) {
  for (const bool Integer : {false, true})
    for (const bool Qword : {false, true})
      for (const bool Wide : {false, true}) {
        SCOPED_TRACE(Integer);
        SCOPED_TRACE(Qword);
        SCOPED_TRACE(Wide);
        std::vector<uint8_t> Bytes = {0x48, 0x83, 0xec, 0x60};
        for (unsigned I = 0; I != 12; ++I) {
          const uint64_t Value = I < 4 ? UINT64_C(0xa5a5a5a5a5a5a5a5)
                                 : I == 4
                                     ? (Qword ? UINT64_C(0x8000000000000000)
                                              : UINT64_C(0x80000000))
                                 : I < 8 ? 0
                                         : UINT64_C(0x5555555555555555);
          Bytes.insert(Bytes.end(), {0x48, 0xb8});
          for (unsigned J = 0; J != 8; ++J)
            Bytes.push_back(Value >> (8 * J));
          Bytes.insert(Bytes.end(),
                       {0x48, 0x89, 0x44, 0x24, static_cast<uint8_t>(8 * I)});
        }
        for (const std::vector<uint8_t> &Load :
             {std::vector<uint8_t>{0xc5,
                                   static_cast<uint8_t>(Wide ? 0xfe : 0xfa),
                                   0x6f, 0x14, 0x24},
              std::vector<uint8_t>{0xc5,
                                   static_cast<uint8_t>(Wide ? 0xfe : 0xfa),
                                   0x6f, 0x6c, 0x24, 0x20}})
          Bytes.insert(Bytes.end(), Load.begin(), Load.end());
        Bytes.insert(Bytes.end(),
                     {0xc4, 0xe2,
                      static_cast<uint8_t>(0x51 | (Wide ? 4 : 0) |
                                           (Integer && Qword ? 0x80 : 0)),
                      static_cast<uint8_t>(Integer ? 0x8e
                                           : Qword ? 0x2f
                                                   : 0x2e),
                      0x54, 0x24, 0x40, 0x48, 0x8b, 0x44, 0x24, 0x40, 0x48,
                      0x83, 0xc4, 0x60, 0xc3});
        auto Image = image(Arch::X64, BinaryFormat::ELF, std::move(Bytes));
        compileRoutes(Image, false, 0, {});
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86MaskedStoreSource,
     DynamicInactiveLanesNeitherAccessMemoryNorReadPoison) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "Native execution fixture requires Linux x86-64";
#endif
  const std::string Compiler = NEVERD_TEST_CLANG;
  if (Compiler.empty() || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "Clang is unavailable";
  llvm::LLVMContext Context;
  llvm::Module Module("masked-memory", Context);
  Module.setDataLayout("e-p:64:64-i64:64-n8:16:32:64-S128");
  llvm::IRBuilder<> B(Context);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy(), B.getInt1Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "masked_memory_test", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  auto *Data = llvm::ConstantVector::get(
      {B.getInt64(0x123456789abcdef0), llvm::PoisonValue::get(B.getInt64Ty())});
  auto *Mask =
      B.CreateInsertElement(llvm::Constant::getNullValue(
                                llvm::FixedVectorType::get(B.getInt1Ty(), 2)),
                            F->getArg(1), B.getInt32(0));
  B.CreateMaskedStore(Data, F->getArg(0), llvm::Align(1), Mask);
  B.CreateRetVoid();
  auto *Load = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy(), B.getInt1Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "masked_memory_load", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Load));
  auto *LoadMask =
      B.CreateInsertElement(llvm::Constant::getNullValue(
                                llvm::FixedVectorType::get(B.getInt1Ty(), 2)),
                            Load->getArg(1), B.getInt32(0));
  auto *Passthrough = llvm::ConstantVector::get(
      {B.getInt64(0x77), llvm::PoisonValue::get(B.getInt64Ty())});
  auto *Value = B.CreateMaskedLoad(Passthrough->getType(), Load->getArg(0),
                                   llvm::Align(1), LoadMask, Passthrough);
  B.CreateRet(B.CreateExtractElement(Value, B.getInt32(0)));
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  std::string Original;
  llvm::raw_string_ostream OriginalOS(Original);
  Module.print(OriginalOS, nullptr);
  CEmitterOptions O;
  O.TheArch = Arch::X64;
  O.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, O));
  // Scalarization is private to the C projection.
  std::string After;
  llvm::raw_string_ostream AfterOS(After);
  Module.print(AfterOS, nullptr);
  EXPECT_EQ(Original, After);
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-masked-memory", Directory));
  auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  llvm::SmallString<128> Input(Directory), Driver(Directory),
      Executable(Directory), Errors(Directory);
  llvm::sys::path::append(Input, "source.c");
  llvm::sys::path::append(Driver, "driver.c");
  llvm::sys::path::append(Executable, "check");
  llvm::sys::path::append(Errors, "clang.err");
  std::error_code Error;
  llvm::raw_fd_ostream SourceOS(Input, Error);
  ASSERT_FALSE(Error);
  SourceOS << Source;
  SourceOS.close();
  llvm::raw_fd_ostream DriverOS(Driver, Error);
  ASSERT_FALSE(Error);
  DriverOS << R"C(
#include <stdint.h>
extern void masked_memory_test(void *, _Bool);
extern uint64_t masked_memory_load(void *, _Bool);
int main(void) {
  masked_memory_test((void *)(uintptr_t)1, 0);
  if (masked_memory_load((void *)(uintptr_t)1, 0) != UINT64_C(0x77)) return 1;
  uint64_t data[2] = {0, UINT64_C(0xabcdef1234567890)};
  masked_memory_test(data, 1);
  return data[0] != UINT64_C(0x123456789abcdef0) ||
         data[1] != UINT64_C(0xabcdef1234567890) ||
         masked_memory_load(data, 1) != data[0];
}
)C";
  DriverOS.close();
  for (const char *Optimization : {"-O0", "-O2"}) {
    const std::optional<llvm::StringRef> Redirects[] = {
        std::nullopt, std::nullopt, Errors.str()};
    const int Status = llvm::sys::ExecuteAndWait(
        Compiler,
        {Compiler, "-std=gnu11", Optimization, Input, Driver, "-o", Executable},
        std::nullopt, Redirects);
    auto Diagnostics = llvm::MemoryBuffer::getFile(Errors);
    ASSERT_EQ(Status, 0) << (Diagnostics ? (*Diagnostics)->getBuffer().str()
                                         : "")
                         << Source;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(Executable, {Executable}), 0) << Source;
  }
}

namespace {
std::vector<uint8_t> systemExtensionFunction(const SystemEncoding &E, bool Dead,
                                             size_t &Offset) {
  std::vector<uint8_t> Bytes;
  auto Move = [&](uint8_t Opcode, uint64_t Value) {
    Bytes.insert(Bytes.end(), {0x48, Opcode});
    for (unsigned I = 0; I < 8; ++I)
      Bytes.push_back(Value >> (8 * I));
  };
  Move(0xb8, UINT64_C(0x1122334455667788));
  Move(0xb9, UINT64_C(0x88776655ffffffff));
  Move(0xba, UINT64_C(0xfedcba98cafebabe));
  Move(0xbe, UINT64_C(0x1122334455667788));
  Offset = Bytes.size();
  Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
  if (Dead)
    Bytes.insert(Bytes.end(), {0x48, 0x31, 0xc0});
  else if (E.Id == Intrinsic::X86TestUserInterrupt)
    // Read all six arithmetic flags, not just the reported CF output.
    Bytes.insert(Bytes.end(), {0x9c, 0x58, 0x48, 0x25, 0xd5, 0x08, 0x00, 0x00});
  else
    Bytes.insert(Bytes.end(), {0x48, 0x31, 0xd0, 0x48, 0x31, 0xc8});
  Bytes.push_back(0xc3);
  return Bytes;
}

std::string systemExtensionDriver(const BinaryImage &Image,
                                  const SystemEncoding &E, bool Dead) {
  std::string Driver = faultDriver(Image);
  for (const auto Name : {"virtualization_test", "neverd_original"}) {
    const auto Declaration = "extern void " + std::string(Name);
    Driver.replace(Driver.find(Declaration), Declaration.size(),
                   "extern unsigned long long " + std::string(Name));
  }
  const std::string FunctionPointer = "void (*fn)(void)";
  Driver.replace(Driver.find(FunctionPointer), FunctionPointer.size(),
                 "unsigned long long (*fn)(void)");
  const std::string Main = "int main(void)";
  Driver.replace(Driver.find(Main), Main.size(),
                 "static int compare_faults(void)");
  Driver = "#define _GNU_SOURCE\n#include <stdint.h>\n#include <ucontext.h>\n" +
           Driver;
  const Intrinsic Kinds[] = {Intrinsic::X86ClearUserInterrupt,
                             Intrinsic::X86SetUserInterrupt,
                             Intrinsic::X86TestUserInterrupt,
                             Intrinsic::X86SendUserInterrupt,
                             Intrinsic::X86LoadKernelGs,
                             Intrinsic::X86LoadKernelGsMemory,
                             Intrinsic::X86HistoryReset,
                             Intrinsic::X86InvalidateBroadcast,
                             Intrinsic::X86TlbSync};
  const auto Kind =
      std::find(std::begin(Kinds), std::end(Kinds), E.Id) - std::begin(Kinds);
  const bool Address32 =
      std::find(E.Bytes.begin(), E.Bytes.end(), 0x67) != E.Bytes.end();
  const unsigned Segment =
      E.Bytes.front() == 0x64 || E.Bytes.front() == 0x65 ? E.Bytes.front() : 0;
  llvm::raw_string_ostream OS(Driver);
  OS << "\nstatic const int kind = " << Kind << ", dead = " << Dead
     << ", address32 = " << Address32 << ", segment = " << Segment << ";\n";
  // Real faults are compared first. This second oracle validates transport
  // and result use through sigreturn, without claiming successful privileged
  // execution, UITT updates, descriptor loads or remote TLB invalidation.
  OS << R"C(
static volatile sig_atomic_t events, carry;
static uint64_t reg_value(greg_t *g, unsigned r) {
  static const unsigned registers[] = { REG_RAX, REG_RCX, REG_RDX, REG_RBX,
    REG_RSP, REG_RBP, REG_RSI, REG_RDI, REG_R8, REG_R9, REG_R10, REG_R11,
    REG_R12, REG_R13, REG_R14, REG_R15 };
  return (uint64_t)g[registers[r]];
}
static void complete_system(int signal, siginfo_t *info, void *context) {
  (void)signal; (void)info;
  greg_t *g = ((ucontext_t *)context)->uc_mcontext.gregs;
  const unsigned char *ip = (const unsigned char *)(uintptr_t)g[REG_RIP];
  unsigned n = 0, rex = 0, seg = 0, a32 = 0, mandatory = 0;
  while (n < 12 && ip[n] != 0x0f) {
    unsigned b = ip[n++];
    if (b >= 0x40 && b <= 0x4f) { rex = b; continue; }
    rex = 0;
    if (b == 0xf2 || b == 0xf3) mandatory = b;
    else if (b == 0x64 || b == 0x65) seg = b;
    else if (b == 0x67) a32 = 1;
    else if (b != 0x66) _exit(21);
  }
  if (n == 12 || ip[n++] != 0x0f) _exit(22);
  unsigned map = ip[n++], modrm = ip[n++];
  if (kind <= 2) {
    unsigned expected = kind == 0 ? 0xee : kind == 1 ? 0xef : 0xed;
    if (mandatory != 0xf3 || map != 1 || modrm != expected) _exit(23);
    if (kind == 2) g[REG_EFL] = (g[REG_EFL] & ~(greg_t)0x8d5) | carry;
  } else if (kind <= 5) {
    if (mandatory != (kind == 3 ? 0xf3 : 0xf2) ||
        map != (kind == 3 ? 0xc7 : 0) || (modrm & 0x38) != 0x30) _exit(24);
    unsigned rm = (modrm & 7) | ((rex & 1) ? 8 : 0);
    uint64_t value;
    if (kind == 5) {
      if ((modrm & 0xc0) == 0xc0 || seg != segment) _exit(25);
      if ((modrm & 7) == 4) {
        unsigned sib = ip[n++];
        if ((sib & 0x38) != 0x20 || (rex & 2)) _exit(26);
        rm = (sib & 7) | ((rex & 1) ? 8 : 0);
      }
      value = reg_value(g, rm);
      if ((modrm & 0xc0) == 0x40) value += (int8_t)ip[n++];
      else if ((modrm & 0xc0) == 0x80) {
        uint32_t disp = ip[n] | ((uint32_t)ip[n+1] << 8) |
          ((uint32_t)ip[n+2] << 16) | ((uint32_t)ip[n+3] << 24);
        value += (int32_t)disp; n += 4;
      }
      if (a32) value = (uint32_t)value;
      if (value != (address32 ? UINT64_C(0x55667788) : UINT64_C(0x1122334455667788))) _exit(27);
    } else {
      if ((modrm & 0xc0) != 0xc0) _exit(28);
      value = reg_value(g, rm);
      if (kind == 4) value = (uint16_t)value;
      if (value != (kind == 4 ? UINT64_C(0x7788) : UINT64_C(0x1122334455667788))) _exit(29);
    }
  } else if (kind == 6) {
    if (mandatory != 0xf3 || map != 0x3a || modrm != 0xf0 || ip[n++] != 0xc0 ||
        (uint32_t)g[REG_RAX] != UINT32_C(0x55667788)) _exit(30);
    ++n; // imm8 is architecturally ignored, including the original 0xab.
  } else {
    if (mandatory || map != 1 || modrm != (kind == 7 ? 0xfe : 0xff)) _exit(31);
    if (kind == 7) {
      uint64_t value = a32 ? (uint32_t)g[REG_RAX] : (uint64_t)g[REG_RAX];
      if (a32 != address32 ||
          value != (address32 ? UINT64_C(0x55667788) : UINT64_C(0x1122334455667788)) ||
          (uint32_t)g[REG_RDX] != UINT32_C(0xcafebabe) ||
          (uint32_t)g[REG_RCX] != UINT32_MAX) _exit(32);
    } else if ((uint64_t)g[REG_RAX] != UINT64_C(0x1122334455667788)) {
      _exit(33);
    }
  }
  g[REG_RIP] += n;
  ++events;
}
int main(void) {
  if (compare_faults()) return 10;
  struct sigaction action = {0};
  action.sa_sigaction = complete_system;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGILL, &action, 0) || sigaction(SIGSEGV, &action, 0)) return 11;
  for (carry = 0; carry <= (kind == 2); ++carry) {
    uint64_t expected = dead ? 0 : kind == 2 ? (uint64_t)carry :
      UINT64_C(0x1122334455667788) ^ UINT64_C(0x88776655ffffffff) ^ UINT64_C(0xfedcba98cafebabe);
    events = 0;
    uint64_t original = neverd_original();
    unsigned count = events;
    // OS-enabled UINTR may execute without a fault. Compare its real result;
    // controlled CF injection is qualified only on the faulting path.
    if (count == 0 && kind <= 2) expected = original;
    else if (count != 1) return 12;
    if (original != expected) return 13;
    events = 0;
    if (virtualization_test() != expected || events != count) return 14;
  }
  return 0;
}
)C";
  return Driver;
}
} // namespace

TEST(X86SystemExtensionsSource, FaultsInputsAndFlagResultsMatchEveryRoute) {
  for (const auto &E : systemExtensionEncodings(Arch::X64))
    for (bool NoOpt : {false, true})
      for (bool Dead : {false, true}) {
        if (Dead && E.Id != Intrinsic::X86TestUserInterrupt)
          continue;
        SCOPED_TRACE(E.Mnemonic);
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(Dead);
        size_t Offset;
        auto Image = image(Arch::X64, BinaryFormat::ELF,
                           systemExtensionFunction(E, Dead, Offset));
        compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                      false, false, systemExtensionDriver(Image, E, Dead), {},
                      8);
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86SystemExtensionsSource, RealCarrySurvivesEveryNativeObjectFormat) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool NoOpt : {false, true}) {
      const SystemEncoding E{
          {0xf3, 0x0f, 0x01, 0xed}, Intrinsic::X86TestUserInterrupt, "testui"};
      size_t Offset;
      auto Image =
          image(Arch::X64, Format, systemExtensionFunction(E, false, Offset));
      std::vector<uint8_t> Object;
      sourceRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, nullptr, nullptr,
                   {}, {}, nullptr, &Object, 8);
      EXPECT_NE(std::search(Object.begin(), Object.end(), E.Bytes.begin(),
                            E.Bytes.end()),
                Object.end());
    }
}

TEST(X86SystemExtensionsSource, MalformedOwnedAssemblyCannotLoseItsEffects) {
  const Intrinsic Ids[] = {Intrinsic::X86ClearUserInterrupt,
                           Intrinsic::X86SetUserInterrupt,
                           Intrinsic::X86TestUserInterrupt,
                           Intrinsic::X86SendUserInterrupt,
                           Intrinsic::X86LoadKernelGs,
                           Intrinsic::X86LoadKernelGsMemory,
                           Intrinsic::X86HistoryReset,
                           Intrinsic::X86InvalidateBroadcast,
                           Intrinsic::X86TlbSync};
  for (auto Id : Ids)
    for (unsigned Mutation = 0; Mutation < 7; ++Mutation) {
      SCOPED_TRACE(static_cast<unsigned>(Id));
      SCOPED_TRACE(Mutation);
      const auto P =
          x86SystemStateAsm(Id, Arch::X64, Id == Intrinsic::X86TlbSync ? 8 : 4,
                            NdMemoryAddressSpace::Default);
      ASSERT_TRUE(P);
      llvm::LLVMContext Context;
      llvm::Module Module("bounded-system-contract", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(Context);
      std::vector<llvm::Type *> Types;
      for (unsigned I = 0; I < P->InputBytes.size(); ++I)
        Types.push_back(isX86SystemStateAddressArgument(Id, I)
                            ? static_cast<llvm::Type *>(B.getPtrTy())
                            : B.getIntNTy(8 * P->InputBytes[I]));
      llvm::Type *Return =
          P->OutputBytes.empty() ? B.getVoidTy() : B.getInt8Ty();
      if (Mutation == 4)
        Return = B.getInt16Ty();
      auto *Signature = llvm::FunctionType::get(Return, Types, false);
      auto *Function = llvm::Function::Create(
          Signature, llvm::GlobalValue::ExternalLinkage, "effect", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
      std::vector<llvm::Value *> Values;
      for (auto &Arg : Function->args())
        Values.push_back(&Arg);
      auto Constraints = P->Constraints;
      if (Mutation == 4 && P->OutputBytes.empty())
        Constraints = "=r," + Constraints;
      if (Mutation == 1) {
        auto Pos = Constraints.find("~{memory}");
        if (Pos)
          --Pos;
        Constraints.erase(Pos);
      }
      auto *Asm = llvm::InlineAsm::get(
          Signature, P->Text + (Mutation == 6 ? "\n\tnop" : ""), Constraints,
          Mutation != 2);
      auto *Call = B.CreateCall(Asm, Values);
      if (Mutation == 3)
        Call->setDoesNotReturn();
      if (Mutation == 5)
        Call->setOnlyReadsMemory();
      if (Return->isVoidTy())
        B.CreateRetVoid();
      else
        B.CreateRet(Call);
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.EmitIncludes = false;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      if (Mutation == 0)
        EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Text;
      else
        EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                     std::invalid_argument);
    }
}

namespace {
std::vector<uint8_t> sgxFunction(Arch A, bool Supervisor, bool Dead,
                                 size_t &Offset) {
  const bool Wide = A == Arch::X64;
  std::vector<uint8_t> B = {0x53}; // preserve the ABI's rBX
  auto Move = [&](uint8_t Opcode, uint64_t Value) {
    if (Wide)
      B.push_back(0x48);
    B.push_back(Opcode);
    for (unsigned I = 0; I < (Wide ? 8u : 4u); ++I)
      B.push_back(Value >> (8 * I));
  };
  if (Wide)
    B.insert(B.end(), {0x48, 0x89, 0xf8}); // dynamic leaf from rDI
  else
    B.insert(B.end(), {0x8b, 0x44, 0x24, 0x08}); // cdecl leaf
  Move(0xbb, UINT64_C(0x1122334455667788));
  Move(0xb9, UINT64_C(0x2233445566778899));
  Move(0xba, UINT64_C(0x33445566778899aa));
  // The original flags are OF/SF/AF/PF/CF, with ZF clear.
  B.insert(B.end(),
           {0x50, 0xb8, 0xff, 0xff, 0xff, 0x7f, 0x83, 0xc0, 0x01, 0xf9, 0x58});
  Offset = B.size();
  B.insert(B.end(),
           {0x0f, 0x01, static_cast<uint8_t>(Supervisor ? 0xcf : 0xc0)});
  if (Dead) {
    if (Wide)
      B.push_back(0x48);
    B.insert(B.end(), {0x31, 0xc0});
  } else {
    // Capture before arithmetic consumes the instruction's flags. rSI is
    // saved below in the i386 fixture, where it is callee-saved.
    if (Wide)
      B.insert(B.end(), {0x9c, 0x41, 0x58, 0x49, 0x81, 0xe0, 0xd5, 0x08,
                         0,    0,    0x48, 0x31, 0xd8, 0x48, 0x31, 0xc8,
                         0x48, 0x31, 0xd0, 0x4c, 0x31, 0xc0});
    else
      B.insert(B.end(), {0x56, 0x9c, 0x5e, 0x81, 0xe6, 0xd5, 0x08, 0, 0, 0x31,
                         0xd8, 0x31, 0xc8, 0x31, 0xd0, 0x31, 0xf0, 0x5e});
  }
  B.insert(B.end(), {0x5b, 0xc3});
  return B;
}

std::string sgxDriver(const BinaryImage &Image, bool Supervisor, bool Dead) {
  std::string D = faultDriver(Image);
  for (const char *Name : {"virtualization_test", "neverd_original"}) {
    const std::string Old = std::string("extern void ") + Name + "(void);";
    D.replace(D.find(Old), Old.size(),
              std::string("extern unsigned long long ") + Name +
                  "(unsigned long long);");
  }
  D.replace(D.find("int main(void)"), 14, "int compare_faults(void)");
  for (const char *Name : {"virtualization_test", "neverd_original"}) {
    const std::string Old = std::string("observe(") + Name;
    D.replace(D.find(Old), Old.size(),
              std::string("observe((void (*)(void))") + Name);
  }
  D = "#define _GNU_SOURCE\n#include <stdint.h>\n#include <ucontext.h>\n" + D;
  llvm::raw_string_ostream OS(D);
  OS << "\nstatic const int supervisor = " << Supervisor << ", dead = " << Dead
     << ";\n";
  OS << R"C(
static volatile sig_atomic_t events, completion;
static uint64_t leaf_input;
static int preserves(unsigned leaf) {
  return supervisor && (leaf == 0 || leaf == 1 || leaf == 6 || leaf == 10 || leaf == 13);
}
static void complete_sgx(int signal, siginfo_t *info, void *context) {
  (void)signal; (void)info;
  greg_t *g = ((ucontext_t *)context)->uc_mcontext.gregs;
  const unsigned char *ip = (const unsigned char *)(uintptr_t)g[REG_RIP];
  if (ip[0] != 0x0f || ip[1] != 1 || ip[2] != (supervisor ? 0xcf : 0xc0)) _exit(21);
  unsigned leaf = (uint32_t)leaf_input;
  int b_used = supervisor ? (leaf <= 19 && leaf != 3 && leaf != 9 &&
                              leaf != 12 && leaf != 17) : leaf < 2;
  int c_used = !supervisor || leaf <= 19;
  int d_used = supervisor ? (leaf == 2 || leaf == 7 || leaf == 8 ||
                              leaf == 11 || leaf == 18 || leaf == 19) : leaf == 2;
  if ((uint64_t)g[REG_RAX] != leaf_input ||
      (b_used && (uint64_t)g[REG_RBX] != UINT64_C(0x1122334455667788)) ||
      (c_used && (uint64_t)g[REG_RCX] != UINT64_C(0x2233445566778899)) ||
      (d_used && (uint64_t)g[REG_RDX] != UINT64_C(0x33445566778899aa))) _exit(22);
  g[REG_RAX] = UINT64_C(0xfedcba9876543210);
  if (supervisor && (uint32_t)leaf_input == 4 && !(completion & 2))
    g[REG_RBX] = UINT64_C(0xabcddcba11223344);
  if (!preserves((uint32_t)leaf_input))
    g[REG_EFL] = (g[REG_EFL] & ~(greg_t)0x8d5) |
                (completion & 1) | ((completion >> 1) << 6);
  g[REG_RIP] += 3;
  ++events;
}
int main(void) {
  if (compare_faults()) return 10;
  struct sigaction action = {0};
  action.sa_sigaction = complete_sgx;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGILL, &action, 0) || sigaction(SIGSEGV, &action, 0)) return 11;
  for (unsigned leaf = 0; leaf <= (supervisor ? 24u : 2u); ++leaf) {
    if (supervisor && leaf > 19 && leaf != 24) continue;
    leaf_input = UINT64_C(0x9876543200000000) | leaf;
    for (completion = 0; completion < 4; ++completion) {
      uint64_t flags = preserves(leaf) ? 0x895 :
          (unsigned)(completion & 1) | ((unsigned)(completion >> 1) << 6);
      uint64_t bx = supervisor && leaf == 4 && !(completion & 2) ? UINT64_C(0xabcddcba11223344) :
                                               UINT64_C(0x1122334455667788);
      uint64_t expected = dead ? 0 : UINT64_C(0xfedcba9876543210) ^ bx ^
          UINT64_C(0x2233445566778899) ^ UINT64_C(0x33445566778899aa) ^ flags;
      events = 0;
      if (neverd_original(leaf_input) != expected || events != 1) return 12;
      events = 0;
      if (virtualization_test(leaf_input) != expected || events != 1) return 13;
    }
  }
  return 0;
}
)C";
  return D;
}
} // namespace

TEST(X86SgxSource, DynamicLeavesRetainRegistersFlagsFaultsAndDeadEffects) {
  for (bool Supervisor : {false, true})
    for (bool NoOpt : {false, true})
      for (bool Dead : {false, true}) {
        SCOPED_TRACE(Supervisor);
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(Dead);
        size_t Offset;
        auto I = image(Arch::X64, BinaryFormat::ELF,
                       sgxFunction(Arch::X64, Supervisor, Dead, Offset));
        const std::vector<uint8_t> Encoding = {
            0x0f, 0x01, static_cast<uint8_t>(Supervisor ? 0xcf : 0xc0)};
        compileRoutes(I, NoOpt, Entry + Offset, Supervisor ? "encls" : "enclv",
                      std::nullopt, false, false,
                      sgxDriver(I, Supervisor, Dead), Encoding, 8);
      }
}

TEST(X86SgxSource, BothWordSizesRetainCompletionAcrossNativeObjectFormats) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Supervisor : {false, true})
        for (bool NoOpt : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Supervisor);
          SCOPED_TRACE(NoOpt);
          size_t Offset;
          auto I = image(A, Format, sgxFunction(A, Supervisor, false, Offset));
          // The x64 COFF ABI's first parameter is RCX rather than RDI.
          if (A == Arch::X64 && Format == BinaryFormat::COFF)
            I.Segments.front().Data[3] = 0xc8;
          compileRoutes(I, NoOpt, Entry + Offset,
                        Supervisor ? "encls" : "enclv", std::nullopt, false,
                        false, {}, {}, A == Arch::X64 ? 8 : 4, true);
        }
}

TEST(X86SgxSource, MalformedAssemblyCannotDropRegistersOrEffects) {
  for (auto A : {Arch::X86, Arch::X64})
    for (auto Id : {Intrinsic::X86Encls, Intrinsic::X86Enclv})
      for (unsigned Mutation = 0; Mutation < 8; ++Mutation) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Id));
        SCOPED_TRACE(Mutation);
        const auto P = x86SgxAsm(Id, A);
        ASSERT_TRUE(P);
        llvm::LLVMContext Context;
        llvm::Module M("sgx-contract", Context);
        M.setDataLayout(A == Arch::X64 ? "e-p:64:64" : "e-p:32:32");
        llvm::IRBuilder<> B(Context);
        auto *Word = B.getIntNTy(P->WordBytes * 8);
        auto *Return = llvm::StructType::get(
            Context, {Word, Word, B.getIntNTy(Mutation == 4 ? 32 : 16)});
        std::vector<llvm::Type *> Types(4, Word);
        if (Mutation == 7)
          Types[3] = B.getInt16Ty();
        auto *Signature = llvm::FunctionType::get(Return, Types, false);
        auto *F = llvm::Function::Create(
            Signature, llvm::GlobalValue::ExternalLinkage, "effect", M);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
        std::vector<llvm::Value *> Values;
        for (auto &V : F->args())
          Values.push_back(&V);
        auto Constraints = P->Constraints;
        if (Mutation == 1)
          Constraints.erase(Constraints.find(",~{memory}"));
        auto *Asm = llvm::InlineAsm::get(
            Signature, P->Text + (Mutation == 6 ? "\n\tnop" : ""), Constraints,
            Mutation != 2);
        auto *Call = B.CreateCall(Asm, Values);
        if (Mutation == 3)
          Call->setDoesNotReturn();
        if (Mutation == 5)
          Call->setOnlyReadsMemory();
        B.CreateRet(Call);
        CEmitterOptions O;
        O.TheArch = A;
        O.EmitIncludes = false;
        std::string Text;
        llvm::raw_string_ostream OS(Text);
        if (!Mutation)
          EXPECT_TRUE(LLVMCEmitter().emit(M, OS, O)) << Text;
        else
          EXPECT_THROW(LLVMCEmitter().emit(M, OS, O), std::invalid_argument);
      }
}

TEST(X86SgxSource, NeverCCompletionMatchesOriginalRegistersAndFlags) {
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  for (bool Supervisor : {false, true})
    for (bool NoOpt : {false, true})
      for (bool Dead : {false, true}) {
        SCOPED_TRACE(Supervisor);
        SCOPED_TRACE(NoOpt);
        SCOPED_TRACE(Dead);
        size_t Offset;
        auto Image = image(Arch::X64, BinaryFormat::ELF,
                           sgxFunction(Arch::X64, Supervisor, Dead, Offset));
        const std::vector<uint8_t> Encoding = {
            0x0f, 0x01, static_cast<uint8_t>(Supervisor ? 0xcf : 0xc0)};
        compileRoutes(Image, NoOpt, Entry + Offset,
                      Supervisor ? "encls" : "enclv", std::nullopt, false,
                      false, sgxDriver(Image, Supervisor, Dead), Encoding, 8,
                      false, Compiler);
        if (::testing::Test::HasFailure())
          return;
      }
}

TEST(X86SgxSource, NativeContractsRejectLostEffectsAndMode) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.encls"))
    GTEST_SKIP() << "native SGX completion requires the qualified fork";
  for (const auto A : {Arch::X86, Arch::X64})
    for (const auto Id : {Intrinsic::X86Encls, Intrinsic::X86Enclv})
      for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Id));
        SCOPED_TRACE(Mutation);
        llvm::LLVMContext Context;
        llvm::Module Module("sgx-native-contract", Context);
        llvm::IRBuilder<> B(Context);
        const auto ID =
            llvm::Intrinsic::lookupIntrinsicID(x86SgxNativeName(Id, A));
        auto *F = llvm::Intrinsic::getOrInsertDeclaration(&Module, ID);
        auto *Owner = llvm::Function::Create(
            llvm::FunctionType::get(B.getVoidTy(), false),
            llvm::GlobalValue::ExternalLinkage, "owner", Module);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Owner));
        auto *Word = A == Arch::X64 ? B.getInt64Ty() : B.getInt32Ty();
        auto *Call = B.CreateCall(
            F, std::vector<llvm::Value *>(4, llvm::ConstantInt::get(Word, 0)));
        if (Mutation == 1)
          Call->setOnlyReadsMemory();
        if (Mutation == 2)
          Call->setOnlyWritesMemory();
        if (Mutation == 3)
          Call->setDoesNotReturn();
        if (Mutation == 4)
          Call->setArgOperand(0, B.getInt16(0));
        if (Mutation == 6)
          llvm::BasicBlock::Create(Context, "definition", F);
        const auto Mode =
            Mutation == 5 ? (A == Arch::X64 ? Arch::X86 : Arch::X64) : A;
        const std::vector<std::string> Arguments(4, "input");
        if (Mutation)
          EXPECT_THROW(renderX86SgxCall(Mode, *Call, {}, false, Arguments),
                       std::invalid_argument);
        else
          EXPECT_TRUE(renderX86SgxCall(Mode, *Call, {}, false, Arguments));
      }
}

TEST(X86SgxSource, NeverCCompilesNativeCompletionAndCombinedAmxFeatures) {
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-sgx-native-c", Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool Supervisor : {false, true})
      for (bool Dead : {false, true})
        for (bool NoOpt : {false, true})
          for (bool Amx : {false, true}) {
            SCOPED_TRACE(static_cast<unsigned>(Format));
            SCOPED_TRACE(Supervisor);
            SCOPED_TRACE(Dead);
            SCOPED_TRACE(NoOpt);
            SCOPED_TRACE(Amx);
            size_t Offset;
            auto Bytes = sgxFunction(Arch::X64, Supervisor, Dead, Offset);
            if (Format == BinaryFormat::COFF)
              Bytes[3] = 0xc8;
            if (Amx) {
              const auto &Zero = amxEncodings()[3].Bytes;
              Bytes.insert(Bytes.begin() + Offset + 3, Zero.begin(),
                           Zero.end());
            }
            auto Image = image(Arch::X64, Format, Bytes);
            std::string High, LLVM, Native;
            sourceRoutes(Image, NoOpt, Entry + Offset, {}, &High, &LLVM, {}, {},
                         &Native);
            if (::testing::Test::HasFailure())
              return;
            const auto Name = x86SgxNativeName(Supervisor ? Intrinsic::X86Encls
                                                          : Intrinsic::X86Enclv,
                                               Arch::X64);
            if (llvm::Intrinsic::lookupIntrinsicID(Name)) {
              EXPECT_NE(Native.find("@" + Name + "("), std::string::npos)
                  << Native;
              // The fixture also owns a separate PUSHF snapshot. Check the
              // migrated SGX boundary without discarding that flag effect.
              EXPECT_EQ(Native.find("asm sideeffect \"encls"),
                        std::string::npos)
                  << Native;
              EXPECT_EQ(Native.find("asm sideeffect \"enclv"),
                        std::string::npos)
                  << Native;
              if (Amx)
                EXPECT_EQ(Native.find("asm sideeffect \"# neverd AMX"),
                          std::string::npos)
                    << Native;
            }
            for (const auto &Source : {High, LLVM}) {
              compileNativeC(Compiler, Directory, Format, Source, Name, Cases,
                             std::nullopt, true);
              if (::testing::Test::HasFailure())
                return;
            }
          }
  EXPECT_EQ(Cases, 192u);
  RecordProperty("sgx_native_c_ir_and_object_compilations", Cases);
}

TEST(X86SgxSource, UnusedLeafRegistersDoNotBecomeParametersOrTraps) {
  for (const auto A : {Arch::X86, Arch::X64})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(NoOpt);
      auto I = image(A, BinaryFormat::ELF,
                     {0xb8, 0x18, 0, 0, 0, 0x0f, 0x01, 0xcf, 0xc3});
      std::string High, LLVM;
      sourceRoutes(I, NoOpt, Entry + 5, "encls", &High, &LLVM);
      EXPECT_EQ(High.find("unknown register"), std::string::npos) << High;
      EXPECT_EQ(High.find("arg0"), std::string::npos) << High;
      EXPECT_EQ(LLVM.find("__builtin_trap"), std::string::npos) << LLVM;
      compileRoutes(I, NoOpt, Entry + 5, "encls", std::nullopt, false,
                    A == Arch::X64);
    }
}

namespace {
std::vector<uint8_t> segmentedBlockFunction(unsigned Kind, unsigned Segment,
                                            bool Address16, size_t &Offset) {
  // Two cdecl scalar offsets. Preserve callee-saved ESI/EDI and keep the flag
  // result observable without a synthetic pointer dereference in the fixture.
  std::vector<uint8_t> Bytes = {0x56, 0x57, 0x8b, 0x74, 0x24, 0x0c, 0x8b,
                                0x7c, 0x24, 0x10, 0xb8, 0,    0,    0,
                                0,    0x83, 0xc0, 0,    0xf9};
  Offset = Bytes.size();
  const uint8_t Segments[] = {0x26, 0x2e, 0x36, 0x3e, 0x64, 0x65};
  Bytes.push_back(Segments[Segment]);
  if (Address16)
    Bytes.push_back(0x67);
  Bytes.insert(Bytes.end(), {uint8_t(Kind == 0   ? 0x66
                                     : Kind == 1 ? 0xf2
                                                 : 0xf3),
                             0x0f, 0x38, 0xf8, uint8_t(Address16 ? 0x3c : 0x3e),
                             0x9f, 0x0f, 0xb6, 0xc4, 0x5f, 0x5e, 0xc3});
  return Bytes;
}

std::string segmentedBlockDriver(const BinaryImage &Image, unsigned Kind,
                                 unsigned Segment, bool Address16) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  OS << "#define KIND " << Kind << "\n#define SEGMENT " << Segment
     << "\n#define ADDRESS16 " << unsigned(Address16) << "\n";
  OS << R"C(
extern unsigned virtualization_test(unsigned, unsigned);
extern unsigned neverd_original(unsigned, unsigned);
static unsigned char source[256] __attribute__((aligned(64)));
static unsigned char destination[256] __attribute__((aligned(64)));
static unsigned char expected[256];
static int sys(int n, unsigned a, unsigned b, unsigned c) {
  int r;
  __asm__ volatile("int $0x80" : "=a"(r) : "0"(n), "b"(a), "c"(b), "d"(c) : "memory", "cc");
  return r;
}
static void done(int code) {
  sys(1, code, 0, 0);
  __builtin_unreachable();
}
struct descriptor { unsigned entry, base, limit, flags; };
static unsigned invoke(unsigned (*fn)(unsigned, unsigned), int mode) {
  struct descriptor es = {0, (unsigned)destination, mode == 1 ? 63u : 255u,
                           mode == 2 ? 0x49u : 0x41u};
  struct descriptor fs = {1, (unsigned)source, mode == 4 ? 127u : 255u, 0x41};
  if (sys(123, 1, (unsigned)&es, sizeof(es)) ||
      sys(123, 1, (unsigned)&fs, sizeof(fs))) done(90);
  unsigned short oldes, oldfs;
  __asm__ volatile("movw %%es,%0; movw %%fs,%1" : "=r"(oldes), "=r"(oldfs));
  __asm__ volatile("movw %0,%%es; movw %1,%%fs" : : "r"((unsigned short)7), "r"((unsigned short)15) : "memory");
  unsigned src = SEGMENT == 3 ? (unsigned)(source + 128) : 128;
  unsigned dst = mode == 3 ? 65 : 64;
  if (ADDRESS16) { src |= 0xa5a50000u; dst |= 0x5a5a0000u; }
  unsigned result = fn(src, dst);
  __asm__ volatile("sfence; movw %0,%%es; movw %1,%%fs" : : "r"(oldes), "r"(oldfs) : "memory");
  return result;
}
static void init(void) {
  for (unsigned i = 0; i != 256; ++i) {
    source[i] = (unsigned char)(i * 13 + 7);
    destination[i] = (unsigned char)(i * 17 + 5);
  }
}
static int status(unsigned (*fn)(unsigned, unsigned), int mode) {
  int pid = sys(2, 0, 0, 0);
  if (pid < 0) done(91);
  if (!pid) {
    sys(172, 4, 0, 0); // PR_SET_DUMPABLE=0: no host core collector.
    invoke(fn, mode);
    done(0);
  }
  int result = -1;
  if (sys(7, pid, (unsigned)&result, 0) != pid) done(92);
  return result;
}
void _start(void) {
  init();
  if (KIND == 0) {
    unsigned a = invoke(neverd_original, 0);
    for (unsigned i = 0; i != 256; ++i) expected[i] = destination[i];
    // Independent successful transaction check, beyond agreement of routes.
    for (unsigned i = 0; i != 64; ++i) {
      unsigned char value = SEGMENT == 0 ? (unsigned char)((128+i)*17+5) : source[128+i];
      if (destination[64+i] != value) done(11);
    }
    init();
    unsigned b = invoke(virtualization_test, 0);
    if (a != 0x47 || b != a) done(12);
    for (unsigned i = 0; i != 256; ++i)
      if (destination[i] != expected[i]) done(13);
  }
  for (int mode = KIND ? 0 : 1; mode != 5; ++mode) {
    if (mode == 4 && SEGMENT != 4) continue;
    int a = status(neverd_original, mode);
    int b = status(virtualization_test, mode);
    if ((a & 127) == 0 || a != b) done(20 + mode);
  }
  done(0);
}
__asm__(".text\n.globl neverd_original\nneverd_original:\n"
)C";
  for (uint8_t Byte : Image.Segments.front().Data)
    OS << "\".byte " << unsigned(Byte) << "\\n\"\n";
  OS << ");\n";
  return Text;
}
} // namespace

TEST(X86SegmentedBlockSource, AllSegmentsAndWidthsCompileAcrossNativeFormats) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (unsigned Kind = 0; Kind != 3; ++Kind)
      for (unsigned Segment = 0; Segment != 6; ++Segment)
        for (bool Address16 : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Kind);
          SCOPED_TRACE(Segment);
          SCOPED_TRACE(Address16);
          size_t Offset;
          auto Image =
              image(Arch::X86, Format,
                    segmentedBlockFunction(Kind, Segment, Address16, Offset));
          compileRoutes(Image, false, Entry + Offset,
                        Kind == 0   ? "movdir64b"
                        : Kind == 1 ? "enqcmd"
                                    : "enqcmds",
                        {}, false, false, {}, {}, 4, true);
          if (::testing::Test::HasFailure())
            return;
        }
}

TEST(X86SegmentedBlockSource,
     NonflatSegmentsAndNativeFaultsMatchOriginalBytes) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "Requires Linux i386 compatibility execution";
#else
  const auto Features = llvm::sys::getHostCPUFeatures();
  if (!Features.lookup("movdir64b"))
    GTEST_SKIP() << "MOVDIR64B is unavailable";
  for (unsigned Kind = 0; Kind != 3; ++Kind)
    for (unsigned Segment : {0, 3, 4})
      for (bool Address16 : {false, true})
        for (bool NoOpt : {false, true}) {
          if (Segment == 3 && Address16)
            continue; // DS is the process flat segment.
          SCOPED_TRACE(Kind);
          SCOPED_TRACE(Segment);
          SCOPED_TRACE(Address16);
          SCOPED_TRACE(NoOpt);
          size_t Offset;
          auto Image =
              image(Arch::X86, BinaryFormat::ELF,
                    segmentedBlockFunction(Kind, Segment, Address16, Offset));
          const auto Driver =
              segmentedBlockDriver(Image, Kind, Segment, Address16);
          compileRoutes(Image, NoOpt, Entry + Offset,
                        Kind == 0   ? "movdir64b"
                        : Kind == 1 ? "enqcmd"
                                    : "enqcmds",
                        {}, false, false, Driver, {}, 4);
          if (::testing::Test::HasFailure())
            return;
        }
#endif
}

TEST(X86SegmentedBlockSource, MalformedAssemblyCannotEraseSegmentOrEffects) {
  for (unsigned Kind = 0; Kind != 3; ++Kind) {
    const auto Selector = x86SegmentedBlockSelector(
        static_cast<X86SegmentedBlockKind>(Kind), X86BlockSegment::FS, true);
    const auto P =
        x86SystemStateAsm(Intrinsic::X86SegmentedBlockMemory, Arch::X86, 0,
                          NdMemoryAddressSpace::Default, Selector);
    ASSERT_TRUE(P);
    for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
      SCOPED_TRACE(Kind);
      SCOPED_TRACE(Mutation);
      llvm::LLVMContext Context;
      llvm::Module Module("segmented", Context);
      llvm::IRBuilder<> B(Context);
      auto *Result = Kind ? B.getInt8Ty() : B.getVoidTy();
      auto *Type = llvm::FunctionType::get(
          Result, {B.getInt32Ty(), B.getInt32Ty()}, false);
      auto *Function = llvm::Function::Create(
          Type, llvm::GlobalValue::ExternalLinkage, "test", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
      auto Text = P->Text;
      auto Constraints = P->Constraints;
      if (Mutation == 1)
        Constraints.erase(Constraints.find(",~{memory}"));
      if (Mutation == 2)
        Text.replace(Text.find("%fs:"), 4, "%ds:");
      // DS is also a valid segment. Breaking the declared width/constraints
      // instead of merely choosing another valid transaction must fail.
      if (Mutation == 2)
        Constraints.replace(Constraints.find("{si}"), 4, "r");
      if (Mutation == 3)
        Text.erase(Text.find("%fs:"), 4);
      auto *Asm = llvm::InlineAsm::get(
          Type, Text, Constraints, Mutation != 4, Mutation == 5,
          Mutation == 6 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
      auto *Call =
          B.CreateCall(Asm, {Function->getArg(0), Function->getArg(1)});
      if (Mutation == 7)
        Call->setOnlyReadsMemory();
      if (Mutation == 8)
        Call->setDoesNotReturn();
      if (Kind)
        B.CreateRet(Call);
      else
        B.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Arch::X86;
      Options.EmitIncludes = false;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      if (!Mutation)
        EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Source;
      else
        EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                     std::invalid_argument);
    }
  }
}

TEST(X86SegmentedBlockSource, ImageShapedOffsetsRemainNumeric) {
  for (bool NoOpt : {false, true}) {
    // The offset equals this image's named entry. It belongs to DS/ES, so
    // neither operand may become the address of the replacement C function.
    std::vector<uint8_t> Bytes = {
        0x57, 0xbf, 0x00, 0x10, 0,    0,    0xb8, 0,    0,    0,    0,
        0x83, 0xc0, 0,    0xf9, 0x3e, 0x66, 0x0f, 0x38, 0xf8, 0x3d, 0,
        0x10, 0,    0,    0x9f, 0x0f, 0xb6, 0xc4, 0x5f, 0xc3};
    auto Image = image(Arch::X86, BinaryFormat::ELF, Bytes);
    std::string High, LLVM, Native;
    sourceRoutes(Image, NoOpt, Entry + 15, "movdir64b", &High, &LLVM, {}, {},
                 &Native);
    if (::testing::Test::HasFailure())
      return;
    for (const auto *S : {&High, &LLVM}) {
      const auto Start = S->find("__asm__ volatile");
      ASSERT_NE(Start, std::string::npos);
      const auto End = S->find(';', Start);
      EXPECT_EQ(S->substr(Start, End - Start).find("virtualization_test"),
                std::string::npos)
          << *S;
    }
    EXPECT_EQ(Native.find("ptrtoint (ptr @virtualization_test"),
              std::string::npos)
        << Native;
    compileRoutes(Image, NoOpt, Entry + 15, "movdir64b");
    if (::testing::Test::HasFailure())
      return;
  }
}

namespace {
std::vector<uint8_t> amxFunction(const AmxEncoding &E, size_t &Offset) {
  // A zero palette is a valid LDTILECFG input. Stack storage also makes
  // STTILECFG independent of the test process's ambient address layout.
  std::vector<uint8_t> Bytes = {0x48, 0x83, 0xec, 0x40};
  for (unsigned I = 0; I != 8; ++I)
    Bytes.insert(Bytes.end(), {0x48, 0xc7, 0x44, 0x24,
                               static_cast<uint8_t>(8 * I), 0, 0, 0, 0});
  const bool Row = E.Kind >= 22;
  Bytes.insert(Bytes.end(), {0xb8, 0, 0, 0, 0, 0xb9, 0x40, 0, 0, 0});
  if (!Row)
    Bytes.insert(Bytes.end(), {0x48, 0x89, 0xe0}); // mov rax,rsp.
  if (llvm::StringRef(E.Assembly).contains("%r16d"))
    Bytes.insert(Bytes.end(), {0xd5, 0x10, 0xb8, 0, 0, 0, 0});
  Offset = Bytes.size();
  Bytes.insert(Bytes.end(), E.Bytes.begin(), E.Bytes.end());
  if (Row && llvm::StringRef(E.Assembly).contains("%zmm17"))
    Bytes.insert(Bytes.end(), {0x62, 0xe1, 0xfd, 0x08, 0x7e, 0xc8});
  else if (Row && llvm::StringRef(E.Assembly).contains("%zmm31"))
    Bytes.insert(Bytes.end(), {0x62, 0x61, 0xfd, 0x08, 0x7e, 0xf8});
  else if (Row)
    Bytes.insert(Bytes.end(),
                 {0xc4, 0xe1, 0xf9, 0x7e, 0xc0}); // vmovq rax,xmm0.
  else
    Bytes.insert(Bytes.end(), {0xb8, 0, 0, 0, 0});
  Bytes.insert(Bytes.end(), {0x48, 0x83, 0xc4, 0x40, 0xc3});
  return Bytes;
}

std::string amxOutcomeDriver(const BinaryImage &Image) {
  // Compare completion as well as native exceptions: TILERELEASE and a zero
  // configuration can complete on AMX hardware even without tiled data use.
  std::string Source = R"C(
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>
extern uint64_t virtualization_test(void), neverd_original(void);
static int output;
static void fault(int signal, siginfo_t *info, void *context) {
  (void)context;
  uint64_t result[3] = {(unsigned)signal, (unsigned)info->si_code, 0};
  _exit(write(output, result, sizeof(result)) != sizeof(result));
}
static int observe(uint64_t (*fn)(void), uint64_t result[3]) {
  int pipefd[2];
  if (pipe(pipefd)) return 1;
  pid_t child = fork();
  if (child < 0) return 2;
  if (!child) {
    close(pipefd[0]); output = pipefd[1];
    struct sigaction sa = {0};
    sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGILL, &sa, 0) || sigaction(SIGSEGV, &sa, 0) ||
        sigaction(SIGBUS, &sa, 0)) _exit(3);
    uint64_t completed[3] = {0, 0, fn()};
    _exit(write(output, completed, sizeof(completed)) != sizeof(completed));
  }
  close(pipefd[1]);
  long bytes = read(pipefd[0], result, 3 * sizeof(uint64_t));
  close(pipefd[0]);
  int status;
  if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
      WEXITSTATUS(status) || bytes != 3 * sizeof(uint64_t)) return 4;
  return 0;
}
int main(void) {
  uint64_t expected[3], actual[3];
  if (observe(neverd_original, expected) ||
      observe(virtualization_test, actual)) return 1;
  return expected[0] != actual[0] || expected[1] != actual[1] ||
         expected[2] != actual[2];
}
__asm__(".text\n.globl neverd_original\nneverd_original:\n"
)C";
  for (const auto Byte : Image.Segments.front().Data)
    Source += "\".byte " + std::to_string(Byte) + "\\n\"\n";
  return Source + ");\n";
}

class X86AmxEncodingSource : public testing::TestWithParam<size_t> {};
} // namespace

TEST_P(X86AmxEncodingSource, EveryRouteCompilesAcrossNativeFormats) {
  const auto &E = amxEncodings()[GetParam()];
  // Apple's assembler lags the newest AMX instructions the C spells.
  if (!neverd::test::compilerAccepts(NEVERD_TEST_CLANG, "s",
                                     std::string(E.Assembly) + "\n",
                                     {"--target=x86_64-unknown-linux-gnu"}))
    GTEST_SKIP() << "this Clang's assembler lacks " << E.Assembly;
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(E.Assembly);
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(NoOpt);
      size_t Offset;
      auto Image = image(Arch::X64, Format, amxFunction(E, Offset));
      const bool FixedBank =
          E.Kind == 2 || E.Kind == 3 || (E.Kind >= 9 && E.Kind < 22);
      compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt,
                    false, false, {},
                    FixedBank ? E.Bytes : std::vector<uint8_t>{}, 0, true);
      if (::testing::Test::HasFailure())
        return;
    }
}

TEST(X86AmxSource, NativeContractsRejectLostEffectsAndControls) {
  if (!llvm::Intrinsic::lookupIntrinsicID("llvm.x86.ldtilecfg.address"))
    GTEST_SKIP() << "linked SDK predates explicit AMX controls";
  for (unsigned K = 0; K != unsigned(X86AmxOp::Count); ++K)
    for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
      SCOPED_TRACE(K);
      SCOPED_TRACE(Mutation);
      const auto Kind = X86AmxOp(K);
      uint32_t D = X86AmxStateVersion | K;
      if (x86AmxIsCompute(Kind))
        D |= (1u << 8) | (2u << 11);
      llvm::LLVMContext Context;
      llvm::Module Module("amx-native", Context);
      llvm::IRBuilder<> B(Context);
      const auto ID = llvm::Intrinsic::lookupIntrinsicID("llvm.x86." +
                                                         x86AmxNativeSuffix(D));
      ASSERT_NE(ID, 0u);
      auto *F = llvm::Intrinsic::getOrInsertDeclaration(&Module, ID);
      auto *Owner = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), {B.getInt32Ty()}, false),
          llvm::GlobalValue::ExternalLinkage, "test", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Owner));
      std::vector<llvm::Value *> Values;
      for (auto *T : F->getFunctionType()->params())
        Values.push_back(llvm::Constant::getNullValue(T));
      if (x86AmxIsCompute(Kind)) {
        Values[1] = B.getInt8(1);
        Values[2] = B.getInt8(2);
      }
      const unsigned Width = x86AmxIsTileMemory(Kind) ? 3 : 1;
      if (x86AmxIsMemory(Kind))
        Values[Width] = B.getInt32(64);
      auto *Call = B.CreateCall(F, Values);
      bool Invalid = Mutation >= 1 && Mutation <= 3;
      if (Mutation == 1)
        Call->setOnlyReadsMemory();
      if (Mutation == 2)
        Call->setOnlyWritesMemory();
      if (Mutation == 3)
        Call->setDoesNotReturn();
      if (Mutation >= 4 && x86AmxIsMemory(Kind)) {
        Invalid = true;
        if (Mutation == 4)
          Call->setArgOperand(Width, B.getInt32(16));
        if (Mutation == 5)
          Call->setArgOperand(Width + 1, B.getInt32(1));
        if (Mutation == 6)
          Call->setArgOperand(Width + 2, B.getInt32(2));
        if (Mutation == 7)
          Call->setArgOperand(Width, Owner->getArg(0));
      } else if (Mutation >= 4 && x86AmxIsRow(Kind)) {
        Invalid = true;
        if (Mutation == 4)
          Call->setArgOperand(0, B.getInt8(8));
        else if (Mutation == 5)
          Call->setArgOperand(2, B.getInt32(2));
        else
          Call->setArgOperand(2, Owner->getArg(0));
      } else if (Mutation >= 4 && x86AmxIsCompute(Kind)) {
        Invalid = true;
        Call->setArgOperand(1, B.getInt8(Mutation == 4 ? 8 : 0));
      }
      const auto Args = std::vector<std::string>(Values.size(), "input");
      if (Invalid)
        EXPECT_THROW(renderX86AmxCall(Arch::X64, *Call, Args),
                     std::invalid_argument);
      else
        EXPECT_TRUE(renderX86AmxCall(Arch::X64, *Call, Args));
    }
}

TEST(X86AmxSource, NeverCCompilesBothRoutesWithoutAssembly) {
  const char *Compiler = std::getenv("NEVERD_TEST_NEVERC");
  if (!Compiler || !llvm::sys::fs::exists(Compiler))
    GTEST_SKIP() << "set NEVERD_TEST_NEVERC to the qualified NeverC compiler";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-amx-native-c", Directory));
  const auto Cleanup = llvm::scope_exit(
      [&] { (void)llvm::sys::fs::remove_directories(Directory); });
  unsigned Cases = 0;
  for (const auto &E : amxEncodings())
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool NoOpt : {false, true}) {
        SCOPED_TRACE(E.Assembly);
        SCOPED_TRACE(static_cast<unsigned>(Format));
        size_t Offset;
        auto Image = image(Arch::X64, Format, amxFunction(E, Offset));
        std::string High, LLVM, Native;
        sourceRoutes(Image, NoOpt, Entry + Offset, {}, &High, &LLVM, {}, {},
                     &Native);
        if (::testing::Test::HasFailure())
          return;
        uint32_t D = X86AmxStateVersion | E.Kind;
        if (x86AmxIsCompute(X86AmxOp(E.Kind)))
          D |= (1u << 8) | (2u << 11);
        if (x86AmxIsRow(X86AmxOp(E.Kind)) &&
            llvm::StringRef(E.Assembly).contains('$'))
          D |= X86AmxImmediateRow;
        const auto Name = "llvm.x86." + x86AmxNativeSuffix(D);
        if (llvm::Intrinsic::lookupIntrinsicID("llvm.x86.ldtilecfg.address")) {
          EXPECT_NE(Native.find("@" + Name + "("), std::string::npos) << Native;
          EXPECT_EQ(Native.find(" asm "), std::string::npos) << Native;
        }
        for (const auto &Source : {High, LLVM}) {
          compileNativeC(Compiler, Directory, Format, Source, Name, Cases,
                         std::nullopt, true);
          if (::testing::Test::HasFailure())
            return;
        }
      }
  EXPECT_EQ(Cases, amxEncodings().size() * 24);
  RecordProperty("amx_native_c_compilations", Cases);
  RecordProperty("amx_native_c_object_compilations", Cases);
}

TEST_P(X86AmxEncodingSource, NativeCompletionAndFaultsMatchOriginalBytes) {
  const auto &E = amxEncodings()[GetParam()];
  for (bool NoOpt : {false, true}) {
    SCOPED_TRACE(E.Assembly);
    SCOPED_TRACE(NoOpt);
    size_t Offset;
    auto Image = image(Arch::X64, BinaryFormat::ELF, amxFunction(E, Offset));
    compileRoutes(Image, NoOpt, Entry + Offset, E.Mnemonic, std::nullopt, false,
                  false, amxOutcomeDriver(Image));
    if (::testing::Test::HasFailure())
      return;
  }
}

// Keep the format, optimization and native-fault checks together for each
// encoding without charging the entire growing matrix to one test deadline.
INSTANTIATE_TEST_SUITE_P(AmxEncodings, X86AmxEncodingSource,
                         testing::Range(size_t{0}, amxEncodings().size()),
                         [](const testing::TestParamInfo<size_t> &Info) {
                           return std::string(
                                      amxEncodings()[Info.param].Mnemonic) +
                                  "_" + std::to_string(Info.param);
                         });

TEST(X86AmxSource, MalformedAssemblyCannotDropBankMemoryOrFeatureEffects) {
  for (const auto Descriptor :
       {X86AmxStateVersion | unsigned(X86AmxOp::Release),
        X86AmxStateVersion | unsigned(X86AmxOp::Load) | X86AmxEvexMemory,
        X86AmxStateVersion | unsigned(X86AmxOp::MoveRow) | X86AmxImmediateRow,
        X86AmxStateVersion | unsigned(X86AmxOp::MoveRow) | X86AmxExtendedRow}) {
    const auto P = x86AmxAsm(Descriptor, NdMemoryAddressSpace::Default);
    ASSERT_TRUE(P);
    for (unsigned Mutation = 0; Mutation != 10; ++Mutation) {
      SCOPED_TRACE(Descriptor);
      SCOPED_TRACE(Mutation);
      llvm::LLVMContext Context;
      llvm::Module Module("amx", Context);
      llvm::IRBuilder<> B(Context);
      std::vector<llvm::Type *> Types;
      std::vector<llvm::Value *> Values;
      for (unsigned I = 0; I < P->InputBytes.size(); ++I) {
        llvm::Type *T = B.getIntNTy(8 * P->InputBytes[I]);
        if (P->Row && I == 0)
          T = B.getPtrTy();
        Types.push_back(T);
        Values.push_back(llvm::Constant::getNullValue(T));
      }
      auto *Type = llvm::FunctionType::get(B.getVoidTy(), Types, false);
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), false),
          llvm::GlobalValue::ExternalLinkage, "test", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
      auto Text = P->Text;
      auto Constraints = P->Constraints;
      if (Mutation == 1)
        Constraints.erase(Constraints.find(",~{memory}"));
      if (Mutation == 2)
        Constraints.erase(Constraints.find("~{tmm7}"), 8);
      if (Mutation == 3)
        Text += "\n\tnop";
      auto *Asm = llvm::InlineAsm::get(
          Type, Text, Constraints, Mutation != 4, Mutation == 5,
          Mutation == 6 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
      auto *Call = B.CreateCall(Asm, Values);
      if (Mutation == 7)
        Call->setOnlyReadsMemory();
      if (Mutation == 8)
        Call->setOnlyWritesMemory();
      if (Mutation == 9)
        Call->setDoesNotReturn();
      B.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.EmitIncludes = false;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      if (!Mutation)
        EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options)) << Source;
      else
        EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                     std::invalid_argument);
    }
  }
}

namespace {
std::vector<uint8_t> amxTransferFunction() {
  // SysV: config, source, byte stride, destination, completed config.
  // No explicit tile values cross the ordinary function ABI.
  return {0xc4, 0xe2, 0x78, 0x49, 0x07,       // ldtilecfg [rdi].
          0xc4, 0xe2, 0x7b, 0x4b, 0x04, 0x16, // tileloadd tmm0,[rsi+rdx].
          0xb8, 0x40, 0,    0,    0,          // stride for packed output.
          0xc4, 0xe2, 0x7a, 0x4b, 0x04, 0x01, // tilestored [rcx+rax],tmm0.
          0xc4, 0xc2, 0x79, 0x49, 0x00,       // sttilecfg [r8].
          0xc4, 0xe2, 0x78, 0x49, 0xc0, 0xc3};
}

std::string amxRestartDriver(const BinaryImage &Image, bool Execute) {
  std::string Source = R"C(
#define _GNU_SOURCE
#include <cpuid.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
typedef void (*transfer)(void *, void *, uint64_t, void *, void *);
extern void virtualization_test(void *, void *, uint64_t, void *, void *);
extern void neverd_original(void *, void *, uint64_t, void *, void *);
static unsigned char *source;
static unsigned page, config_offset, tile_offset;
static volatile sig_atomic_t faults;
static void resume(int signal, siginfo_t *info, void *context) {
  ucontext_t *uc = context;
  const unsigned char *state = (const unsigned char *)uc->uc_mcontext.fpregs;
  if (signal != SIGSEGV || info->si_addr != source + page || faults++)
    _exit(10);
  // Linux signal frames use standard XSAVE offsets, not compacted offsets.
  // Check the published length before reading either extension component.
  uint32_t magic, length;
  uint64_t present, compacted;
  memcpy(&magic, state + 464, 4); memcpy(&length, state + 480, 4);
  memcpy(&present, state + 512, 8); memcpy(&compacted, state + 520, 8);
  if (magic != 0x46505853 || length < tile_offset + 1024 ||
      (compacted >> 63) || (present & (3ULL << 17)) != (3ULL << 17) ||
      state[config_offset] != 1 || state[config_offset + 1] != 1)
    _exit(11);
  for (unsigned i = 0; i != 64; ++i)
    if (state[tile_offset + i] != source[i]) _exit(12);
  if (syscall(SYS_mprotect, source + page, page, PROT_READ | PROT_WRITE))
    _exit(13);
  // sigreturn restores TILECFG.start_row and TMM0; retry the same instruction.
}
static int check(transfer fn, int restart) {
  _Alignas(64) unsigned char config[64] = {0}, completed[64] = {0};
  unsigned char destination[128];
  memset(destination, 0xa5, sizeof(destination));
  config[0] = 1; config[16] = 64; config[48] = 2;
  faults = 0;
  if (mprotect(source + page, page, restart ? PROT_NONE : PROT_READ | PROT_WRITE))
    return 20;
  fn(config, source, page, destination, completed);
  if (faults != restart || memcmp(config, completed, 64)) return 21;
  if (memcmp(destination, source, 64) ||
      memcmp(destination + 64, source + page, 64)) return 22;
  return 0;
}
static int run(void) {
  if (syscall(SYS_arch_prctl, 0x1023, 18)) return 30;
  unsigned a, b, c, d;
  __cpuid_count(13, 17, a, b, c, d); config_offset = b;
  __cpuid_count(13, 18, a, b, c, d); tile_offset = b;
  page = (unsigned)sysconf(_SC_PAGESIZE);
  source = mmap(0, 2 * page, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (source == MAP_FAILED) return 31;
  for (unsigned i = 0; i != 64; ++i) {
    source[i] = (unsigned char)(3 * i + 7);
    source[page + i] = (unsigned char)(5 * i + 11);
  }
  struct sigaction sa = {0};
  sa.sa_sigaction = resume; sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGSEGV, &sa, 0)) return 32;
  for (int restart = 0; restart != 2; ++restart) {
    int status = check(neverd_original, restart);
    if (status) return status;
    status = check(virtualization_test, restart);
    if (status) return status;
  }
  return munmap(source, 2 * page) != 0;
}
)C";
  Source += Execute ? "int main(void) { return run(); }\n"
                    : "int main(void) { return 0; }\n";
  Source +=
      "__asm__(\".text\\n.globl neverd_original\\nneverd_original:\\n\"\n";
  for (const auto Byte : Image.Segments.front().Data)
    Source += "\".byte " + std::to_string(Byte) + "\\n\"\n";
  return Source + ");\n";
}
} // namespace

TEST(X86AmxSource, CompleteTransferSequenceAndRestartDriverCompile) {
  for (bool NoOpt : {false, true}) {
    auto Image = image(Arch::X64, BinaryFormat::ELF, amxTransferFunction());
    // Also compile/link the signal-context oracle on hosts without AMX.
    compileRoutes(Image, NoOpt, Entry + 5, "tileloadd", std::nullopt, false,
                  false, amxRestartDriver(Image, false));
    if (::testing::Test::HasFailure())
      return;
  }
}

TEST(X86AmxSource, NativeTileRowsAndFaultContinuationMatchOriginalBytes) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "AMX signal continuation requires Linux x86-64";
#else
  const auto Features = llvm::sys::getHostCPUFeatures();
  const auto Tile = Features.find("amx-tile");
  if (Tile == Features.end() || !Tile->second)
    GTEST_SKIP()
        << "Host does not provide AMX-TILE; native restart unqualified";
  for (bool NoOpt : {false, true}) {
    auto Image = image(Arch::X64, BinaryFormat::ELF, amxTransferFunction());
    compileRoutes(Image, NoOpt, Entry + 5, "tileloadd", std::nullopt, false,
                  false, amxRestartDriver(Image, true));
    if (::testing::Test::HasFailure())
      return;
  }
#endif
}

TEST(X86AmxSource, HighCRejectsMalformedBankOwnership) {
  for (unsigned Mutation = 0; Mutation != 10; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Call = HighExpr::makeCall(
        "x86_amx_state", 0,
        {HighExpr::makeConst(0, 8),
         HighExpr::makeConst(X86AmxStateVersion | unsigned(X86AmxOp::Release),
                             4)});
    Call->IntrinsicId = Intrinsic::X86AMXState;
    Call->Type = NdType::makeVoid();
    switch (Mutation) {
    case 1:
      Call->Operands[1]->ConstVal &= ~X86AmxStateVersion;
      break;
    case 2:
      Call->Operands[1]->ConstVal |= X86AmxAddress32;
      break;
    case 3:
      Call->Operands[0]->ConstVal = 1;
      break;
    case 4:
      Call->Operands[1]->Type = NdType::makeInt(8, false);
      break;
    case 5:
      Call->Operands.pop_back();
      break;
    case 6:
      Call->Type = NdType::makeInt(64, false);
      break;
    case 7:
      Call->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      break;
    case 8:
      Call->DoesNotReturn = true;
      break;
    case 9:
      Call->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    default:
      break;
    }
    HighStmt Statement;
    Statement.Kind = StmtKind::Call;
    Statement.CallExpr = Call;
    HighFunc Function;
    Function.Entry = Entry;
    Function.Name = "test";
    Function.ReturnType = NdType::makeVoid();
    Function.ReturnsNoValue = true;
    Function.Body.push_back(std::move(Statement));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.EmitIncludes = false;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    if (!Mutation)
      EXPECT_TRUE(HighCEmitter().emit({Function}, OS, Options)) << Source;
    else
      EXPECT_THROW(HighCEmitter().emit({Function}, OS, Options),
                   std::invalid_argument);
  }
}

namespace {
void saveX86SourceArtifact(llvm::StringRef Name, llvm::StringRef Data) {
  const char *Directory = std::getenv("NEVERD_ISA_REGRESSION_ARTIFACT_DIR");
  if (!Directory)
    return;
  ASSERT_FALSE(llvm::sys::fs::create_directories(Directory));
  llvm::SmallString<128> Path(Directory);
  llvm::sys::path::append(Path, Name);
  std::error_code Error;
  llvm::raw_fd_ostream File(Path, Error);
  ASSERT_FALSE(Error);
  File << Data;
  File.close();
  ASSERT_FALSE(File.has_error());
}
} // namespace

#include "../x86/X86ArplSourceTests.inc"
#include "../x86/X86BoundSourceTests.inc"
#include "../x86/X86HresetSourceTests.inc"
#include "../x86/X86PortableSystemSourceTests.inc"
#include "../x86/X86SVMSourceTests.inc"
#include "../x86/X86ScalarSystemSourceTests.inc"
#include "../x86/X86VMXSourceTests.inc"
#include "X86FlagsSourceTests.inc"
#include "X86SegmentMoveSourceTests.inc"
