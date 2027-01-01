//===- MedLLVMDirectDataTests.cpp - Finite image memory accesses ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Direct byte accesses must not depend on unrelated relocations, and must
/// retain shared storage when a later access needs the complete pointer run.
///
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/AArch64LinuxKernel.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/PromoteMemToReg.h"

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <tuple>

using namespace neverd;

namespace neverd {
class MedLLVMEmitterTestPeer {
public:
  static size_t checkedBodies(const MedLLVMEmitter &Emitter) {
    return Emitter.CheckedBodies;
  }
  static void limitLiteralAudit(MedLLVMEmitter &Emitter, size_t Nodes) {
    Emitter.LiteralAuditBudgetForTesting = Nodes;
  }
};
} // namespace neverd

namespace {

constexpr va_t CodeVA = 0x1000, DataVA = 0x3000, FlagVA = DataVA + 0x40;

BinaryImage image(Arch A = Arch::X64, BinaryFormat F = BinaryFormat::COFF,
                  bool Writable = true, va_t Target = 0x1888) {
  BinaryImage Image;
  Image.Arch = A;
  Image.Format = F;
  Image.Bits =
      (A == Arch::X86 || A == Arch::ARM) ? Bitness::Bits32 : Bitness::Bits64;
  Segment Code;
  Code.VA = CodeVA;
  Code.Size = Code.FileSz = 0x1000;
  Code.Data.resize(Code.Size);
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Segments.push_back(Code);
  Segment Data;
  Data.VA = DataVA;
  Data.Size = Data.FileSz = 0x80;
  Data.Data.resize(Data.Size);
  for (unsigned I = 0; I != Data.Data.size(); ++I)
    Data.Data[I] = static_cast<uint8_t>(I);
  Data.Flags = SegmentFlags::Readable;
  if (Writable)
    Data.Flags = Data.Flags | SegmentFlags::Writable;
  Image.Segments.push_back(Data);
  for (unsigned Offset : {8u, 0x78u}) {
    for (unsigned I = 0; I != Image.getPointerSize(); ++I)
      Image.Segments.back().Data[Offset + I] =
          static_cast<uint8_t>(Target >> (I * 8));
    Image.CodePtrRelocSlots.insert(DataVA + Offset);
  }
  return Image;
}

MedFunc function(const BinaryImage &, va_t Entry = CodeVA) {
  MedFunc F;
  F.Entry = Entry;
  F.Name = Entry == CodeVA ? "probe" : "target";
  F.CC = CallingConv::Win64;
  F.ReturnType = NdType::makeVoid();
  F.Blocks.resize(1);
  F.Blocks.front().Id = 0;
  F.Blocks.front().StartAddr = Entry;
  F.Blocks.front().EndAddr = Entry + 0x20;
  return F;
}

MedVar address(const BinaryImage &Image, va_t VA) {
  return MedVar::makeConst(VA, Image.getPointerSize(),
                           ConstantAddressProvenance::DataAddress);
}

void load(MedFunc &F, const BinaryImage &Image, va_t VA, unsigned Size) {
  MedOp Op;
  Op.Opcode = NdOp::LOAD;
  Op.Addr = F.Entry + F.Blocks.front().Ops.size();
  Op.Output.Kind = MedVar::Temp;
  Op.Output.Id = static_cast<int>(F.Blocks.front().Ops.size()) + 1;
  Op.Output.Size = Size;
  Op.addInput(address(Image, VA));
  F.Blocks.front().Ops.push_back(Op);
}

void store(MedFunc &F, const BinaryImage &Image, va_t VA, unsigned Size) {
  MedOp Op;
  Op.Opcode = NdOp::STORE;
  Op.Addr = F.Entry + F.Blocks.front().Ops.size();
  Op.addInput(address(Image, VA));
  Op.addInput(
      MedVar::makeConst(0x12345678, Size, ConstantAddressProvenance::Scalar));
  F.Blocks.front().Ops.push_back(Op);
}

void finish(MedFunc &F, const BinaryImage &Image, va_t ReturnedAddress = 0) {
  MedOp Op;
  Op.Opcode = NdOp::RETURN;
  Op.Addr = F.Entry + F.Blocks.front().Ops.size();
  if (ReturnedAddress) {
    F.ReturnType = NdType::makeInt(Image.getPointerSize(), false);
    Op.addInput(address(Image, ReturnedAddress));
  }
  F.Blocks.front().Ops.push_back(Op);
}

std::unique_ptr<llvm::Module> emit(const BinaryImage &Image,
                                   const std::vector<MedFunc> &Functions,
                                   llvm::LLVMContext &Context,
                                   bool Mergeable = false,
                                   const std::vector<char> *Mask = nullptr) {
  auto Module =
      MedLLVMEmitter().emit(Functions, Context, "direct-data", Image.Arch, {},
                            &Image, Image.Format, Mergeable, Mask);
  if (Module)
    EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  return Module;
}

// The original image addresses differ by one, so the generated accesses must
// retain the same storage and byte displacement, including after promotion.
void expectAliased(llvm::Module &Module, unsigned ExpectedAccesses) {
  const llvm::Value *Storage = nullptr;
  int64_t StoreOffset = 0;
  unsigned Accesses = 0;
  for (auto &BB : *Module.getFunction("probe"))
    for (auto &I : BB) {
      llvm::Value *Pointer = nullptr;
      bool IsStore = false;
      if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I);
          Load && Load->isVolatile())
        Pointer = Load->getPointerOperand();
      if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I);
          Store && Store->isVolatile()) {
        Pointer = Store->getPointerOperand();
        IsStore = true;
      }
      if (!Pointer)
        continue;
      int64_t Offset = 0;
      const llvm::Value *Base = llvm::GetPointerBaseWithConstantOffset(
          Pointer, Offset, Module.getDataLayout());
      ASSERT_TRUE(llvm::isa<llvm::GlobalVariable>(Base));
      if (IsStore) {
        Storage = Base;
        StoreOffset = Offset;
      } else if (Accesses == 1) {
        EXPECT_EQ(Base, Storage);
        EXPECT_EQ(Offset, StoreOffset + 1);
      }
      ++Accesses;
    }
  EXPECT_EQ(Accesses, ExpectedAccesses);
}

TEST(MedLLVMDirectData, UnrelatedCodePointersDoNotBlockFiniteBytes) {
  for (Arch A : {Arch::X64, Arch::X86, Arch::AArch64, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Writable : {false, true})
        for (unsigned Width : {1u, 2u, 4u, 8u, 16u}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Writable);
          SCOPED_TRACE(Width);
          BinaryImage Image = image(A, Format, Writable);
          MedFunc F = function(Image);
          load(F, Image, FlagVA, Width);
          finish(F, Image);
          llvm::LLVMContext Context;
          auto Module = emit(Image, {F}, Context);
          ASSERT_NE(Module, nullptr);
          unsigned Reads = 0;
          for (auto &BB : *Module->getFunction("probe"))
            for (auto &I : BB)
              if (auto *Read = llvm::dyn_cast<llvm::LoadInst>(&I);
                  Read && Read->isVolatile()) {
                int64_t Offset = 0;
                auto *Storage = llvm::dyn_cast<llvm::GlobalVariable>(
                    llvm::GetPointerBaseWithConstantOffset(
                        Read->getPointerOperand(), Offset,
                        Module->getDataLayout()));
                ASSERT_NE(Storage, nullptr);
                EXPECT_EQ(Storage->isConstant(), !Writable);
                const auto *Bytes = llvm::dyn_cast<llvm::ConstantDataArray>(
                    Storage->getInitializer());
                ASSERT_NE(Bytes, nullptr);
                for (unsigned J = 0; J != Width; ++J)
                  EXPECT_EQ(Bytes->getElementAsInteger(Offset + J), 0x40u + J);
                ++Reads;
              }
          EXPECT_EQ(Reads, 1u);
        }
}

TEST(MedLLVMDirectData,
     KernelCallbackAddressAndCallShareTheOmittedDeclaration) {
  auto Image = image(Arch::AArch64, BinaryFormat::ELF);
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  constexpr va_t Consume = CodeVA + 0x400, Publish = Consume + 16;
  auto Code = [](va_t Target) {
    return MedVar::makeConst(Target, 8, ConstantAddressProvenance::CodeAddress);
  };
  MedVar Pointer;
  Pointer.Kind = MedVar::Param;
  Pointer.Id = 0;
  Pointer.Size = 8;
  Pointer.TheArch = Image.Arch;
  auto PublishAddress = function(Image);
  auto DirectCall = function(Image, CodeVA + 0x100);
  auto Pointee = NdType::makePtr(NdType::makeVoid());
  DirectCall.Params.push_back(Pointer);
  DirectCall.TypedParams.push_back({"data", Pointee});

  // Both consumers have an explicit void(void *) declaration. Only one
  // receives an address that is itself the target of the other call.
  const auto Bind = [&](MedFunc &F, va_t Entry, const char *Name, MedVar Arg) {
    Image.addSymbol(Name, Entry, 8, true).Origin = NameOrigin::Stated;
    auto Hint = std::make_shared<SourceCallTypeHint>();
    Hint->CallKind = SourceCallTypeHint::Kind::Native;
    Hint->TargetAddress = Entry;
    Hint->TargetName = Name;
    Hint->Signature.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
    Hint->Signature.ReturnType = NdType::makeVoid();
    Hint->Signature.Parameters = {{"data", Pointee}};
    std::string Error;
    ASSERT_TRUE(assignAnalystCallABI(*Hint, Image.Arch, Image.Format, Error))
        << Error;
    F.CC = CallingConv::ARM_AAPCS;
    auto &Op = F.Blocks.front().Ops.emplace_back();
    Op.Addr = F.Entry;
    Op.Opcode = NdOp::CALL;
    Op.SourceCallHint = Hint;
    Op.addInput(Code(Entry));
    Op.addInput(Arg);
    auto &Call = F.CallInfos.emplace_back();
    Call.BlockId = Call.OpIdx = 0;
    Call.TargetAddr = Entry;
    Call.TargetName = Name;
    Call.SourceCallHint = Hint;
    Call.IntegerRegisterArgCount = 1;
    Call.Args = {Arg};
    finish(F, Image);
  };
  Bind(PublishAddress, Publish, "publish", Code(Consume));
  Bind(DirectCall, Consume, "consume", Pointer);
  ASSERT_FALSE(HasFatalFailure());
  std::vector<MedFunc> Functions{PublishAddress, DirectCall};
  for (unsigned Pass = 0; Pass != 3; ++Pass) {
    SCOPED_TRACE(Pass);
    // The address can appear before its first call, in a separate shard,
    // or after the call has already established the declaration.
    const bool Split = Pass == 1;
    if (Pass == 2)
      std::swap(Functions[0], Functions[1]);
    MedLLVMEmitter Emitter;
    Emitter.setPreserveUnknownSourceValues(true);
    Emitter.setAnalysisRecoveryForSource(true);
    Emitter.setOriginalImageStorageForSource(true);
    const std::vector<char> Mask{1, 0};
    if (Split) {
      Emitter.setMaskedBodiesOwnedElsewhere(true);
      auto Unit = Emitter.checkUnitForShards(Functions, Image.Arch, &Image);
      ASSERT_TRUE(Unit);
      Emitter.setCheckedUnit(Unit);
    }
    llvm::LLVMContext Context;
    auto Module =
        Emitter.emit(Functions, Context, "callback", Image.Arch, {}, &Image,
                     Image.Format, Split, Split ? &Mask : nullptr);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    auto *Decl = Module->getFunction("consume");
    ASSERT_TRUE(Decl);
    EXPECT_TRUE(Decl->isDeclaration());
    EXPECT_TRUE(Decl->getReturnType()->isVoidTy());
    EXPECT_FALSE(Decl->isVarArg());
    ASSERT_EQ(Decl->arg_size(), 1u);
    EXPECT_TRUE(Decl->getArg(0)->getType()->isPointerTy());
    if (Split)
      continue;
    unsigned Calls = 0;
    for (auto *User : Decl->users())
      if (auto *Site = llvm::dyn_cast<llvm::CallBase>(User);
          Site && Site->getCalledFunction() == Decl) {
        ASSERT_EQ(Site->arg_size(), 1u);
        EXPECT_TRUE(Site->getArgOperand(0)->getType()->isPointerTy());
        EXPECT_FALSE(llvm::isa<llvm::Constant>(Site->getArgOperand(0)));
        ++Calls;
      }
    EXPECT_EQ(Calls, 1u);
  }
}

// Each shard of a unit checks the bodies it writes. What a shard would
// check of the bodies the others write, and read from every body, is the
// unit's: made once, it gives each shard the module the shard would emit
// making it, and the shard checks only its own bodies. Another unit's checks
// are not this unit's, and a unit with a body that fails them has none: each
// shard then fails in its own checks.
TEST(MedLLVMDirectData, ShardsShareTheChecksOfBodiesOthersWrite) {
  const BinaryImage Image = image(Arch::X64, BinaryFormat::ELF,
                                  /*Writable=*/true, /*Target=*/CodeVA);
  std::vector<MedFunc> Functions;
  for (unsigned I = 0; I != 3; ++I) {
    MedFunc F = function(Image, CodeVA + 0x100 * I);
    F.Name = "body" + std::to_string(I);
    load(F, Image, FlagVA + 4 * I, 4);
    store(F, Image, FlagVA + 0x10 + 4 * I, 4);
    finish(F, Image);
    Functions.push_back(std::move(F));
  }
  auto print = [](const llvm::Module &Module) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    Module.print(OS, nullptr);
    return Text;
  };
  auto emitShard =
      [&](const std::vector<MedFunc> &Unit, const std::vector<char> &Mask,
          std::shared_ptr<const MedLLVMEmitter::CheckedUnit> Checked,
          size_t &CheckedBodies) {
        MedLLVMEmitter Shard;
        Shard.setMaskedBodiesOwnedElsewhere(true);
        Shard.setCheckedUnit(std::move(Checked));
        llvm::LLVMContext Context;
        auto Module =
            Shard.emit(Unit, Context, "shard", Image.Arch, {}, &Image,
                       Image.Format, /*MergeableGlobals=*/true, &Mask);
        CheckedBodies = MedLLVMEmitterTestPeer::checkedBodies(Shard);
        return Module ? print(*Module) : std::string();
      };

  MedLLVMEmitter Checker;
  Checker.setMaskedBodiesOwnedElsewhere(true);
  const auto Checked =
      Checker.checkUnitForShards(Functions, Image.Arch, &Image);
  ASSERT_NE(Checked, nullptr);
  for (size_t Written = 0; Written != Functions.size(); ++Written) {
    SCOPED_TRACE(Written);
    std::vector<char> Mask(Functions.size(), 0);
    Mask[Written] = 1;
    size_t Alone = 0, Shared = 0;
    const std::string Own = emitShard(Functions, Mask, nullptr, Alone);
    ASSERT_FALSE(Own.empty());
    EXPECT_EQ(emitShard(Functions, Mask, Checked, Shared), Own);
    EXPECT_EQ(Alone, Functions.size());
    EXPECT_EQ(Shared, 1u);
  }

  const std::vector<MedFunc> Other = Functions;
  size_t OtherChecked = 0;
  EXPECT_FALSE(emitShard(Other, {1, 0, 0}, Checked, OtherChecked).empty());
  EXPECT_EQ(OtherChecked, Other.size());

  std::vector<MedFunc> Unresolved = Functions;
  Unresolved[2].HasUnresolvedSEHFrame = true;
  MedLLVMEmitter UnresolvedChecker;
  UnresolvedChecker.setMaskedBodiesOwnedElsewhere(true);
  EXPECT_EQ(
      UnresolvedChecker.checkUnitForShards(Unresolved, Image.Arch, &Image),
      nullptr);
  size_t UnresolvedChecked = 0;
  EXPECT_THROW(emitShard(Unresolved, {1, 0, 0}, Checked, UnresolvedChecked),
               std::runtime_error);
}

TEST(MedLLVMDirectData, DirectWritesAndOverlappingReadsShareStorage) {
  BinaryImage Image = image();
  MedFunc F = function(Image);
  store(F, Image, FlagVA, 4);
  load(F, Image, FlagVA + 1, 2);
  finish(F, Image);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  expectAliased(*Module, 2);
}

TEST(MedLLVMDirectData, SelectedCDeclaresOriginalImageStorage) {
  BinaryImage Image = image();
  MedFunc F = function(Image);
  store(F, Image, FlagVA, 4);
  load(F, Image, FlagVA + 1, 2);
  finish(F, Image);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image,
                                  Module->getFunction("probe")));
  Out.flush();
  EXPECT_NE(Text.find("extern unsigned char "), std::string::npos) << Text;
  EXPECT_EQ(Text.find(" = {"), std::string::npos) << Text;
}

// Go's moduledata etext points into the padding past the text section's last
// function. No rebuilt object has that address; the linker's end of text
// stands for it, and the C says which address it stands for. An address
// inside the function, one past the padding a function alignment allows, one
// before another function of the section, and a format whose linker names no
// end of text are still refused.
TEST(MedLLVMDirectData, TheEndOfCodeIsTheLinkersEndOfText) {
  constexpr va_t FunctionEnd = CodeVA + 0x20;
  constexpr va_t End = FunctionEnd + 0xF;
  struct Case {
    BinaryFormat Format;
    va_t Target;
    bool Sized;
    bool Follower;
    bool Kept;
  };
  for (const Case &C :
       {Case{BinaryFormat::ELF, End, true, false, true},
        Case{BinaryFormat::MachO, End, true, false, true},
        Case{BinaryFormat::ELF, CodeVA + 0x10, true, false, false},
        Case{BinaryFormat::ELF, FunctionEnd + 0x48, true, false, false},
        Case{BinaryFormat::ELF, End, true, true, false},
        Case{BinaryFormat::COFF, End, true, false, false}}) {
    SCOPED_TRACE(static_cast<int>(C.Format));
    SCOPED_TRACE(C.Target);
    SCOPED_TRACE(C.Sized);
    SCOPED_TRACE(C.Follower);
    const bool MachO = C.Format == BinaryFormat::MachO;
    BinaryImage Image = image(Arch::X64, C.Format, /*Writable=*/true, C.Target);
    Image
        .addSection(MachO ? "__text" : ".text", CodeVA, 0x100,
                    SegmentFlags::Readable | SegmentFlags::Executable)
        .SegmentName = MachO ? "__TEXT" : "";
    Image
        .addSection(MachO ? "__data" : ".data", DataVA, 0x80,
                    SegmentFlags::Readable | SegmentFlags::Writable)
        .SegmentName = MachO ? "__DATA" : "";
    if (C.Sized)
      Image.addSymbol("probe", CodeVA, FunctionEnd - CodeVA, /*IsFunc=*/true);
    if (C.Follower)
      Image.addSymbol("next", FunctionEnd + 0x40, 0, /*IsFunc=*/true);
    // Reading the pointer needs the mirror, where it is relocated.
    MedFunc F = function(Image);
    load(F, Image, DataVA + 8, 8);
    finish(F, Image);
    llvm::LLVMContext Context;
    testing::internal::CaptureStderr();
    auto Module = emit(Image, {F}, Context);
    const std::string Diagnostic = testing::internal::GetCapturedStderr();
    if (!C.Kept) {
      EXPECT_EQ(Module, nullptr);
      EXPECT_NE(Diagnostic.find("targets unresolved address"),
                std::string::npos)
          << Diagnostic;
      continue;
    }
    ASSERT_NE(Module, nullptr) << Diagnostic;
    // ld64's name takes no underscore: LLVM keeps it verbatim.
    const std::string Symbol = MachO ? "section$end$__TEXT$__text" : "etext";
    const llvm::GlobalVariable *EndOfText =
        Module->getNamedGlobal(MachO ? "\01" + Symbol : Symbol);
    ASSERT_NE(EndOfText, nullptr);
    EXPECT_TRUE(EndOfText->isDeclaration());
    EXPECT_FALSE(EndOfText->use_empty());
    EXPECT_EQ(data_symbol::codeEnd(*EndOfText), std::optional<uint64_t>(End));

    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
    Out.flush();
    EXPECT_NE(Text.find("__asm__(\"" + Symbol + "\")"), std::string::npos)
        << Text;
    EXPECT_NE(Text.find("neverd.code-end: 0x102F"), std::string::npos) << Text;
  }
}

// The SDK reports the per-function refusal, independently of stderr.
void expectPointerRefusal(const BinaryImage &Image,
                          const std::vector<MedFunc> &Functions,
                          const char *Reason) {
  llvm::LLVMContext Context;
  MedLLVMEmitter Emitter;
  testing::internal::CaptureStderr();
  auto Module = Emitter.emit(Functions, Context, "pointer-refusal", Image.Arch,
                             {}, &Image, Image.Format);
  const std::string Diagnostic = testing::internal::GetCapturedStderr();
  EXPECT_EQ(Module, nullptr);
  EXPECT_NE(Diagnostic.find(Reason), std::string::npos) << Diagnostic;
  ASSERT_EQ(Emitter.refusedBodies().size(), 1u);
  const auto &Refusal = Emitter.refusedBodies().front();
  EXPECT_EQ(Refusal.Index, 0u);
  EXPECT_NE(Refusal.Reason.find(Reason), std::string::npos) << Refusal.Reason;
}

void directCall(MedFunc &F, va_t Entry, std::string Name,
                std::vector<MedVar> Args, unsigned Width = 8) {
  auto &Ops = F.Blocks.front().Ops;
  MedOp Op;
  Op.Opcode = NdOp::CALL;
  Op.Addr = F.Entry + Ops.size();
  Op.addInput(MedVar::makeConst(Entry, Width));
  MedCallInfo Call;
  Call.BlockId = 0;
  Call.OpIdx = Ops.size();
  Call.TargetAddr = Entry;
  Call.TargetName = std::move(Name);
  Call.Args = std::move(Args);
  F.CallInfos.push_back(std::move(Call));
  Ops.push_back(Op);
}

TEST(MedLLVMDirectData, TakingAnAddressDoesNotDeclareZeroArguments) {
  constexpr va_t Entry = 0x1888;
  for (bool Named : {false, true})
    for (bool TableFirst : {false, true}) {
      SCOPED_TRACE(Named);
      SCOPED_TRACE(TableFirst);
      BinaryImage Image = image();
      Image.Segments.front().Data[Entry - CodeVA] = 0xc3;
      if (Named)
        Image.addSymbol("visit_record", Entry, 1, /*IsFunc=*/true);
      else
        Image.VerifiedFunctionEntries.insert(Entry);
      MedFunc F = function(Image);
      if (TableFirst)
        load(F, Image, DataVA + 8, 8);
      directCall(F, Entry, Named ? "visit_record" : "",
                 {MedVar::makeConst(19, 8), MedVar::makeConst(23, 4)});
      if (!TableFirst)
        load(F, Image, DataVA + 8, 8);
      finish(F, Image);

      llvm::LLVMContext Context;
      auto Module = emit(Image, {F}, Context);
      ASSERT_NE(Module, nullptr);
      auto *Target = Module->getFunction(Named ? "visit_record" : "sub_1888");
      ASSERT_NE(Target, nullptr);
      auto *Storage = Module->getNamedGlobal("__nd_codeptr_3000");
      ASSERT_NE(Storage, nullptr);
      ASSERT_TRUE(Storage->hasInitializer());
      auto *Slot = llvm::dyn_cast<llvm::ConstantExpr>(
          Storage->getInitializer()->getOperand(1));
      ASSERT_NE(Slot, nullptr);
      EXPECT_EQ(Slot->getOperand(0), Target);
      ASSERT_EQ(Target->arg_size(), 2u);
      EXPECT_TRUE(Target->getArg(0)->getType()->isIntegerTy(64));
      EXPECT_TRUE(Target->getArg(1)->getType()->isIntegerTy(32));
      unsigned Calls = 0;
      for (auto *User : Target->users())
        if (auto *Site = llvm::dyn_cast<llvm::CallInst>(User)) {
          ASSERT_EQ(Site->arg_size(), 2u);
          EXPECT_EQ(llvm::cast<llvm::ConstantInt>(Site->getArgOperand(0))
                        ->getZExtValue(),
                    19u);
          EXPECT_EQ(llvm::cast<llvm::ConstantInt>(Site->getArgOperand(1))
                        ->getZExtValue(),
                    23u);
          ++Calls;
        }
      EXPECT_EQ(Calls, 1u);
    }
}

TEST(MedLLVMDirectData, OnlyAnEmittedCallerBindsTheTableTargetsSignature) {
  constexpr va_t Entry = 0x1888;
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Image = image(A, BinaryFormat::ELF);
    Image.addSymbol("visit_list", Entry, 1, /*IsFunc=*/true);
    const unsigned Width = Image.getPointerSize();
    MedFunc Reader = function(Image);
    Reader.CC = A == Arch::X86 ? CallingConv::CDECL : CallingConv::SysV_AMD64;
    load(Reader, Image, DataVA + 8, Width);
    finish(Reader, Image);
    MedFunc Caller = function(Image, CodeVA + 0x100);
    Caller.CC = Reader.CC;
    directCall(Caller, Entry, "visit_list", {MedVar::makeConst(5, 4)}, Width);
    directCall(Caller, Entry, "visit_list",
               {MedVar::makeConst(7, 4), MedVar::makeConst(9, 4)}, Width);
    finish(Caller, Image);
    for (char Selected : {0, 1}) {
      SCOPED_TRACE(int(Selected));
      const std::vector<char> Mask{1, Selected};
      llvm::LLVMContext Context;
      auto Module = emit(Image, {Reader, Caller}, Context, false, &Mask);
      ASSERT_NE(Module, nullptr);
      auto *Target = Module->getFunction("visit_list");
      ASSERT_NE(Target, nullptr);
      EXPECT_TRUE(Target->isDeclaration());
      EXPECT_TRUE(Target->hasAddressTaken());
      EXPECT_EQ(Target->isVarArg(), bool(Selected));
      EXPECT_EQ(Target->arg_size(), Selected ? 1u : 0u);
      std::vector<unsigned> Counts;
      for (auto *User : Target->users())
        if (auto *Site = llvm::dyn_cast<llvm::CallInst>(User))
          Counts.push_back(Site->arg_size());
      std::sort(Counts.begin(), Counts.end());
      EXPECT_EQ(Counts, Selected ? std::vector<unsigned>({1, 2})
                                 : std::vector<unsigned>());
    }
  }
}

TEST(MedLLVMDirectData, AddressTakenMathUsesTheCallersFloatingPointType) {
  constexpr va_t Entry = 0x1888;
  BinaryImage Image = image(Arch::X64, BinaryFormat::ELF);
  Image.addSymbol("sqrt", Entry, 1, /*IsFunc=*/true);
  MedFunc F = function(Image);
  F.CC = CallingConv::SysV_AMD64;
  load(F, Image, DataVA + 8, 8);
  directCall(F, Entry, "sqrt", {MedVar::makeConst(0x4010000000000000, 8)});
  finish(F, Image);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  auto *Target = Module->getFunction("sqrt");
  ASSERT_NE(Target, nullptr);
  EXPECT_TRUE(Target->hasAddressTaken());
  ASSERT_EQ(Target->arg_size(), 1u);
  EXPECT_TRUE(Target->getArg(0)->getType()->isDoubleTy());
  EXPECT_TRUE(Target->getReturnType()->isDoubleTy());
}

TEST(MedLLVMDirectData, ASlotThatIsBothACodeAndADataPointerHasNoMirror) {
  // A slot the relocations make both a code pointer and a data pointer has no
  // one role for its word: the mirror that holds it refuses, as one whose
  // import storage conflicts does, instead of taking the slot for code.
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(Format));
      BinaryImage Image = image(A, Format);
      auto &Bytes = Image.Segments.back().Data;
      std::copy_n(Bytes.begin() + 8, Image.getPointerSize(), Bytes.begin());
      Image.CodePtrRelocSlots.insert(DataVA);
      MedFunc F = function(Image);
      load(F, Image, DataVA + 8, Image.getPointerSize());
      finish(F, Image);
      MedFunc Target = function(Image, 0x1888);
      finish(Target, Image);
      // A read of the middle slot needs the whole mirror, including the
      // first and the last complete pointer.
      for (va_t Slot : Image.CodePtrRelocSlots) {
        SCOPED_TRACE(Slot);
        Image.DataPtrRelocSlots = {Slot};
        expectPointerRefusal(Image, {F, Target},
                             "is both a code and a data relocation");
      }
    }
}

TEST(MedLLVMDirectData, ATaggedRelocatedSlotNamesOnlyAThumbEntry) {
  constexpr va_t Target = CodeVA + 0x80;
  for (auto Mode : {InstructionMode::Thumb, InstructionMode::ARM,
                    InstructionMode::Default}) {
    SCOPED_TRACE(static_cast<int>(Mode));
    BinaryImage Image = image(Arch::ARM, BinaryFormat::ELF, true, Target | 1);
    Image.Mode = InstructionMode::MixedARMThumb;
    Image.ARMCodeModeEntries[CodeVA] = InstructionMode::ARM;
    if (Mode != InstructionMode::Default)
      Image.ARMCodeModeEntries[Target] = Mode;
    MedFunc F = function(Image), G = function(Image, Target);
    load(F, Image, DataVA + 8, Image.getPointerSize());
    finish(F, Image);
    finish(G, Image);
    llvm::LLVMContext Context;
    testing::internal::CaptureStderr();
    auto Module = emit(Image, {F, G}, Context);
    const auto Diagnostic = testing::internal::GetCapturedStderr();
    if (Mode != InstructionMode::Thumb) {
      EXPECT_EQ(Module, nullptr);
      EXPECT_NE(Diagnostic.find("code pointer tag"), std::string::npos)
          << Diagnostic;
      continue;
    }
    ASSERT_NE(Module, nullptr) << Diagnostic;
    const auto *Callee = Module->getFunction("target");
    ASSERT_NE(Callee, nullptr);
    EXPECT_FALSE(Callee->use_empty());
  }
}

TEST(MedLLVMDirectData, ATaggedStoreNamesOnlyAThumbEntry) {
  constexpr va_t Target = CodeVA + 0x80;
  for (auto Mode : {InstructionMode::Thumb, InstructionMode::ARM,
                    InstructionMode::Default}) {
    SCOPED_TRACE(static_cast<int>(Mode));
    BinaryImage Image = image(Arch::ARM, BinaryFormat::ELF);
    Image.Mode = InstructionMode::MixedARMThumb;
    Image.ARMCodeModeEntries[CodeVA] = InstructionMode::ARM;
    if (Mode != InstructionMode::Default)
      Image.ARMCodeModeEntries[Target] = Mode;
    MedFunc F = function(Image), G = function(Image, Target);
    store(F, Image, DataVA, Image.getPointerSize());
    F.Blocks.front().Ops.back().Inputs[1] =
        MedVar::makeConst(Target | 1, Image.getPointerSize(),
                          ConstantAddressProvenance::CodeAddress);
    finish(F, Image);
    finish(G, Image);
    llvm::LLVMContext Context;
    testing::internal::CaptureStderr();
    auto Module = emit(Image, {F, G}, Context);
    const auto Diagnostic = testing::internal::GetCapturedStderr();
    if (Mode != InstructionMode::Thumb) {
      EXPECT_EQ(Module, nullptr);
      EXPECT_NE(Diagnostic.find("relocatable code address"), std::string::npos)
          << Diagnostic;
      continue;
    }
    EXPECT_NE(Module, nullptr) << Diagnostic;
    if (!Module)
      continue;
    const auto *Callee = Module->getFunction("target");
    ASSERT_NE(Callee, nullptr);
    EXPECT_FALSE(Callee->use_empty());
  }
}

TEST(MedLLVMDirectData, ATaggedUnwindTargetKeepsTheParentOffset) {
  constexpr va_t Resume = CodeVA + 0x20;
  BinaryImage Image = image(Arch::ARM);
  Image.Mode = InstructionMode::Thumb;
  MedFunc Parent = function(Image), Handler = function(Image, CodeVA + 0x80);
  finish(Parent, Image);
  MedBlock Block = Parent.Blocks.front();
  Block.Id = 1;
  Block.StartAddr = Block.Ops.front().Addr = Resume;
  Block.EndAddr = Resume + 4;
  Parent.Blocks.push_back(std::move(Block));
  Parent.SEHHandlerUnwindTargets.insert(Resume);
  store(Handler, Image, DataVA, Image.getPointerSize());
  Handler.Blocks.front().Ops.back().Inputs[1] =
      MedVar::makeConst(Resume | 1, Image.getPointerSize(),
                        ConstantAddressProvenance::CodeAddress);
  finish(Handler, Image);

  llvm::LLVMContext Context;
  MedLLVMEmitter Emitter;
  Emitter.setAnalysisRecoveryForSource(true);
  auto Module = Emitter.emit({Parent, Handler}, Context, "thumb-unwind",
                             Image.Arch, {}, &Image, Image.Format);
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  const auto *Body = Module->getFunction(Handler.Name);
  ASSERT_NE(Body, nullptr);
  for (const auto &BB : *Body)
    for (const auto &I : BB)
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I)) {
        const auto *Cast =
            llvm::dyn_cast<llvm::ConstantExpr>(Store->getValueOperand());
        if (!Cast || Cast->getOpcode() != llvm::Instruction::PtrToInt)
          continue;
        int64_t Offset = 0;
        EXPECT_EQ(llvm::GetPointerBaseWithConstantOffset(
                      Cast->getOperand(0), Offset, Module->getDataLayout()),
                  Module->getFunction(Parent.Name));
        EXPECT_EQ(Offset, Resume - Parent.Entry);
        return;
      }
  FAIL() << "Missing the stored unwind address";
}

TEST(MedLLVMDirectData, ARequiredPointerStillRejectsAnUnresolvedTarget) {
  for (auto [VA, Width] :
       {std::pair{DataVA + 8, 8u}, std::pair{DataVA + 9, 1u},
        std::pair{DataVA + 7, 2u}, std::pair{DataVA + 0x74, 8u}}) {
    BinaryImage Image = image();
    MedFunc F = function(Image);
    load(F, Image, VA, Width);
    finish(F, Image);
    expectPointerRefusal(Image, {F}, "targets unresolved address");
  }
}

TEST(MedLLVMDirectData, AnUnmappedDataTargetReportsTheRefusingBody) {
  BinaryImage Image = image(Arch::X64, BinaryFormat::COFF,
                            /*Writable=*/true, DataVA + 0x800);
  Image.DataPtrRelocSlots.swap(Image.CodePtrRelocSlots);
  MedFunc F = function(Image);
  load(F, Image, DataVA + 8, Image.getPointerSize());
  finish(F, Image);
  expectPointerRefusal(Image, {F}, "targets unmaterializable address");
}

enum class MirrorPointerForm {
  DirectPhi,
  Copy,
  ZeroExtend,
  SignExtend,
  LowSlice,
  Narrow,
  Mask,
  Scalar,
  RawPhi,
  AddressCopy,
  AddressPhi,
  MaskedBackedge,
  TwoPointers
};

// The program selects a caller buffer or a static buffer. A loop then resets
// its cursor to static_base + index, so the static initializer is also shared
// by the backedge. It performs observable byte reads and writes on both arms.
MedFunc runtimeMirrorMerge(const BinaryImage &Image, MirrorPointerForm Form,
                           bool Loop, bool Reverse) {
  MedFunc F = function(Image);
  F.CC = Image.Arch == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                     : CallingConv::SysV_AMD64;
  F.ReturnType = NdType::makeInt(8, false);
  F.Blocks.resize(Loop ? 6 : 4);
  for (int I = 0; I != static_cast<int>(F.Blocks.size()); ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = CodeVA + I * 0x20;
    F.Blocks[I].EndAddr = CodeVA + (I + 1) * 0x20;
  }
  F.Blocks[0].Succs = {1, 2};
  F.Blocks[1].Preds = {0};
  F.Blocks[1].Succs = {3};
  F.Blocks[2].Preds = {0};
  F.Blocks[2].Succs = {3};
  F.Blocks[3].Preds = {1, 2};
  auto Value = [&](int Id, unsigned Size = 8) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = Image.Arch;
    V.Id = Id;
    V.SSAVer = 1;
    V.Size = Size;
    return V;
  };
  auto Scalar = [](uint64_t Bits, unsigned Size = 8) {
    return MedVar::makeConst(Bits, Size, ConstantAddressProvenance::Scalar);
  };
  auto Add = [&](unsigned Block, NdOp Opcode, MedVar Output,
                 std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = F.Blocks[Block].StartAddr + F.Blocks[Block].Ops.size();
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    F.Blocks[Block].Ops.push_back(Op);
  };
  MedVar Runtime = Value(0);
  Runtime.Kind = MedVar::Param;
  Runtime.RegOff =
      getTargetRegInfo(Image.Arch).integerParamRegs(Image.Format)[0];
  F.Params.push_back(Runtime);
  MedVar Index = Value(8), Laps = Value(9);
  for (MedVar *Parameter : {&Index, &Laps}) {
    Parameter->Kind = MedVar::Param;
    Parameter->RegOff = getTargetRegInfo(Image.Arch)
                            .integerParamRegs(Image.Format)[F.Params.size()];
    F.Params.push_back(*Parameter);
  }
  MedVar Static = address(Image, DataVA + 0x20);
  if (Form == MirrorPointerForm::RawPhi)
    Static.Provenance = ConstantAddressProvenance::Unknown;
  else if (Form == MirrorPointerForm::AddressPhi)
    Static.Provenance = ConstantAddressProvenance::Address;
  else if (Form != MirrorPointerForm::DirectPhi) {
    if (Form == MirrorPointerForm::Scalar)
      Static.Provenance = ConstantAddressProvenance::Scalar;
    if (Form == MirrorPointerForm::AddressCopy)
      Static.Provenance = ConstantAddressProvenance::Address;
    NdOp Forward = Form == MirrorPointerForm::ZeroExtend   ? NdOp::INT_ZEXT
                   : Form == MirrorPointerForm::SignExtend ? NdOp::INT_SEXT
                   : Form == MirrorPointerForm::LowSlice   ? NdOp::SUBBYTES
                                                           : NdOp::COPY;
    if (Forward == NdOp::SUBBYTES)
      Add(0, Forward, Value(1), {Static, Scalar(0)});
    else
      Add(0, Forward, Value(1, Form == MirrorPointerForm::Narrow ? 4 : 8),
          {Static});
    Static = Value(1);
    if (Form == MirrorPointerForm::Narrow) {
      Add(0, NdOp::INT_ZEXT, Value(2), {Value(1, 4)});
      Static = Value(2);
    } else if (Form == MirrorPointerForm::Mask) {
      Add(0, NdOp::INT_AND, Value(2), {Static, Scalar(0x7fffffff)});
      Static = Value(2);
    }
  }
  Add(0, NdOp::INT_NOTEQUAL, Value(3, 1), {Runtime, Scalar(0)});
  Add(0, NdOp::COND_BR, {}, {Scalar(F.Blocks[2].StartAddr), Value(3, 1)});
  Add(1, NdOp::BRANCH, {}, {Scalar(F.Blocks[3].StartAddr)});
  Add(2, NdOp::BRANCH, {}, {Scalar(F.Blocks[3].StartAddr)});
  F.Blocks[3].Phis.push_back({Value(4), {{1, Static}, {2, Runtime}}});
  if (Loop) {
    F.Blocks[3].Preds.push_back(4);
    F.Blocks[3].Succs = {4, 5};
    F.Blocks[4].Preds = {3};
    F.Blocks[4].Succs = {3};
    F.Blocks[5].Preds = {3};
    F.Blocks[3].Phis.front().Args.emplace_back(4, Value(10));
    F.Blocks[3].Phis.push_back(
        {Value(11), {{1, Scalar(0)}, {2, Scalar(0)}, {4, Value(12)}}});
    if (Form == MirrorPointerForm::MaskedBackedge)
      Add(4, NdOp::INT_AND, Value(10), {Static, Scalar(0x7fffffff)});
    else if (Form == MirrorPointerForm::TwoPointers)
      Add(4, NdOp::INT_ADD, Value(10), {Static, address(Image, DataVA + 0x30)});
    else
      Add(4, NdOp::INT_ADD, Value(10), {Static, Index});
    Add(4, NdOp::BRANCH, {}, {Scalar(F.Blocks[3].StartAddr)});
  }
  if (Reverse)
    for (PhiNode &Phi : F.Blocks[3].Phis)
      std::reverse(Phi.Args.begin(), Phi.Args.end());
  Add(3, NdOp::INT_ADD, Value(5), {Value(4), Scalar(2)});
  Add(3, NdOp::LOAD, Value(6, 1), {Value(5)});
  Add(3, NdOp::INT_ZEXT, Value(7), {Value(6, 1)});
  if (Loop) {
    Add(3, NdOp::INT_XOR, Value(13, 1), {Value(6, 1), Scalar(0x5a, 1)});
    Add(3, NdOp::STORE, {}, {Value(5), Value(13, 1)});
    Add(3, NdOp::INT_ADD, Value(12), {Value(11), Scalar(1)});
    Add(3, NdOp::INT_LESS, Value(14, 1), {Value(12), Laps});
    Add(3, NdOp::COND_BR, {}, {Scalar(F.Blocks[4].StartAddr), Value(14, 1)});
  }
  MedVar Result = Value(15);
  Result.Kind = MedVar::Reg;
  Result.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
  Add(Loop ? 5 : 3, NdOp::COPY, Result, {Value(7)});
  Add(Loop ? 5 : 3, NdOp::RETURN, {}, {Result});
  return F;
}

TEST(MedLLVMDirectData, CallbackAtAnOmittedEntryCanJoinTheSelectedEntry) {
  constexpr va_t Other = CodeVA + 0x500;
  enum Evidence { Named, KnownRange, Bytes, Interior, Collision, Narrow };
  for (Evidence E : {Named, KnownRange, Bytes, Interior, Collision, Narrow})
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(E);
      SCOPED_TRACE(Reverse);
      BinaryImage Image = image(Arch::X64, BinaryFormat::ELF);
      MedFunc F =
          runtimeMirrorMerge(Image, MirrorPointerForm::DirectPhi, false, false);
      if (E == KnownRange)
        Image.KnownCodeRanges.push_back({Other, Other + 0x10});
      else if (E != Bytes) {
        Symbol S = Symbol::makeFunc(Other, 0x10);
        S.Name = E == Collision ? F.Name : "alternate";
        Image.Symbols.push_back(std::move(S));
      }
      auto &Join = F.Blocks[3];
      auto &Phi = Join.Phis.front();
      Phi.Args[0].second =
          MedVar::makeConst(F.Entry, 8, ConstantAddressProvenance::Address);
      Phi.Args[1].second = MedVar::makeConst(
          E == Interior ? Other + 3 : Other, E == Narrow ? 4 : 8,
          ConstantAddressProvenance::Address);
      if (Reverse)
        std::reverse(Phi.Args.begin(), Phi.Args.end());
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Join.StartAddr;
      Return.addInput(Phi.Output);
      Join.Ops.clear();
      Join.Ops.push_back(Return);
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setPreserveUnknownSourceValues(true);
      auto Module = Emitter.emit({F}, Context, "callback", Image.Arch, {},
                                 &Image, Image.Format);
      if (E != Named && E != KnownRange) {
        EXPECT_FALSE(Module);
        continue;
      }
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      auto *Selected = Module->getFunction(F.Name);
      ASSERT_NE(Selected, nullptr);
      // The actual predecessor stores must name both functions. Seeing
      // a declaration alone would miss a raw VA stored on either edge.
      unsigned Here = 0, Away = 0;
      for (const auto &B : *Selected)
        for (const auto &I : B) {
          const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I);
          if (!Store)
            continue;
          const auto *Ptr =
              llvm::dyn_cast<llvm::ConstantExpr>(Store->getValueOperand());
          if (!Ptr || Ptr->getOpcode() != llvm::Instruction::PtrToInt)
            continue;
          const auto *Fn = llvm::dyn_cast<llvm::Function>(Ptr->getOperand(0));
          if (!Fn)
            continue;
          Here += Fn == Selected;
          Away += Fn->isDeclaration() &&
                  (E == KnownRange || Fn->getName() == "alternate");
        }
      EXPECT_EQ(Here, 1u);
      EXPECT_EQ(Away, 1u);
    }
}

TEST(MedLLVMDirectData, RuntimeMirrorMergePreservesOnlyCompletePointers) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Loop : {false, true})
        for (bool Reverse : {false, true})
          for (MirrorPointerForm Form :
               {MirrorPointerForm::DirectPhi, MirrorPointerForm::Copy,
                MirrorPointerForm::ZeroExtend, MirrorPointerForm::SignExtend,
                MirrorPointerForm::LowSlice, MirrorPointerForm::Narrow,
                MirrorPointerForm::Mask, MirrorPointerForm::Scalar,
                MirrorPointerForm::RawPhi, MirrorPointerForm::AddressCopy,
                MirrorPointerForm::AddressPhi,
                MirrorPointerForm::MaskedBackedge,
                MirrorPointerForm::TwoPointers}) {
            if (!Loop && (Form == MirrorPointerForm::MaskedBackedge ||
                          Form == MirrorPointerForm::TwoPointers))
              continue;
            SCOPED_TRACE(static_cast<int>(A));
            SCOPED_TRACE(static_cast<int>(Format));
            SCOPED_TRACE(Loop);
            SCOPED_TRACE(Reverse);
            SCOPED_TRACE(static_cast<int>(Form));
            BinaryImage Image = image(A, Format);
            MedFunc F = runtimeMirrorMerge(Image, Form, Loop, Reverse);
            MedFunc Target = function(Image, 0x1888);
            finish(Target, Image);
            llvm::LLVMContext Context;
            auto Module = emit(Image, {F, Target}, Context);
            const bool Preserves = Form <= MirrorPointerForm::LowSlice ||
                                   Form == MirrorPointerForm::AddressCopy ||
                                   Form == MirrorPointerForm::AddressPhi;
            EXPECT_EQ(Module != nullptr, Preserves);
          }
}

TEST(MedLLVMDirectData, DeferredMirrorAddressNeedsCompleteMutableStorage) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (unsigned Storage : {0u, 1u, 2u})
        for (MirrorPointerForm Form :
             {MirrorPointerForm::AddressCopy, MirrorPointerForm::AddressPhi}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Storage);
          SCOPED_TRACE(static_cast<int>(Form));
          BinaryImage Image = image(A, Format, Storage != 0);
          if (Storage == 1)
            Image.Segments.back().ReadOnlyAfterRelocations = true;
          if (Storage == 2) {
            Image.Segments.back().Data.resize(0x70);
            Image.Segments.back().FileSz = 0x70;
            Image.CodePtrRelocSlots.erase(DataVA + 0x78);
          }
          MedFunc F = runtimeMirrorMerge(Image, Form, true, false);
          MedFunc Target = function(Image, 0x1888);
          finish(Target, Image);
          llvm::LLVMContext Context;
          EXPECT_EQ(emit(Image, {F, Target}, Context), nullptr);
        }
}

/// Inspect the value that reaches a return through the register allocas.
void promoteRegisters(llvm::Function &Function) {
  llvm::SmallVector<llvm::AllocaInst *> Allocas;
  for (auto &I : Function.getEntryBlock())
    if (auto *Alloca = llvm::dyn_cast<llvm::AllocaInst>(&I);
        Alloca && llvm::isAllocaPromotable(Alloca))
      Allocas.push_back(Alloca);
  llvm::DominatorTree Dominators(Function);
  llvm::PromoteMemToReg(Allocas, Dominators);
}

/// The same read-only run holds two arrays and function pointers.
/// A direct or conditional return must carry the array into the new image.
/// Neither the segment nor the bits make a numeric choice an address.
TEST(MedLLVMDirectData, AReturnedChoiceKeepsEachAddressInItsImage) {
  enum class Choice {
    Select,
    Copies,
    Phi,
    PhiIncoming,
    CallResult,
    CallLow,
    PhiCall,
    PhiResultCopy,
    PhiLowResult,
    PhiLoaded,
    PhiNarrowLoad,
    PhiSaved,
    PhiNonzero,
    PhiRelocated,
    Saved,
    PhiForwarded,
    PhiTruncated,
    PhiCopiedAddress,
    PhiUnbound,
    PhiMasked,
    Direct,
    CopiedAddress,
    Optional,
    Incoming,
    ResultCopy,
    LowResult,
    Loaded,
    Forwarded,
    Identity,
    Unbound,
    Masked,
    Predecessor,
    Indexed,
    Scaled,
    Backwards,
    RowAndColumn,
    ReverseColumn,
    SelectedRow,
    PhiIndex,
    Distance
  };
  for (Arch A : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Numeric : {false, true})
        for (Choice Form : {Choice::Select,        Choice::Copies,
                            Choice::Phi,           Choice::PhiIncoming,
                            Choice::CallResult,    Choice::CallLow,
                            Choice::PhiCall,       Choice::PhiResultCopy,
                            Choice::PhiLowResult,  Choice::PhiLoaded,
                            Choice::PhiNarrowLoad, Choice::PhiSaved,
                            Choice::PhiNonzero,    Choice::PhiRelocated,
                            Choice::Saved,         Choice::PhiForwarded,
                            Choice::PhiTruncated,  Choice::PhiCopiedAddress,
                            Choice::PhiUnbound,    Choice::PhiMasked,
                            Choice::Direct,        Choice::CopiedAddress,
                            Choice::Optional,      Choice::Incoming,
                            Choice::ResultCopy,    Choice::LowResult,
                            Choice::Loaded,        Choice::Forwarded,
                            Choice::Identity,      Choice::Unbound,
                            Choice::Masked,        Choice::Predecessor,
                            Choice::Indexed,       Choice::Scaled,
                            Choice::Backwards,     Choice::RowAndColumn,
                            Choice::ReverseColumn, Choice::SelectedRow,
                            Choice::PhiIndex,      Choice::Distance}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Numeric);
          SCOPED_TRACE(static_cast<int>(Form));
          const bool Copies = Form == Choice::Copies ||
                              Form == Choice::Scaled ||
                              Form == Choice::PhiCopiedAddress;
          const bool Indexed =
              Form == Choice::Indexed || Form == Choice::Scaled ||
              Form == Choice::Backwards || Form == Choice::RowAndColumn ||
              Form == Choice::ReverseColumn || Form == Choice::SelectedRow;
          BinaryImage Image = image(A, Format, /*Writable=*/false, CodeVA);
          const bool SavedPhi = Form == Choice::PhiSaved ||
                                Form == Choice::PhiNonzero ||
                                Form == Choice::PhiRelocated;
          const bool Saved = SavedPhi || Form == Choice::Saved;
          constexpr va_t MutableVA = 0x5000, SlotVA = MutableVA + 0x20;
          if (Saved) {
            // A separate mutable mirror, with a relocated pointer elsewhere
            // in the segment and a slot the program may replace.
            Segment Mirror = Image.Segments.back();
            Mirror.VA = MutableVA;
            Mirror.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
            Image.CodePtrRelocSlots.insert(MutableVA + 8);
            if (Form != Choice::PhiNonzero)
              std::fill_n(Mirror.Data.begin() + (SlotVA - MutableVA),
                          Image.getPointerSize(), 0);
            if (Form == Choice::PhiRelocated) {
              BaseRelocation Overlap;
              Overlap.Address = SlotVA - 1;
              Image.BaseRelocations.push_back(Overlap);
            }
            Image.Segments.push_back(std::move(Mirror));
          }
          MedFunc F = function(Image);
          if (A == Arch::AArch64)
            F.CC = CallingConv::ARM_AAPCS;
          else if (Format != BinaryFormat::COFF)
            F.CC = CallingConv::SysV_AMD64;
          const auto &TRI = getTargetRegInfo(A);
          const auto Size = Image.getPointerSize();
          auto Value = [&](int Id) {
            MedVar V;
            V.Kind = MedVar::Temp;
            V.TheArch = A;
            V.Id = Id;
            V.SSAVer = 1;
            V.Size = Size;
            return V;
          };
          auto Add = [&](NdOp Opcode, MedVar Output,
                         std::initializer_list<MedVar> Inputs,
                         unsigned Block = 0) {
            MedOp Op;
            Op.Opcode = Opcode;
            Op.Output = Output;
            Op.Addr = F.Blocks[Block].StartAddr + F.Blocks[Block].Ops.size();
            for (const auto &Input : Inputs)
              Op.addInput(Input);
            F.Blocks[Block].Ops.push_back(Op);
            return Output;
          };
          auto Arm = [&](int Id, va_t VA) {
            const auto Role = Numeric ? ConstantAddressProvenance::Scalar
                                      : ConstantAddressProvenance::Address;
            const MedVar Constant = MedVar::makeConst(VA, Size, Role);
            return Copies ? Add(NdOp::COPY, Value(Id), {Constant}) : Constant;
          };
          MedVar Arg = Value(0);
          Arg.Kind = MedVar::Param;
          Arg.RegOff = TRI.integerParamRegs(Format)[0];
          F.Params.push_back(Arg);
          const bool Incoming =
              Form == Choice::Incoming || Form == Choice::ResultCopy ||
              Form == Choice::LowResult || Form == Choice::Forwarded ||
              Form == Choice::Identity;
          const auto Left = Arm(1, DataVA + 0x20);
          auto Right = Form == Choice::Optional
                           ? MedVar::makeConst(
                                 0, Size, ConstantAddressProvenance::Scalar)
                           : Arm(2, DataVA + 0x50);
          const bool ForwardedPhi =
              Form == Choice::PhiForwarded || Form == Choice::PhiTruncated;
          const bool PhiArgument =
              ForwardedPhi || Form == Choice::PhiIncoming ||
              Form == Choice::PhiResultCopy || Form == Choice::PhiLowResult ||
              Form == Choice::PhiCopiedAddress;
          const bool PhiLoad = SavedPhi || Form == Choice::PhiLoaded ||
                               Form == Choice::PhiNarrowLoad;
          const bool Loaded = PhiLoad || Form == Choice::Loaded || Saved;
          const bool CallWord = Form == Choice::CallResult ||
                                Form == Choice::CallLow ||
                                Form == Choice::PhiCall;
          const bool MixedPhi =
              PhiArgument || PhiLoad || Form == Choice::PhiCall ||
              Form == Choice::PhiMasked || Form == Choice::PhiUnbound;
          if (CallWord) {
            auto Word = Value(9);
            Word.Kind = MedVar::Reg;
            Word.RegOff = TRI.IntReturnReg;
            auto &Site = F.CallInfos.emplace_back();
            Site.BlockId = 0;
            Site.OpIdx = F.Blocks[0].Ops.size();
            Site.TargetAddr = CodeVA + 0x100;
            Site.Args = {Arg};
            Right = Add(NdOp::CALL, Word,
                        {MedVar::makeConst(Site.TargetAddr, Size)});
            if (Form == Choice::CallLow) {
              auto Low = Value(10);
              Low.Size /= 2;
              Add(NdOp::SUBBYTES, Low, {Right, MedVar::makeConst(0, 1)});
              Right = Add(NdOp::INT_ZEXT, Value(12), {Low});
            }
          } else if (Loaded) {
            auto Word = Value(7);
            if (Form == Choice::PhiNarrowLoad)
              Word.Size = Size / 2;
            const auto Slot =
                Saved ? MedVar::makeConst(SlotVA, Size,
                                          ConstantAddressProvenance::Address)
                      : Arg;
            Right = Add(NdOp::LOAD, Word, {Slot});
            if (Word.Size < Size)
              Right = Add(NdOp::INT_ZEXT, Value(8), {Right});
            // The alternative is the word from before the store.
            Add(NdOp::STORE, {},
                {Slot, MedVar::makeConst(0, Size,
                                         ConstantAddressProvenance::Scalar)});
          } else if (Incoming || PhiArgument) {
            Right = Arg;
            if (ForwardedPhi || Form == Choice::Forwarded) {
              if (Form == Choice::PhiTruncated) {
                auto Low = Value(6);
                Low.Size = Size / 2;
                Add(NdOp::SUBBYTES, Low, {Arg, MedVar::makeConst(0, 1)});
                Right = Add(NdOp::INT_ZEXT, Value(7), {Low});
              }
              Right = Add(NdOp::COPY, Value(8), {Right});
              Right = Add(NdOp::COPY, Value(9), {Right});
            } else if (Form == Choice::Identity) {
              Right.Kind = MedVar::Reg;
              Right.SSAVer = 0;
              Add(NdOp::COPY, Right, {Right});
            }
          } else if (Form == Choice::Unbound || Form == Choice::PhiUnbound) {
            Right = Value(7);
            Right.Kind = MedVar::Reg;
            Right.SSAVer = 0;
            Right.RegOff = TRI.integerParamRegs(Format)[1];
          } else if (Form == Choice::Masked || Form == Choice::PhiMasked) {
            // Reusing the parameter register does not preserve its value.
            MedVar Changed = Value(7);
            Changed.Kind = MedVar::Reg;
            Changed.RegOff = Arg.RegOff;
            Right = Add(NdOp::INT_AND, Changed,
                        {Arg, MedVar::makeConst(
                                  3, Size, ConstantAddressProvenance::Scalar)});
          }
          MedVar Result = Value(4);
          Result.Kind = MedVar::Reg;
          Result.RegOff = TRI.IntReturnReg;
          const bool LowResult =
              Form == Choice::PhiLowResult || Form == Choice::LowResult;
          const bool MoveResult = Form == Choice::CallResult ||
                                  Form == Choice::PhiResultCopy ||
                                  Form == Choice::ResultCopy || LowResult;
          const auto ReturnChoice = [&](MedVar Word, unsigned Block) {
            if (LowResult) {
              auto Low = Value(11);
              Low.Size = Size / 2;
              Add(NdOp::SUBBYTES, Low, {Word, MedVar::makeConst(0, 1)}, Block);
              Add(NdOp::INT_ZEXT, Result, {Low}, Block);
            } else if (MoveResult) {
              auto First = Add(NdOp::COPY, Value(11), {Word}, Block);
              Add(NdOp::COPY, Result, {First}, Block);
            }
            Add(NdOp::RETURN, {}, {Result}, Block);
          };
          if (Form == Choice::Direct)
            Add(NdOp::RETURN, {}, {Left});
          else if (Form == Choice::CopiedAddress) {
            Add(NdOp::COPY, Result, {Left});
            Add(NdOp::RETURN, {}, {Result});
          } else if (Indexed) {
            const auto Number = [&](uint64_t N) {
              return MedVar::makeConst(N, Size,
                                       ConstantAddressProvenance::Scalar);
            };
            const auto Index = Add(NdOp::INT_AND, Value(5), {Arg, Number(3)});
            if (Form == Choice::Scaled) {
              const auto Offset =
                  Add(NdOp::INT_LEFT, Value(6), {Index, Number(2)});
              const auto Address = Add(NdOp::INT_ADD, Value(7), {Offset, Left});
              Add(NdOp::COPY, Result, {Address});
            } else if (Form == Choice::RowAndColumn ||
                       Form == Choice::ReverseColumn) {
              const auto Offset =
                  Add(NdOp::INT_LEFT, Value(6), {Index, Number(2)});
              const auto Row = Add(NdOp::INT_ADD, Value(7), {Left, Offset});
              if (Form == Choice::RowAndColumn)
                Add(NdOp::INT_ADD, Result, {Index, Row});
              else {
                const auto Back = Add(NdOp::INT_SUB, Value(8), {Row, Index});
                Add(NdOp::INT_ADD, Result, {Back, Number(3)});
              }
            } else if (Form == Choice::SelectedRow) {
              const auto Row = Add(NdOp::SELECT, Value(7), {Arg, Left, Right});
              Add(NdOp::INT_ADD, Result, {Row, Index});
            } else if (Form == Choice::Backwards)
              Add(NdOp::INT_SUB, Result, {Right, Index});
            else
              Add(NdOp::INT_ADD, Result, {Left, Index});
            Add(NdOp::RETURN, {}, {Result});
          } else if (Form == Choice::Distance) {
            Add(NdOp::INT_SUB, Result, {Right, Left});
            Add(NdOp::RETURN, {}, {Result});
          } else if (MixedPhi || Form == Choice::Predecessor ||
                     Form == Choice::Phi || Form == Choice::PhiIndex) {
            F.Blocks.resize(Form == Choice::Predecessor ? 2 : 4);
            for (unsigned I = 1; I != F.Blocks.size(); ++I) {
              F.Blocks[I].Id = I;
              F.Blocks[I].StartAddr = F.Blocks[I - 1].EndAddr;
              F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 0x20;
            }
            const auto Label = [&](unsigned Id) {
              return MedVar::makeConst(F.Blocks[Id].StartAddr, Size,
                                       ConstantAddressProvenance::Scalar);
            };
            if (Form == Choice::Predecessor) {
              F.Blocks[0].Succs = {1};
              F.Blocks[1].Preds = {0};
              Add(NdOp::COPY, Result, {Left});
              Add(NdOp::BRANCH, {}, {Label(1)});
              Add(NdOp::RETURN, {}, {}, 1);
            } else {
              F.Blocks[0].Succs = {1, 2};
              Add(NdOp::COND_BR, {}, {Label(2), Arg});
              for (unsigned I : {1u, 2u}) {
                F.Blocks[I].Preds = {0};
                F.Blocks[I].Succs = {3};
                Add(NdOp::BRANCH, {}, {Label(3)}, I);
              }
              F.Blocks[3].Preds = {1, 2};
              const auto Merged = MixedPhi && !MoveResult ? Result : Value(3);
              F.Blocks[3].Phis.push_back({Merged, {{1, Left}, {2, Right}}});
              if (PhiArgument || PhiLoad)
                Add(NdOp::INT_AND, Value(15),
                    {Merged, MedVar::makeConst(
                                 255, Size, ConstantAddressProvenance::Scalar)},
                    3);
              if (Form == Choice::PhiIndex) {
                const auto Index =
                    Add(NdOp::INT_AND, Value(5),
                        {Arg, MedVar::makeConst(
                                  3, Size, ConstantAddressProvenance::Scalar)},
                        3);
                Add(NdOp::INT_ADD, Result, {Value(3), Index}, 3);
              } else if (!MixedPhi)
                Add(NdOp::COPY, Result, {Value(3)}, 3);
              ReturnChoice(Merged, 3);
            }
          } else {
            const auto Selected = Add(
                NdOp::SELECT, Copies || MoveResult ? Value(3) : Result,
                {Arg, MoveResult ? Right : Left, MoveResult ? Left : Right});
            if (Copies)
              Add(NdOp::COPY, Result, {Selected});
            ReturnChoice(Selected, 0);
          }
          F.ReturnType = NdType::makeInt(Size, false);
          llvm::LLVMContext Context;
          // The callee returns its argument. A call result may contain exactly
          // the old image address, which is still just the supplied value.
          std::vector<MedFunc> Functions{F};
          if (CallWord) {
            auto &Target = Functions.emplace_back(
                function(Image, F.CallInfos.front().TargetAddr));
            Target.CC = F.CC;
            Target.Params = F.Params;
            Target.ReturnType = F.ReturnType;
            auto &Copy = Target.Blocks.front().Ops.emplace_back();
            Copy.Addr = Target.Entry;
            Copy.Opcode = NdOp::COPY;
            Copy.Output = Result;
            Copy.addInput(Arg);
            finish(Target, Image);
            Target.Blocks.front().Ops.back().addInput(Result);
          }
          auto Module = emit(Image, Functions, Context);
          ASSERT_TRUE(Module);
          auto *Probe = Module->getFunction("probe");
          ASSERT_NE(Probe, nullptr);
          promoteRegisters(*Probe);
          const llvm::CallInst *Once = nullptr;
          if (CallWord) {
            const auto *Target = Module->getFunction("target");
            ASSERT_NE(Target, nullptr);
            for (const auto &BB : *Probe)
              for (const auto &I : BB)
                if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&I))
                  if (Call->getCalledFunction() == Target) {
                    EXPECT_EQ(Once, nullptr);
                    Once = Call;
                  }
            ASSERT_NE(Once, nullptr);
          }
          // One incoming value can already have the same bits as an
          // image address. The numeric use still sees the original PHI.
          if (PhiArgument || PhiLoad) {
            bool SawRaw = false;
            for (const auto &BB : *Probe)
              for (const auto &I : BB)
                if (I.getOpcode() == llvm::Instruction::And)
                  if (auto *Phi =
                          llvm::dyn_cast<llvm::PHINode>(I.getOperand(0)))
                    for (const auto &Input : Phi->incoming_values())
                      if (auto *C =
                              llvm::dyn_cast<llvm::ConstantInt>(Input.get()))
                        SawRaw |= C->getZExtValue() == DataVA + 0x20;
            EXPECT_TRUE(SawRaw);
          }
          bool SawReturn = false;
          for (const auto &BB : *Probe) {
            const auto *Return =
                llvm::dyn_cast<llvm::ReturnInst>(BB.getTerminator());
            if (!Return)
              continue;
            SawReturn = true;
            ASSERT_NE(Return->getReturnValue(), nullptr);
            llvm::SmallVector<const llvm::Value *, 8> Work{
                Return->getReturnValue()};
            llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
            bool FoundStorage = false;
            bool FoundIndex = false;
            bool FoundNull = false;
            bool FoundIncoming = false;
            const llvm::LoadInst *Read = nullptr;
            while (!Work.empty()) {
              const auto *V = Work.pop_back_val();
              if (!Seen.insert(V).second)
                continue;
              FoundIndex |= llvm::isa<llvm::Argument>(V);
              if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V)) {
                Read = Load;
                // The slot's own storage cannot prove the static arm.
                if (Saved)
                  continue;
              }
              if (auto *Phi = llvm::dyn_cast<llvm::PHINode>(V))
                for (const auto &In : Phi->incoming_values())
                  FoundIncoming |= In.get() == Probe->getArg(0);
              if (auto *Sel = llvm::dyn_cast<llvm::SelectInst>(V)) {
                const llvm::Value *Other =
                    MoveResult ? Sel->getTrueValue() : Sel->getFalseValue();
                if (auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Other))
                  Other = Cast->getOperand(0);
                FoundIncoming |= Other == Probe->getArg(0);
                if (auto *C =
                        llvm::dyn_cast<llvm::Constant>(Sel->getFalseValue()))
                  FoundNull |= C->isNullValue();
              }
              if (const auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(V)) {
                FoundStorage |= GV->getName().starts_with("__nd_codeptr_");
                continue;
              }
              if (const auto *U = llvm::dyn_cast<llvm::User>(V))
                for (const auto &Operand : U->operands())
                  Work.push_back(Operand.get());
            }
            // A link-register RETURN names its destination. Only a physical
            // result register can supply the data address in that case.
            const bool HasValue =
                Form != Choice::Direct || TRI.ReturnOperandIsValue;
            EXPECT_EQ(FoundStorage,
                      !Numeric && HasValue && !LowResult &&
                          Form != Choice::Distance && Form != Choice::CallLow &&
                          Form != Choice::Masked && Form != Choice::Unbound &&
                          Form != Choice::PhiTruncated &&
                          Form != Choice::PhiNarrowLoad &&
                          Form != Choice::PhiNonzero &&
                          Form != Choice::PhiRelocated &&
                          Form != Choice::PhiMasked &&
                          Form != Choice::PhiUnbound);
            if (CallWord)
              EXPECT_TRUE(Seen.count(Once));
            if (Incoming || PhiArgument)
              EXPECT_EQ(FoundIncoming, Form != Choice::PhiTruncated);
            if (Loaded) {
              ASSERT_NE(Read, nullptr);
              if (!Saved)
                EXPECT_TRUE(FoundIndex);
              for (const auto &BB : *Probe)
                for (const auto &I : BB)
                  if (llvm::isa<llvm::LoadInst>(I))
                    EXPECT_EQ(&I, Read);
            }
            if (Indexed || Form == Choice::PhiIndex ||
                Form == Choice::Optional || PhiArgument)
              EXPECT_TRUE(FoundIndex);
            if (Form == Choice::Optional)
              EXPECT_TRUE(FoundNull);
            if (Form == Choice::Distance) {
              const auto *Number =
                  llvm::dyn_cast<llvm::ConstantInt>(Return->getReturnValue());
              ASSERT_NE(Number, nullptr);
              EXPECT_EQ(Number->getZExtValue(), Right.ConstVal - Left.ConstVal);
            }
            if (Numeric && HasValue &&
                (Form == Choice::Direct || Form == Choice::CopiedAddress ||
                 Form == Choice::Predecessor)) {
              const auto *Number =
                  llvm::dyn_cast<llvm::ConstantInt>(Return->getReturnValue());
              ASSERT_NE(Number, nullptr);
              EXPECT_EQ(Number->getZExtValue(), Left.ConstVal);
            }
          }
          EXPECT_TRUE(SawReturn);
          if (Format != BinaryFormat::ELF || Numeric || !MoveResult ||
              LowResult)
            continue;
          // Both branches can have the same bits in the input image.
          // Only the one selected by a zero argument names its data.
          CEmitterOptions Options;
          Options.TheArch = A;
          Options.Format = Format;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(
              LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
          Out.flush();
          Source +=
              "\n#define old_address " + std::to_string(Left.ConstVal) + "\n";
          Source += R"c(
int main(void) {
  uintptr_t p = probe(0);
  if (!p || p == old_address || p != probe(0)) return 1;
  if (probe(old_address) != old_address || probe(53) != 53) return 2;
  return *(const unsigned char *)p != 0x20;
}
)c";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source, {Level, "-fsanitize=address,undefined",
                         "-fno-sanitize-recover=all"});
        }
}

TEST(MedLLVMDirectData, MappedNumericStridesKeepTheirScalarOccurrence) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (MirrorPointerForm Form :
           {MirrorPointerForm::Copy, MirrorPointerForm::AddressCopy,
            MirrorPointerForm::AddressPhi, MirrorPointerForm::Scalar,
            MirrorPointerForm::Mask, MirrorPointerForm::TwoPointers}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(static_cast<int>(Form));
        BinaryImage Image = image(A, Format);
        // Numeric shifts, offsets and zero now all coincide with mapped code.
        auto &Code = Image.Segments.front();
        Code.VA = 0;
        Code.Size = Code.FileSz = 0x2000;
        Code.Data.resize(Code.Size);
        MedFunc F = runtimeMirrorMerge(Image, Form, true, false);
        MedFunc Target = function(Image, 0x1888);
        finish(Target, Image);
        llvm::LLVMContext Context;
        const bool Preserves = Form == MirrorPointerForm::Copy ||
                               Form == MirrorPointerForm::AddressCopy ||
                               Form == MirrorPointerForm::AddressPhi;
        EXPECT_EQ(emit(Image, {F, Target}, Context) != nullptr, Preserves);
      }
}

TEST(MedLLVMDirectData, NullablePreviousPointerKeepsNullInLowMappedImage) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Reverse);
        BinaryImage Image = image(A, Format);
        Image.Segments.front().VA = 0;
        Image.Segments.front().Size = Image.Segments.front().FileSz = 0x2000;
        Image.Segments.front().Data.resize(0x2000);
        MedFunc F = runtimeMirrorMerge(Image, MirrorPointerForm::AddressCopy,
                                       true, Reverse);
        MedVar Current = F.Blocks[3].Phis.front().Output;
        MedVar Previous = Current, Present = Current, Selected = Current;
        Previous.Id = 16;
        Present.Id = 17;
        Present.Size = 1;
        Selected.Id = 18;
        const MedVar Zero =
            MedVar::makeConst(0, 8, ConstantAddressProvenance::Scalar);
        PhiNode Phi{Previous, {{1, Zero}, {2, Zero}, {4, Current}}};
        if (Reverse)
          std::reverse(Phi.Args.begin(), Phi.Args.end());
        F.Blocks[3].Phis.push_back(Phi);
        MedOp Compare;
        Compare.Opcode = NdOp::INT_NOTEQUAL;
        Compare.Output = Present;
        Compare.addInput(Previous);
        Compare.addInput(Zero);
        MedOp Choose;
        Choose.Opcode = NdOp::SELECT;
        Choose.Output = Selected;
        Choose.addInput(Present);
        Choose.addInput(Previous);
        Choose.addInput(Current);
        F.Blocks[3].Ops.front().Inputs[0] = Selected;
        F.Blocks[3].Ops.insert(F.Blocks[3].Ops.begin(), {Compare, Choose});
        MedFunc Target = function(Image, 0x1888);
        finish(Target, Image);
        llvm::LLVMContext Context;
        EXPECT_NE(emit(Image, {F, Target}, Context), nullptr);
      }
}

TEST(MedLLVMDirectData, AnUnrelocatedOffsetNamesNoTableInARelocatedImage) {
  // A PIE linked at zero maps its headers' read-only segment over small
  // numbers, so `[r8 + 0x532]`, with r8 a loaded pointer, reads like a table
  // indexed by a pointer. The loader moves every address the code of such an
  // image names without a relocation; a displacement with no address
  // provenance names none, scalar or of unknown role, so the read goes
  // through r8 alone.
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (ConstantAddressProvenance Role :
           {ConstantAddressProvenance::Scalar,
            ConstantAddressProvenance::Unknown})
        for (bool Fixed : {false, true}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(static_cast<int>(Role));
          SCOPED_TRACE(Fixed ? "runs where linked" : "relocated");
          BinaryImage Image = image(A, Format);
          Image.LoadsAtLinkAddress = Fixed;
          Segment Headers;
          Headers.VA = 0;
          Headers.Size = Headers.FileSz = 0x1000;
          Headers.Data.assign(Headers.Size, 0x5a);
          Headers.Flags = SegmentFlags::Readable;
          Image.Segments.insert(Image.Segments.begin(), Headers);

          MedFunc F = function(Image);
          F.CC = A == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                    : CallingConv::SysV_AMD64;
          F.ReturnType = NdType::makeInt(8, false);
          auto Value = [&](int Id, unsigned Size = 8) {
            MedVar V;
            V.Kind = MedVar::Temp;
            V.TheArch = A;
            V.Id = Id;
            V.SSAVer = 1;
            V.Size = Size;
            return V;
          };
          auto Add = [&](NdOp Opcode, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
            MedOp Op;
            Op.Opcode = Opcode;
            Op.Output = Output;
            Op.Addr = CodeVA + F.Blocks.front().Ops.size();
            for (const MedVar &Input : Inputs)
              Op.addInput(Input);
            F.Blocks.front().Ops.push_back(Op);
          };
          MedVar Object = Value(0);
          Object.Kind = MedVar::Param;
          Object.RegOff = getTargetRegInfo(A).integerParamRegs(Format)[0];
          F.Params.push_back(Object);
          Add(NdOp::LOAD, Value(1), {Object});
          Add(NdOp::INT_ADD, Value(2),
              {Value(1), MedVar::makeConst(0x532, 8, Role)});
          Add(NdOp::LOAD, Value(3, 2), {Value(2)});
          Add(NdOp::INT_ZEXT, Value(4), {Value(3, 2)});
          MedVar Result = Value(5);
          Result.Kind = MedVar::Reg;
          Result.RegOff = getTargetRegInfo(A).IntReturnReg;
          Add(NdOp::COPY, Result, {Value(4)});
          Add(NdOp::RETURN, {}, {Result});

          llvm::LLVMContext Context;
          testing::internal::CaptureStderr();
          auto Module = emit(Image, {F}, Context);
          const std::string Diagnostic = testing::internal::GetCapturedStderr();
          if (Fixed)
            continue;
          ASSERT_NE(Module, nullptr) << Diagnostic;
          unsigned FieldReads = 0;
          for (auto &BB : *Module->getFunction("probe"))
            for (auto &I : BB)
              if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I);
                  Load && Load->getType()->isIntegerTy(16)) {
                const llvm::Value *Object =
                    llvm::getUnderlyingObject(Load->getPointerOperand());
                if (llvm::isa<llvm::AllocaInst>(Object))
                  continue;
                ++FieldReads;
                EXPECT_FALSE(llvm::isa<llvm::GlobalVariable>(Object));
              }
          EXPECT_EQ(FieldReads, 1u);
          // Nor does the offset become an address the body names.
          for (auto &BB : *Module->getFunction("probe"))
            for (auto &I : BB)
              for (const llvm::Value *Operand : I.operands()) {
                llvm::SmallVector<const llvm::Value *, 8> Work{Operand};
                while (!Work.empty()) {
                  const llvm::Value *Current = Work.pop_back_val();
                  EXPECT_FALSE(llvm::isa<llvm::GlobalVariable>(Current))
                      << I.getOpcodeName();
                  if (const auto *Expr =
                          llvm::dyn_cast<llvm::ConstantExpr>(Current))
                    for (const llvm::Value *Nested : Expr->operands())
                      Work.push_back(Nested);
                }
              }
        }
}

TEST(MedLLVMDirectData, ANumberAmongARelocatedImagesHeadersStaysANumber) {
  // bash, a PIE linked at zero, returns 99999 and clamps to 0x8000 with
  // numbers that its first read-only segment covers. No relocation moves
  // them with the image, so they stay numbers.
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(Format));
      constexpr va_t Number = 0x1869f;
      constexpr va_t Entry = 0x40000;
      BinaryImage Image;
      Image.Arch = A;
      Image.Format = Format;
      Image.Bits = Bitness::Bits64;
      Segment Headers;
      Headers.VA = 0;
      Headers.Size = Headers.FileSz = 0x20000;
      Headers.Data.assign(Headers.Size, 0x5a);
      Headers.Flags = SegmentFlags::Readable;
      Image.Segments.push_back(Headers);
      Segment Code;
      Code.VA = Entry;
      Code.Size = Code.FileSz = 0x1000;
      Code.Data.resize(Code.Size);
      Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Image.Segments.push_back(Code);

      MedFunc F;
      F.Entry = Entry;
      F.Name = "probe";
      F.CC =
          A == Arch::AArch64 ? CallingConv::ARM_AAPCS : CallingConv::SysV_AMD64;
      F.ReturnType = NdType::makeInt(8, false);
      F.Blocks.resize(1);
      F.Blocks.front().Id = 0;
      F.Blocks.front().StartAddr = Entry;
      F.Blocks.front().EndAddr = Entry + 8;
      MedVar Result;
      Result.Kind = MedVar::Reg;
      Result.TheArch = A;
      Result.Id = 1;
      Result.SSAVer = 1;
      Result.Size = 8;
      Result.RegOff = getTargetRegInfo(A).IntReturnReg;
      MedOp Copy;
      Copy.Opcode = NdOp::COPY;
      Copy.Addr = Entry;
      Copy.Output = Result;
      Copy.addInput(
          MedVar::makeConst(Number, 8, ConstantAddressProvenance::Unknown));
      F.Blocks.front().Ops.push_back(Copy);
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Entry + 4;
      Return.addInput(Result);
      F.Blocks.front().Ops.push_back(Return);

      llvm::LLVMContext Context;
      auto Module = emit(Image, {F}, Context);
      ASSERT_NE(Module, nullptr);
      const llvm::Function *Emitted = Module->getFunction("probe");
      ASSERT_NE(Emitted, nullptr);
      bool NamesGlobal = false;
      for (const auto &BB : *Emitted)
        for (const auto &I : BB)
          for (const llvm::Value *Operand : I.operands()) {
            llvm::SmallVector<const llvm::Value *, 8> Work{Operand};
            while (!Work.empty()) {
              const llvm::Value *Current = Work.pop_back_val();
              NamesGlobal |= llvm::isa<llvm::GlobalVariable>(Current);
              if (const auto *Expr =
                      llvm::dyn_cast<llvm::ConstantExpr>(Current))
                for (const llvm::Value *Nested : Expr->operands())
                  Work.push_back(Nested);
            }
          }
      EXPECT_FALSE(NamesGlobal);
    }
}

TEST(MedLLVMDirectData, AWalkFromANumberIsNoWalkOverTheHeaders) {
  // bash's zmapfd grows a buffer's size from 0x1000 by 0x2000; the number
  // lies in a read-only segment of the PIE's headers, so the induction
  // resolver read the size as a pointer walking them. A walk that starts at
  // a number with no relocation is none over the image's data.
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(Format));
      constexpr va_t Entry = 0x40000;
      BinaryImage Image;
      Image.Arch = A;
      Image.Format = Format;
      Image.Bits = Bitness::Bits64;
      Segment Headers;
      Headers.VA = 0;
      Headers.Size = Headers.FileSz = 0x20000;
      Headers.Data.assign(Headers.Size, 0x5a);
      Headers.Flags = SegmentFlags::Readable;
      Image.Segments.push_back(Headers);
      Segment Code;
      Code.VA = Entry;
      Code.Size = Code.FileSz = 0x1000;
      Code.Data.resize(Code.Size);
      Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Image.Segments.push_back(Code);

      MedFunc F;
      F.Entry = Entry;
      F.Name = "probe";
      F.CC =
          A == Arch::AArch64 ? CallingConv::ARM_AAPCS : CallingConv::SysV_AMD64;
      F.ReturnType = NdType::makeInt(8, false);
      F.Blocks.resize(4);
      for (int I = 0; I != 4; ++I) {
        F.Blocks[I].Id = I;
        F.Blocks[I].StartAddr = Entry + I * 0x20;
        F.Blocks[I].EndAddr = Entry + (I + 1) * 0x20;
      }
      F.Blocks[0].Succs = {1};
      F.Blocks[1].Preds = {0, 2};
      F.Blocks[1].Succs = {3, 2};
      F.Blocks[2].Preds = {1};
      F.Blocks[2].Succs = {1};
      F.Blocks[3].Preds = {1};
      auto Value = [&](int Id, unsigned Size = 8) {
        MedVar V;
        V.Kind = MedVar::Temp;
        V.TheArch = A;
        V.Id = Id;
        V.SSAVer = 1;
        V.Size = Size;
        return V;
      };
      auto Add = [&](unsigned Block, NdOp Opcode, MedVar Output,
                     std::initializer_list<MedVar> Inputs) {
        MedOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        Op.Addr = F.Blocks[Block].StartAddr + F.Blocks[Block].Ops.size();
        for (const MedVar &Input : Inputs)
          Op.addInput(Input);
        F.Blocks[Block].Ops.push_back(Op);
      };
      auto Scalar = [](uint64_t Bits, unsigned Size = 8) {
        return MedVar::makeConst(Bits, Size, ConstantAddressProvenance::Scalar);
      };
      Add(0, NdOp::BRANCH, {}, {Scalar(F.Blocks[1].StartAddr)});
      F.Blocks[1].Phis.push_back(
          {Value(1),
           {{0,
             MedVar::makeConst(0x1000, 8, ConstantAddressProvenance::Unknown)},
            {2, Value(2)}}});
      Add(1, NdOp::LOAD, Value(3, 1), {Value(1)});
      Add(1, NdOp::INT_NOTEQUAL, Value(4, 1), {Value(3, 1), Scalar(0, 1)});
      Add(1, NdOp::COND_BR, {}, {Scalar(F.Blocks[2].StartAddr), Value(4, 1)});
      Add(2, NdOp::INT_ADD, Value(2), {Value(1), Scalar(0x2000)});
      Add(2, NdOp::BRANCH, {}, {Scalar(F.Blocks[1].StartAddr)});
      Add(3, NdOp::INT_ZEXT, Value(5), {Value(3, 1)});
      MedVar Result = Value(6);
      Result.Kind = MedVar::Reg;
      Result.RegOff = getTargetRegInfo(A).IntReturnReg;
      Add(3, NdOp::COPY, Result, {Value(5)});
      Add(3, NdOp::RETURN, {}, {Result});

      llvm::LLVMContext Context;
      testing::internal::CaptureStderr();
      auto Module = emit(Image, {F}, Context);
      const std::string Diagnostic = testing::internal::GetCapturedStderr();
      ASSERT_NE(Module, nullptr) << Diagnostic;
      bool NamesGlobal = false;
      for (const auto &BB : *Module->getFunction("probe"))
        for (const auto &I : BB)
          for (const llvm::Value *Operand : I.operands()) {
            llvm::SmallVector<const llvm::Value *, 8> Work{Operand};
            while (!Work.empty()) {
              const llvm::Value *Current = Work.pop_back_val();
              NamesGlobal |= llvm::isa<llvm::GlobalVariable>(Current);
              if (const auto *Expr =
                      llvm::dyn_cast<llvm::ConstantExpr>(Current))
                for (const llvm::Value *Nested : Expr->operands())
                  Work.push_back(Nested);
            }
          }
      EXPECT_FALSE(NamesGlobal);
    }
}

TEST(MedLLVMDirectData, AStoredNumberAmongRelocatedPointersStaysANumber) {
  // `take(a, 2, 3, 4, 5, 6, 0x3fff)` pushes its last argument, and a small
  // library's relocated pointers lie around 0x3fff. No relocation moves the
  // number with the image. Where the image runs at its link address, the word
  // may be the address of what lies there.
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Fixed : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Fixed ? "runs where linked" : "relocated");
        BinaryImage Image = image(A, Format);
        Image.LoadsAtLinkAddress = Fixed;
        MedFunc F = function(Image);
        F.CC = A == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                  : CallingConv::SysV_AMD64;
        MedVar Out;
        Out.Kind = MedVar::Param;
        Out.TheArch = A;
        Out.Size = 8;
        Out.RegOff = getTargetRegInfo(A).integerParamRegs(Format)[0];
        F.Params.push_back(Out);
        MedOp Store;
        Store.Opcode = NdOp::STORE;
        Store.Addr = CodeVA;
        Store.addInput(Out);
        Store.addInput(
            MedVar::makeConst(FlagVA, 8, ConstantAddressProvenance::Unknown));
        F.Blocks.front().Ops.push_back(Store);
        MedOp Return;
        Return.Opcode = NdOp::RETURN;
        Return.Addr = CodeVA + 4;
        F.Blocks.front().Ops.push_back(Return);

        llvm::LLVMContext Context;
        // The code the image's relocated pointers name.
        const MedFunc Target = function(Image, 0x1888);
        auto Module = emit(Image, {F, Target}, Context);
        ASSERT_NE(Module, nullptr);
        const llvm::StoreInst *Written = nullptr;
        for (const auto &BB : *Module->getFunction("probe"))
          for (const auto &I : BB)
            if (const auto *Found = llvm::dyn_cast<llvm::StoreInst>(&I);
                Found && !llvm::isa<llvm::AllocaInst>(llvm::getUnderlyingObject(
                             Found->getPointerOperand())))
              Written = Found;
        ASSERT_NE(Written, nullptr);
        const auto *Number =
            llvm::dyn_cast<llvm::ConstantInt>(Written->getValueOperand());
        EXPECT_EQ(Number != nullptr, !Fixed);
        if (Number)
          EXPECT_EQ(Number->getZExtValue(), FlagVA);
      }
}

TEST(MedLLVMDirectData, ARuntimeOffsetMovesWithinTheObjectAnAddressNames) {
  // bash's zreadc reads `lbuf[lind]`: a PC-relative form gives the buffer's
  // address and a variable the program writes gives the index. Where only
  // such address forms name the image's objects, the index moves within the
  // object the address names, whatever it holds at run time, so the read
  // goes to that object's storage. An index that adds another address keeps
  // the sum ambiguous.
  constexpr va_t TableVA = 0x5000, OtherVA = 0x6000;
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool AddsAnotherAddress : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(AddsAnotherAddress ? "two addresses" : "one address");
        BinaryImage Image = image(A, Format);
        Image.LoadsAtLinkAddress = false;
        Segment Table;
        Table.VA = TableVA;
        Table.Size = Table.FileSz = 0x40;
        Table.Data.assign(Table.Size, 0x5a);
        Table.Flags = SegmentFlags::Readable;
        Image.Segments.push_back(Table);
        Table.VA = OtherVA;
        Image.Segments.push_back(Table);

        MedFunc F = function(Image);
        F.CC = A == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                  : CallingConv::SysV_AMD64;
        F.ReturnType = NdType::makeInt(8, false);
        auto Value = [&](int Id, unsigned Size = 8) {
          MedVar V;
          V.Kind = MedVar::Temp;
          V.TheArch = A;
          V.Id = Id;
          V.SSAVer = 1;
          V.Size = Size;
          return V;
        };
        auto Add = [&](NdOp Opcode, MedVar Output,
                       std::initializer_list<MedVar> Inputs) {
          MedOp Op;
          Op.Opcode = Opcode;
          Op.Output = Output;
          Op.Addr = CodeVA + F.Blocks.front().Ops.size();
          for (const MedVar &Input : Inputs)
            Op.addInput(Input);
          F.Blocks.front().Ops.push_back(Op);
        };
        MedVar Cursor = Value(0);
        Cursor.Kind = MedVar::Param;
        Cursor.RegOff = getTargetRegInfo(A).integerParamRegs(Format)[0];
        F.Params.push_back(Cursor);
        Add(NdOp::LOAD, Value(1), {Cursor});
        MedVar Index = Value(1);
        if (AddsAnotherAddress) {
          Add(NdOp::INT_ADD, Value(6),
              {Value(1), MedVar::makeConst(
                             OtherVA, 8, ConstantAddressProvenance::DataAddress,
                             OtherVA)});
          Index = Value(6);
        }
        Add(NdOp::INT_ADD, Value(2),
            {MedVar::makeConst(TableVA, 8,
                               ConstantAddressProvenance::DataAddress, TableVA),
             Index});
        Add(NdOp::LOAD, Value(3, 1), {Value(2)});
        Add(NdOp::INT_ZEXT, Value(4), {Value(3, 1)});
        MedVar Result = Value(5);
        Result.Kind = MedVar::Reg;
        Result.RegOff = getTargetRegInfo(A).IntReturnReg;
        Add(NdOp::COPY, Result, {Value(4)});
        Add(NdOp::RETURN, {}, {Result});

        llvm::LLVMContext Context;
        testing::internal::CaptureStderr();
        auto Module = emit(Image, {F}, Context);
        const std::string Diagnostic = testing::internal::GetCapturedStderr();
        if (AddsAnotherAddress) {
          EXPECT_EQ(Module, nullptr);
          EXPECT_NE(Diagnostic.find("unproved runtime offset"),
                    std::string::npos)
              << Diagnostic;
          continue;
        }
        ASSERT_NE(Module, nullptr) << Diagnostic;
        unsigned TableReads = 0;
        for (auto &BB : *Module->getFunction("probe"))
          for (auto &I : BB)
            if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I);
                Load && Load->getType()->isIntegerTy(8)) {
              const llvm::Value *Object =
                  llvm::getUnderlyingObject(Load->getPointerOperand());
              if (llvm::isa<llvm::AllocaInst>(Object))
                continue;
              ++TableReads;
              EXPECT_TRUE(llvm::isa<llvm::GlobalVariable>(Object));
            }
        EXPECT_EQ(TableReads, 1u);
      }
}

TEST(MedLLVMDirectData, ANodeDisplacementMayShareAMergeWithAStaticSentinel) {
  for (bool SecondBase : {false, true}) {
    SCOPED_TRACE(SecondBase);
    auto Image = image(Arch::ARM, BinaryFormat::ELF, false);
    Image.CodePtrRelocSlots.clear();
    Image.Mode = InstructionMode::Thumb;
    Image.addSection(".rodata", DataVA, 0x80, SegmentFlags::Readable).FileSz =
        0x80;
    auto F = function(Image);
    F.CC = CallingConv::ARM_AAPCS;
    F.ReturnType = NdType::makeInt(4, false);
    F.Blocks.resize(3);
    for (int Id = 0; Id < 3; ++Id) {
      F.Blocks[Id].Id = Id;
      F.Blocks[Id].StartAddr = CodeVA + Id * 0x40;
      F.Blocks[Id].EndAddr = F.Blocks[Id].StartAddr + 0x40;
    }
    F.Blocks[0].Succs = {1, 2};
    F.Blocks[1].Preds = {0, 1};
    F.Blocks[1].Succs = {1, 2};
    F.Blocks[2].Preds = {0, 1};
    int Id = 0;
    auto value = [&](unsigned Size = 4) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.TheArch = Image.Arch;
      V.Id = Id++;
      V.SSAVer = 1;
      V.Size = Size;
      return V;
    };
    auto add = [&](int Block, NdOp Opcode, MedVar Output,
                   std::initializer_list<MedVar> Inputs) {
      auto &Ops = F.Blocks[Block].Ops;
      auto &Op = Ops.emplace_back();
      Op.Opcode = Opcode;
      Op.Addr = F.Blocks[Block].StartAddr + Ops.size();
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    auto number = [](uint32_t V) {
      return MedVar::makeConst(V, 4, ConstantAddressProvenance::Scalar);
    };
    MedVar Object = value();
    Object.Kind = MedVar::Param;
    Object.RegOff =
        getTargetRegInfo(Image.Arch).integerParamRegs(Image.Format)[0];
    F.Params = {Object};
    const auto Head = value(), Empty = value(1), Sentinel = value();
    add(0, NdOp::LOAD, Head, {Object});
    add(0, NdOp::COPY, Sentinel, {address(Image, DataVA)});
    add(0, NdOp::INT_EQUAL, Empty, {Head, number(0)});
    add(0, NdOp::COND_BR, {}, {MedVar::makeConst(CodeVA + 0x80, 4), Empty});
    const auto Cursor = value(), Next = value(), Field = value(),
               Step = value(), Scale = value(), More = value(1);
    F.Blocks[1].Phis.push_back({Cursor, {{0, Head}, {1, Next}}});
    add(1, NdOp::INT_ADD, Field, {Cursor, number(12)});
    add(1, NdOp::LOAD, Step, {Field});
    const auto Input = value();
    add(1, NdOp::COPY, Input, {SecondBase ? address(Image, FlagVA) : Step});
    add(1, NdOp::INT_LEFT, Scale, {Input, number(3)});
    add(1, NdOp::INT_ADD, Next, {Cursor, Scale});
    add(1, NdOp::INT_NOTEQUAL, More, {Step, number(0)});
    add(1, NdOp::COND_BR, {}, {MedVar::makeConst(CodeVA + 0x40, 4), More});
    const auto Chosen = value(), At = value(), Result = value();
    F.Blocks[2].Phis.push_back({Chosen, {{0, Sentinel}, {1, Cursor}}});
    add(2, NdOp::INT_ADD, At, {Chosen, number(8)});
    add(2, NdOp::LOAD, Result, {At});
    add(2, NdOp::RETURN, {}, {Result});
    llvm::LLVMContext Context;
    auto Module = emit(Image, {F}, Context);
    EXPECT_EQ(Module != nullptr, !SecondBase);
  }
}

// A nonvolatile register carries one address around a loop. At each
// guarded call the normal edge supplies the register itself and the
// handler supplies a copy. The number of paths doubles at every join.
TEST(MedLLVMDirectData, AHandlerCopyKeepsTheSameLoopAddress) {
  enum class Shape { NormalFirst, HandlerFirst, Changed, Exhausted };
  for (Shape S : {Shape::NormalFirst, Shape::HandlerFirst, Shape::Changed,
                  Shape::Exhausted}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Image = image(Arch::X64, BinaryFormat::COFF, false);
    Image.CodePtrRelocSlots.clear();
    Image.LoadsAtLinkAddress = false;
    Image.addSection(".rdata", DataVA, 0x80, SegmentFlags::Readable).FileSz =
        0x80;
    MedFunc F = function(Image);
    F.ReturnType = NdType::makeInt(1, false);
    constexpr int Joins = 8;
    constexpr int Latch = 2 * Joins + 1;
    F.Blocks.resize(Latch + 2);
    for (int I = 0; I <= Latch + 1; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = CodeVA + I * 0x20;
      F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 0x20;
    }
    int Id = 0;
    const auto Value = [&](unsigned Size = 8) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.TheArch = Image.Arch;
      V.Id = Id++;
      V.SSAVer = 1;
      V.Size = Size;
      return V;
    };
    const auto Add = [&](int I, NdOp Opcode, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Addr = F.Blocks[I].StartAddr + F.Blocks[I].Ops.size();
      for (const MedVar &Input : Inputs)
        Op.addInput(Input);
      F.Blocks[I].Ops.push_back(Op);
    };
    const auto Edge = [&](int From, int To) {
      F.Blocks[From].Succs.push_back(To);
      F.Blocks[To].Preds.push_back(From);
      return MedVar::makeConst(F.Blocks[To].StartAddr, 8);
    };
    MedVar Flag = Value();
    Flag.Kind = MedVar::Param;
    Flag.RegOff =
        getTargetRegInfo(Image.Arch).integerParamRegs(Image.Format)[0];
    F.Params = {Flag};
    Add(0, NdOp::BRANCH, {}, {Edge(0, 1)});
    const MedVar First = Value();
    MedVar Current = First;
    for (int I = 1; I < Latch; I += 2) {
      const MedVar Condition = Value(1);
      Add(I, NdOp::INT_NOTEQUAL, Condition, {Flag, MedVar::makeConst(I, 8)});
      Add(I, NdOp::COND_BR, {}, {Edge(I, I + 2), Condition});
      Edge(I, I + 1);
      const MedVar Copy = Value();
      if (S == Shape::Changed && I == 1)
        Add(I + 1, NdOp::INT_AND, Copy, {Current, MedVar::makeConst(0xff, 8)});
      else
        Add(I + 1, NdOp::COPY, Copy, {Current});
      Add(I + 1, NdOp::BRANCH, {}, {Edge(I + 1, I + 2)});
      const MedVar Next = Value();
      F.Blocks[I + 2].Phis.push_back({Next, {{I, Current}, {I + 1, Copy}}});
      if (S == Shape::HandlerFirst) {
        auto &Args = F.Blocks[I + 2].Phis.back().Args;
        std::reverse(Args.begin(), Args.end());
      }
      Current = Next;
    }
    F.Blocks[1].Phis.push_back(
        {First, {{0, address(Image, DataVA)}, {Latch, Current}}});
    const MedVar Byte = Value(1);
    Add(Latch, NdOp::LOAD, Byte, {Current});
    const MedVar More = Value(1);
    Add(Latch, NdOp::INT_NOTEQUAL, More, {Byte, MedVar::makeConst(0, 1)});
    Add(Latch, NdOp::COND_BR, {}, {Edge(Latch, 1), More});
    Edge(Latch, Latch + 1);
    Add(Latch + 1, NdOp::RETURN, {}, {Byte});

    llvm::LLVMContext Context;
    MedLLVMEmitter Emitter;
    MedLLVMEmitterTestPeer::limitLiteralAudit(
        Emitter, S == Shape::Exhausted ? 1 : 4 * Joins);
    testing::internal::CaptureStderr();
    auto Module = Emitter.emit({F}, Context, "direct-data", Image.Arch, {},
                               &Image, Image.Format);
    const std::string Diagnostic = testing::internal::GetCapturedStderr();
    if (S == Shape::Changed || S == Shape::Exhausted) {
      EXPECT_EQ(Module, nullptr);
      EXPECT_NE(Diagnostic.find("ambiguous reachable read-only table-base"),
                std::string::npos)
          << Diagnostic;
    } else {
      ASSERT_NE(Module, nullptr) << Diagnostic;
      EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    }
  }
}

TEST(MedLLVMDirectData, AMergeWebOfRuntimeValuesNamesNoLiteralTable) {
  // libzstd's match finders read through a cursor, loaded from the caller's
  // record, that loop phis and selections merge many times over. Where only
  // address-provenance occurrences name the image's objects, an address
  // reaching no such constant names no literal table, so the read is the
  // cursor's, however deep the merges; the audit that walks every path ran out
  // of budget on them instead. A web that does reach an address keeps that
  // audit.
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool ReachesAnAddress : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(ReachesAnAddress ? "reaches an address" : "runtime only");
        BinaryImage Image = image(A, Format);
        Image.LoadsAtLinkAddress = false;
        Segment Table;
        Table.VA = 0x5000;
        Table.Size = Table.FileSz = 0x40;
        Table.Data.assign(Table.Size, 0x5a);
        Table.Flags = SegmentFlags::Readable;
        Image.Segments.push_back(Table);

        MedFunc F = function(Image);
        F.CC = A == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                  : CallingConv::SysV_AMD64;
        F.ReturnType = NdType::makeInt(1, false);
        F.Blocks.resize(3);
        for (int Id = 0; Id < 3; ++Id) {
          F.Blocks[Id].Id = Id;
          F.Blocks[Id].StartAddr = CodeVA + Id * 0x40;
          F.Blocks[Id].EndAddr = CodeVA + Id * 0x40 + 0x40;
        }
        F.FrameSize = 16;
        F.Blocks[0].Succs = {1};
        F.Blocks[1].Preds = {0, 1};
        F.Blocks[1].Succs = {1, 2};
        F.Blocks[2].Preds = {1};
        int NextId = 0;
        auto Value = [&](unsigned Size = 8) {
          MedVar V;
          V.Kind = MedVar::Temp;
          V.TheArch = A;
          V.Id = NextId++;
          V.SSAVer = 1;
          V.Size = Size;
          return V;
        };
        auto Add = [&](int Block, NdOp Opcode, MedVar Output,
                       std::initializer_list<MedVar> Inputs) {
          MedOp Op;
          Op.Opcode = Opcode;
          Op.Output = Output;
          Op.Addr = F.Blocks[Block].StartAddr + F.Blocks[Block].Ops.size();
          for (const MedVar &Input : Inputs)
            Op.addInput(Input);
          F.Blocks[Block].Ops.push_back(Op);
        };
        const auto &Registers = getTargetRegInfo(A).integerParamRegs(Format);
        MedVar Start = Value();
        Start.Kind = MedVar::Param;
        Start.RegOff = Registers[0];
        MedVar Flag = Value();
        Flag.Kind = MedVar::Param;
        Flag.RegOff = Registers[1];
        F.Params = {Start, Flag};

        // The cursor starts at a pointer the caller's record holds, kept in a
        // frame slot that a narrower store then writes in part, so no
        // reaching store proves what the reload reads.
        MedVar Loaded = Value();
        Add(0, NdOp::LOAD, Loaded, {Start});
        MedVar Initial = Loaded;
        if (ReachesAnAddress) {
          Initial = Value();
          Add(0, NdOp::INT_ADD, Initial,
              {Loaded, MedVar::makeConst(Table.VA, 8,
                                         ConstantAddressProvenance::DataAddress,
                                         Table.VA)});
        }
        MedVar StackPointer = Value();
        StackPointer.Kind = MedVar::Reg;
        StackPointer.RegOff = getTargetRegInfo(A).StackPointer;
        StackPointer.SSAVer = 0;
        MedVar Slot = Value();
        Add(0, NdOp::INT_ADD, Slot,
            {StackPointer,
             MedVar::makeConst(uint64_t(-16), 8,
                               ConstantAddressProvenance::Scalar)});
        Add(0, NdOp::STORE, {}, {Slot, Initial});
        Add(0, NdOp::STORE, {},
            {Slot, MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar)});
        MedVar Reloaded = Value();
        Add(0, NdOp::LOAD, Reloaded, {Slot});
        Add(0, NdOp::BRANCH, {}, {MedVar::makeConst(CodeVA + 0x40, 8)});
        // The cursor steps through the loop; each level selects it or its
        // neighbour, naming the level below twice.
        MedVar Cursor = Value();
        MedVar Next = Value();
        F.Blocks[1].Phis.push_back({Cursor, {{0, Reloaded}, {1, Next}}});
        MedVar Condition = Value(1);
        Add(1, NdOp::INT_NOTEQUAL, Condition,
            {Flag, MedVar::makeConst(0, 8, ConstantAddressProvenance::Scalar)});
        MedVar Level = Cursor;
        for (int Depth = 0; Depth < 14; ++Depth) {
          MedVar Neighbour = Value();
          Add(1, NdOp::INT_ADD, Neighbour,
              {Level,
               MedVar::makeConst(4, 8, ConstantAddressProvenance::Scalar)});
          MedVar Selected = Value();
          Add(1, NdOp::SELECT, Selected, {Condition, Level, Neighbour});
          Level = Selected;
        }
        MedVar Byte = Value(1);
        Add(1, NdOp::LOAD, Byte, {Level});
        Add(1, NdOp::INT_ADD, Next,
            {Cursor,
             MedVar::makeConst(8, 8, ConstantAddressProvenance::Scalar)});
        MedVar More = Value(1);
        Add(1, NdOp::INT_NOTEQUAL, More,
            {Byte, MedVar::makeConst(0, 1, ConstantAddressProvenance::Scalar)});
        Add(1, NdOp::COND_BR, {}, {MedVar::makeConst(CodeVA + 0x40, 8), More});
        MedVar Result = Value(1);
        Result.Kind = MedVar::Reg;
        Result.RegOff = getTargetRegInfo(A).IntReturnReg;
        Add(2, NdOp::COPY, Result, {Byte});
        Add(2, NdOp::RETURN, {}, {Result});

        // A small audit budget stands for the web a real loop nest builds.
        llvm::LLVMContext Context;
        MedLLVMEmitter Emitter;
        MedLLVMEmitterTestPeer::limitLiteralAudit(Emitter, 8);
        testing::internal::CaptureStderr();
        auto Module = Emitter.emit({F}, Context, "direct-data", Image.Arch, {},
                                   &Image, Image.Format);
        const std::string Diagnostic = testing::internal::GetCapturedStderr();
        if (Module)
          EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
        if (ReachesAnAddress) {
          EXPECT_EQ(Module, nullptr);
          EXPECT_NE(Diagnostic.find("ambiguous reachable read-only table-base"),
                    std::string::npos)
              << Diagnostic;
          continue;
        }
        ASSERT_NE(Module, nullptr) << Diagnostic;
      }
}

TEST(MedLLVMDirectData, SourceIndexesOnlyTheDeclaredCallableArray) {
  // A data pointer outside a mutable callback array says nothing about its
  // elements. The declaration supplies the extent, never a static target.
  constexpr va_t Target = 0x1888;
  struct TableDebug : NullDebugContext {
    DataObjectSym Table;
    std::optional<DataObjectSym> resolveDataObject(va_t VA) const override {
      return Table.Addr == VA ? std::optional(Table) : std::nullopt;
    }
  } Debug;
  enum Case {
    Declared,
    ShiftScale,
    Native,
    Missing,
    DataArray,
    WrongSize,
    Interior,
    Conflicting,
    MissingSlot,
    Strided,
    Shifted
  };
  for (Case C : {Declared, ShiftScale, Native, Missing, DataArray, WrongSize,
                 Interior, Conflicting, MissingSlot, Strided, Shifted}) {
    SCOPED_TRACE(C);
    BinaryImage Image = image();
    Image.LoadsAtLinkAddress = false;
    Segment &Data = Image.Segments.back();
    Section Records;
    Records.Name = ".data";
    Records.VA = Data.VA;
    Records.Size = Records.FileSz = Data.Size;
    Records.Flags = Data.Flags;
    Image.Sections.push_back(Records);
    auto Put = [&](va_t Slot, va_t Value) {
      for (unsigned I = 0; I != 8; ++I)
        Data.Data[Slot - DataVA + I] = static_cast<uint8_t>(Value >> (8 * I));
    };
    for (va_t Slot : {FlagVA, FlagVA + 8}) {
      Put(Slot, Target);
      Image.CodePtrRelocSlots.insert(Slot);
    }
    Put(FlagVA + 16, DataVA);
    Image.DataPtrRelocSlots.insert(FlagVA + 16);
    if (C == Conflicting)
      Image.DataPtrRelocSlots.insert(FlagVA + 8);
    if (C == MissingSlot)
      Image.CodePtrRelocSlots.erase(FlagVA + 8);
    auto Element = C == DataArray ? NdType::makeVoid()
                                  : NdType::makeFunc(NdType::makeVoid());
    Debug.Table.Name = "actions";
    Debug.Table.Addr = FlagVA;
    Debug.Table.Size = C == WrongSize ? 8 : 16;
    Debug.Table.Type = NdType::makeArray(NdType::makePtr(Element), 2, 16);

    MedFunc F = function(Image);
    auto Temp = [](int Id) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.TheArch = Arch::X64;
      V.Id = Id;
      V.SSAVer = 1;
      V.Size = 8;
      return V;
    };
    auto Add = [&](NdOp Opcode, MedVar Output,
                   std::initializer_list<MedVar> Inputs) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Addr = F.Entry + F.Blocks.front().Ops.size();
      Op.Output = Output;
      for (const MedVar &Input : Inputs)
        Op.addInput(Input);
      F.Blocks.front().Ops.push_back(Op);
    };
    auto Number = [](uint64_t N) {
      return MedVar::makeConst(N, 8, ConstantAddressProvenance::Scalar);
    };
    MedVar Index = Temp(1);
    Index.Kind = MedVar::Reg;
    Index.RegOff =
        getTargetRegInfo(Image.Arch).integerParamRegs(Image.Format)[0];
    F.Params.push_back(Index);
    if (C == Shifted) {
      Add(NdOp::INT_ADD, Temp(2), {Index, Number(1)});
      Index = Temp(2);
    }
    if (C == ShiftScale)
      Add(NdOp::INT_LEFT, Temp(3), {Index, Number(3)});
    else
      Add(NdOp::INT_MULT, Temp(3), {Index, Number(C == Strided ? 24 : 8)});
    Add(NdOp::INT_ADD, Temp(4),
        {address(Image, C == Interior ? FlagVA + 8 : FlagVA), Temp(3)});
    Add(NdOp::LOAD, Temp(5), {Temp(4)});
    Add(NdOp::INDIR_CALL, {}, {Temp(5)});
    finish(F, Image);
    MedFunc Called = function(Image, Target);
    finish(Called, Image);
    MedLLVMEmitter Emitter;
    if (C != Native) {
      Emitter.setAnalysisRecoveryForSource(true);
      Emitter.setPreserveUnknownSourceValues(true);
    }
    if (C != Missing)
      Emitter.setDebugContext(&Debug);
    llvm::LLVMContext Context;
    testing::internal::CaptureStderr();
    auto Module = Emitter.emit({F, Called}, Context, "callbacks", Image.Arch,
                               {}, &Image, Image.Format);
    const std::string Diagnostic = testing::internal::GetCapturedStderr();
    if (C != Declared && C != ShiftScale) {
      EXPECT_EQ(Module, nullptr) << Diagnostic;
      continue;
    }
    EXPECT_NE(Module, nullptr) << Diagnostic;
    if (!Module)
      continue;
    EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    ASSERT_TRUE(Module->getFunction("probe"));
    bool Indirect = false;
    for (auto &Block : *Module->getFunction("probe"))
      for (auto &I : Block)
        if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&I))
          Indirect |= Call->isIndirectCall();
    EXPECT_TRUE(Indirect);
  }
}

TEST(MedLLVMDirectData, ASentinelWalkCallsOnlyTheRecordsBeforeTheSentinel) {
  // gawk calls each record's hook in a do-while walk, `do (p->hook) ();
  // while ((++p)->name);`, over records relocations fix. The walk reads the
  // hooks of the records before the first unnamed one, all functions, and
  // never the data pointer that follows that sentinel in the same section.
  // Records the program may rewrite name no sentinel the image can show.
  constexpr va_t TableVA = 0x6000, Target = 0x1888;
  constexpr unsigned Record = 0x10, Named = 3;
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Mutable : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Mutable ? "mutable records" : "fixed records");
        BinaryImage Image = image(A, Format);
        Image.LoadsAtLinkAddress = false;
        Segment Table;
        Table.VA = TableVA;
        Table.Size = Table.FileSz = 0x80;
        Table.Data.assign(Table.Size, 0);
        Table.Flags = SegmentFlags::Readable;
        if (Mutable)
          Table.Flags = Table.Flags | SegmentFlags::Writable;
        auto Word = [&](uint64_t Offset, uint64_t Value) {
          for (unsigned I = 0; I != 8; ++I)
            Table.Data[Offset + I] = static_cast<uint8_t>(Value >> (I * 8));
        };
        for (unsigned I = 0; I != Named; ++I) {
          Word(I * Record, TableVA + 0x70);
          Image.DataPtrRelocSlots.insert(TableVA + I * Record);
          Word(I * Record + 8, Target);
          Image.CodePtrRelocSlots.insert(TableVA + I * Record + 8);
        }
        // Past the sentinel, the hook column holds a data pointer.
        Word((Named + 1) * Record + 8, TableVA + 0x70);
        Image.DataPtrRelocSlots.insert(TableVA + (Named + 1) * Record + 8);
        Image.Segments.push_back(Table);
        Section Records;
        Records.Name = ".records";
        Records.VA = Table.VA;
        Records.Size = Records.FileSz = Table.Size;
        Records.Flags = Table.Flags;
        Image.Sections.push_back(Records);

        MedFunc F = function(Image);
        F.CC = A == Arch::AArch64 ? CallingConv::ARM_AAPCS
                                  : CallingConv::SysV_AMD64;
        F.Blocks.resize(3);
        for (int Id = 0; Id < 3; ++Id) {
          F.Blocks[Id].Id = Id;
          F.Blocks[Id].StartAddr = CodeVA + Id * 0x40;
          F.Blocks[Id].EndAddr = CodeVA + Id * 0x40 + 0x40;
        }
        F.Blocks[0].Succs = {1};
        F.Blocks[1].Preds = {0, 1};
        F.Blocks[1].Succs = {1, 2};
        F.Blocks[2].Preds = {1};
        int NextId = 0;
        auto Value = [&](unsigned Size = 8) {
          MedVar V;
          V.Kind = MedVar::Temp;
          V.TheArch = A;
          V.Id = NextId++;
          V.SSAVer = 1;
          V.Size = Size;
          return V;
        };
        auto Add = [&](int Block, NdOp Opcode, MedVar Output,
                       std::initializer_list<MedVar> Inputs) {
          MedOp Op;
          Op.Opcode = Opcode;
          Op.Output = Output;
          Op.Addr = F.Blocks[Block].StartAddr + F.Blocks[Block].Ops.size();
          for (const MedVar &Input : Inputs)
            Op.addInput(Input);
          F.Blocks[Block].Ops.push_back(Op);
        };
        auto Number = [](uint64_t N, unsigned Size = 8) {
          return MedVar::makeConst(N, Size, ConstantAddressProvenance::Scalar);
        };
        Add(0, NdOp::BRANCH, {}, {Number(F.Blocks[1].StartAddr)});
        MedVar Cursor = Value();
        MedVar Next = Value();
        F.Blocks[1].Phis.push_back(
            {Cursor,
             {{0, MedVar::makeConst(TableVA, 8,
                                    ConstantAddressProvenance::DataAddress,
                                    TableVA)},
              {1, Next}}});
        MedVar HookSlot = Value();
        Add(1, NdOp::INT_ADD, HookSlot, {Cursor, Number(8)});
        MedVar Hook = Value();
        Add(1, NdOp::LOAD, Hook, {HookSlot});
        Add(1, NdOp::INDIR_CALL, {}, {Hook});
        Add(1, NdOp::INT_ADD, Next, {Cursor, Number(Record)});
        MedVar Name = Value();
        Add(1, NdOp::LOAD, Name, {Next});
        MedVar More = Value(1);
        Add(1, NdOp::INT_NOTEQUAL, More, {Name, Number(0)});
        Add(1, NdOp::COND_BR, {}, {Number(F.Blocks[1].StartAddr), More});
        Add(2, NdOp::RETURN, {}, {});
        MedFunc Hooked = function(Image, Target);
        finish(Hooked, Image);

        llvm::LLVMContext Context;
        testing::internal::CaptureStderr();
        auto Module = emit(Image, {F, Hooked}, Context);
        const std::string Diagnostic = testing::internal::GetCapturedStderr();
        if (Mutable) {
          EXPECT_EQ(Module, nullptr);
          EXPECT_NE(Diagnostic.find("has no complete code-slot role"),
                    std::string::npos)
              << Diagnostic;
          continue;
        }
        ASSERT_NE(Module, nullptr) << Diagnostic;
      }
}

TEST(MedLLVMDirectData, AnUnboundedIndexCallsThroughATableTheLoaderFixes) {
  // `return table[index](x);`, where nothing in the function bounds the index
  // and a data pointer and numbers follow the table.  The loader alone sets
  // those words and names each object of the image by a relocation, so the
  // rebuilt word is the original's whichever the index selects.  That fails
  // where the program can write the table, where a number may be an address,
  // where a relocated word is none of the known pointers, where the call does
  // not go to the word itself, and where no word is a function's.
  // With a bounded index, require a callable role for each selected slot.
  // Check the same range through a temporary and a register.
  constexpr va_t TableVA = 0x6000, First = 0x1100, Second = 0x1200;
  enum Variant {
    Fixed,
    Writable,
    LinkedInPlace,
    UnknownRelocation,
    Adjusted,
    NoFunction,
    BothFunctions,
    Mixed,
    MixedRegister,
    Missing,
    Variants
  };
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (int V = Fixed; V != Variants; ++V) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(V);
        BinaryImage Image = image(A, Format);
        Image.LoadsAtLinkAddress = V == LinkedInPlace;
        Segment Table;
        Table.VA = TableVA;
        Table.Size = Table.FileSz = 0x40;
        Table.Data.assign(Table.Size, 0);
        Table.Flags = SegmentFlags::Readable;
        if (V == Writable)
          Table.Flags = Table.Flags | SegmentFlags::Writable;
        unsigned Words = 0;
        auto Word = [&](uint64_t Value, std::set<uint64_t> *Slots = nullptr) {
          for (unsigned I = 0; I != 8; ++I)
            Table.Data[Words * 8 + I] = static_cast<uint8_t>(Value >> (I * 8));
          if (Slots)
            Slots->insert(TableVA + Words * 8);
          ++Words;
        };
        if (V != NoFunction) {
          Word(First, &Image.CodePtrRelocSlots);
          Word(Second, V == Missing ? nullptr : &Image.CodePtrRelocSlots);
        }
        Word(TableVA + 0x38, &Image.DataPtrRelocSlots);
        Word(7);
        if (V == UnknownRelocation) {
          BaseRelocation Unknown;
          Unknown.Address = TableVA + Words * 8;
          Image.BaseRelocations.push_back(Unknown);
        }
        Image.Segments.push_back(Table);
        Section Constants;
        Constants.Name = ".constants";
        Constants.VA = Table.VA;
        Constants.Size = Constants.FileSz = Table.Size;
        Constants.Flags = Table.Flags;
        Image.Sections.push_back(Constants);

        const auto Registers = getTargetRegInfo(A).integerParamRegs(Format);
        const CallingConv CC = A == Arch::AArch64 ? CallingConv::ARM_AAPCS
                               : Format == BinaryFormat::COFF
                                   ? CallingConv::Win64
                                   : CallingConv::SysV_AMD64;
        auto Parameter = [&](unsigned Position) {
          MedVar P;
          P.Kind = MedVar::Param;
          P.TheArch = A;
          P.Id = Position;
          P.Size = 8;
          P.RegOff = Registers[Position];
          return P;
        };
        auto Value = [&](int Id) {
          MedVar T;
          T.Kind = MedVar::Temp;
          T.TheArch = A;
          T.Id = Id;
          T.SSAVer = 1;
          T.Size = 8;
          return T;
        };
        auto Number = [](uint64_t N) {
          return MedVar::makeConst(N, 8, ConstantAddressProvenance::Scalar);
        };
        auto Add = [](MedFunc &F, NdOp Opcode, MedVar Output,
                      std::initializer_list<MedVar> Inputs) {
          MedOp Op;
          Op.Opcode = Opcode;
          Op.Output = Output;
          Op.Addr = F.Entry + 4 * F.Blocks.front().Ops.size();
          for (const MedVar &Input : Inputs)
            Op.addInput(Input);
          F.Blocks.front().Ops.push_back(Op);
        };
        MedVar Result = Value(20);
        Result.Kind = MedVar::Reg;
        Result.RegOff = getTargetRegInfo(A).IntReturnReg;

        MedFunc F = function(Image);
        F.Name = "through_table";
        F.CC = CC;
        F.ReturnType = NdType::makeInt(8, false);
        F.Params = {Parameter(0), Parameter(1)};
        MedVar Index = F.Params[0];
        if (V == BothFunctions || V == Mixed || V == MixedRegister ||
            V == Missing) {
          Index = Value(9);
          const uint64_t Mask = V == Mixed || V == MixedRegister ? 3 : 1;
          Add(F, NdOp::INT_AND, Index, {F.Params[0], Number(Mask)});
        }
        Add(F, NdOp::INT_MULT, Value(10), {Index, Number(8)});
        MedVar Address = Value(11);
        if (V == MixedRegister) {
          Address.Kind = MedVar::Reg;
          Address.RegOff = Registers[0];
        }
        Add(F, NdOp::INT_ADD, Address,
            {MedVar::makeConst(TableVA, 8,
                               ConstantAddressProvenance::DataAddress, TableVA),
             Value(10)});
        Add(F, NdOp::LOAD, Value(12), {Address});
        MedVar Target = Value(12);
        if (V == Adjusted) {
          Target = Value(13);
          Add(F, NdOp::INT_ADD, Target, {Value(12), Number(4)});
        }
        MedCallInfo Call;
        Call.BlockId = 0;
        Call.OpIdx = static_cast<int>(F.Blocks.front().Ops.size());
        Call.IsIndirect = true;
        Call.Args = {F.Params[1]};
        F.CallInfos.push_back(Call);
        Add(F, NdOp::INDIR_CALL, Result, {Target});
        Add(F, NdOp::RETURN, {}, {Result});
        std::vector<MedFunc> Functions{F};
        for (const va_t Entry : {First, Second}) {
          MedFunc Callee = function(Image, Entry);
          Callee.Name = Entry == First ? "first" : "second";
          Callee.CC = CC;
          Callee.ReturnType = NdType::makeInt(8, false);
          Callee.Params = {Parameter(0)};
          Add(Callee, NdOp::INT_ADD, Result,
              {Callee.Params[0], Number(Entry == First ? 1 : 100)});
          Add(Callee, NdOp::RETURN, {}, {Result});
          Functions.push_back(Callee);
        }

        llvm::LLVMContext Context;
        testing::internal::CaptureStderr();
        auto Module = emit(Image, Functions, Context);
        const std::string Diagnostic = testing::internal::GetCapturedStderr();
        if (V != Fixed && V != BothFunctions) {
          EXPECT_EQ(Module, nullptr);
          EXPECT_NE(Diagnostic.find("has no complete code-slot role"),
                    std::string::npos)
              << Diagnostic;
          continue;
        }
        ASSERT_NE(Module, nullptr) << Diagnostic;
        CEmitterOptions Options;
        Options.TheArch = A;
        Options.Format = Format;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(
            LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
        Out.flush();
        Source += R"c(
int main(void) {
  return through_table(0, 10) != 11 || through_table(1, 10) != 110;
}
)c";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source, {Level, "-fsanitize=address,undefined",
                       "-fno-sanitize-recover=all"});
      }
}

TEST(MedLLVMDirectData, MutableMirrorPointerSurvivesRepeatedCalls) {
#if !defined(__aarch64__) && !defined(__arm64__)
  GTEST_SKIP() << "The independent assembly oracle requires an AArch64 host";
#else
  BinaryImage Image = image(Arch::AArch64, BinaryFormat::MachO);
  Image.Segments.front().VA = 0;
  Image.Segments.front().Size = Image.Segments.front().FileSz = 0x2000;
  Image.Segments.front().Data.resize(0x2000);
  MedFunc F =
      runtimeMirrorMerge(Image, MirrorPointerForm::AddressCopy, true, false);
  auto Value = [&](int Id, unsigned Size = 8) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = Image.Arch;
    V.Id = Id;
    V.SSAVer = 1;
    V.Size = Size;
    return V;
  };
  auto Scalar = [](uint64_t Bits, unsigned Size = 8) {
    return MedVar::makeConst(Bits, Size, ConstantAddressProvenance::Scalar);
  };
  auto ArchitecturalAddress = [](va_t VA) {
    return MedVar::makeConst(VA, 8, ConstantAddressProvenance::Address);
  };
  auto Op = [](NdOp Opcode, MedVar Output,
               std::initializer_list<MedVar> Inputs) {
    MedOp Result;
    Result.Opcode = Opcode;
    Result.Output = Output;
    for (const MedVar &Input : Inputs)
      Result.addInput(Input);
    return Result;
  };
  const MedVar Base = ArchitecturalAddress(DataVA + 0x20);
  const MedVar Cell = address(Image, DataVA + 0x10);
  const MedVar Delta = address(Image, DataVA + 0x60);
  // A persisted pointer outranks the caller's fallback. The first invocation
  // can initialize the cell; every subsequent one consumes the stored value.
  for (MedOp &Operation : F.Blocks[0].Ops)
    if (Operation.Opcode == NdOp::INT_NOTEQUAL)
      Operation.Inputs[0] = Value(22);
  F.Blocks[3].Phis.front().Args[1].second = Value(22);
  F.Blocks[0].Ops.insert(
      F.Blocks[0].Ops.begin(),
      {Op(NdOp::LOAD, Value(20), {Cell}),
       Op(NdOp::INT_NOTEQUAL, Value(21, 1), {Value(20), Scalar(0)}),
       Op(NdOp::SELECT, Value(22), {Value(21, 1), Value(20), F.Params[0]})});
  F.Blocks[3].Ops.front().Inputs[0] = Value(31);
  F.Blocks[3].Ops.insert(
      F.Blocks[3].Ops.begin(),
      {Op(NdOp::INT_EQUAL, Value(30, 1),
          {Value(4), ArchitecturalAddress(DataVA + 0x30)}),
       Op(NdOp::SELECT, Value(31), {Value(30, 1), Base, Value(4)})});
  auto &Exit = F.Blocks[5].Ops;
  const MedVar Result = Exit.front().Output;
  Exit = {Op(NdOp::INT_ADD, Value(32), {Value(31), Scalar(1)}),
          Op(NdOp::STORE, {}, {Cell, Value(32)}),
          Op(NdOp::SUBBYTES, Value(33, 4), {Value(32), Scalar(0)}),
          Op(NdOp::SUBBYTES, Value(34, 4), {Base, Scalar(0)}),
          Op(NdOp::INT_SUB, Value(35, 4), {Value(33, 4), Value(34, 4)}),
          Op(NdOp::STORE, {}, {Delta, Value(35, 4)}),
          Op(NdOp::CALL, Value(36), {Scalar(CodeVA + 0x300)}),
          Op(NdOp::COPY, Result, {Value(36)}),
          Op(NdOp::RETURN, {}, {Result})};
  MedCallInfo Call;
  Call.BlockId = 5;
  Call.OpIdx = 6;
  Call.TargetAddr = CodeVA + 0x300;
  Call.TargetName = "observe_pointer";
  Call.ArgumentsFromPrototype = true;
  Call.Args = {Value(32), Base, Value(35, 4)};
  F.CallInfos.push_back(Call);

  std::vector<MedFunc> Functions{F, function(Image, 0x1888)};
  finish(Functions.back(), Image);
  for (auto [Name, VA] : {std::pair{"static_base", DataVA + 0x20},
                          std::pair{"cursor_cell", DataVA + 0x10},
                          std::pair{"delta_cell", DataVA + 0x60}}) {
    MedFunc Accessor = function(Image, CodeVA + 0x100 + Functions.size() * 16);
    Accessor.Name = Name;
    Accessor.CC = CallingConv::ARM_AAPCS;
    Accessor.ReturnType = NdType::makeInt(8, false);
    Accessor.Blocks.front().Ops = {Op(NdOp::COPY, Result, {address(Image, VA)}),
                                   Op(NdOp::RETURN, {}, {Result})};
    Functions.push_back(std::move(Accessor));
  }
  llvm::LLVMContext Context;
  auto Module = emit(Image, Functions, Context);
  ASSERT_NE(Module, nullptr);
  Module->setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  llvm::SmallString<128> IRPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-mutable-pointer",
                                                  "ll", IRPath));
  llvm::FileRemover RemoveIR(IRPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream IR(IRPath, EC);
    ASSERT_FALSE(EC);
    Module->print(IR, nullptr);
  }
  const std::string Harness = R"c(
#include <stdint.h>
#include <string.h>
extern uint64_t probe(uint64_t, uint64_t, uint64_t);
extern uint64_t static_base(void), cursor_cell(void), delta_cell(void);
static uint64_t wanted_pointer, wanted_base;
static uint32_t wanted_delta;
static unsigned calls, bad_call;
uint64_t observe_pointer(uint64_t pointer, uint64_t base, uint32_t delta, ...) {
  ++calls;
  bad_call |= pointer != wanted_pointer || base != wanted_base ||
              delta != wanted_delta;
  return pointer;
}
static uint64_t original(uint8_t **cell, uint8_t *runtime, uint8_t *base,
                         uint32_t *delta, uint64_t index, uint64_t laps) {
  uintptr_t result;
  __asm__ volatile(
      "ldr x8, [%x[cell]]\n"
      "cmp x8, #0\n"
      "csel x8, x8, %x[runtime], ne\n"
      "cmp x8, #0\n"
      "csel x8, x8, %x[base], ne\n"
      "mov x9, #0\n"
      "1:\n"
      "add x12, %x[base], #16\n"
      "cmp x8, x12\n"
      "csel x8, %x[base], x8, eq\n"
      "ldrb w10, [x8, #2]\n"
      "mov w11, #0x5a\n"
      "eor w11, w10, w11\n"
      "strb w11, [x8, #2]\n"
      "add x9, x9, #1\n"
      "cmp x9, %x[laps]\n"
      "b.hs 2f\n"
      "add x8, %x[base], %x[index]\n"
      "b 1b\n"
      "2:\n"
      "add %x[result], x8, #1\n"
      "str %x[result], [%x[cell]]\n"
      "sub w12, %w[result], %w[base]\n"
      "str w12, [%x[delta]]\n"
      : [result] "=&r"(result)
      : [cell] "r"(cell), [runtime] "r"(runtime), [base] "r"(base),
        [delta] "r"(delta), [index] "r"(index), [laps] "r"(laps)
      : "x8", "x9", "x10", "x11", "x12", "cc", "memory");
  return observe_pointer(result, (uintptr_t)base, *delta);
}
static uint8_t *initial(unsigned kind, uint8_t *base, uint8_t *runtime) {
  return kind < 2 ? 0 : kind == 2 ? base + 8 : kind == 3 ? base + 16
                    : runtime + 8;
}
static uint8_t *counterpart(uint8_t *p, uint8_t *expected_static,
                            uint8_t *expected_runtime, uint8_t *base,
                            uint8_t *runtime) {
  for (unsigned i = 0; i < 32; ++i) {
    if (p == expected_static + i) return base + i;
    if (p == expected_runtime + i) return runtime + i;
  }
  return 0;
}
int main(void) {
  uint8_t *rebuilt_static = (uint8_t *)(uintptr_t)static_base();
  uint8_t **rebuilt_cell = (uint8_t **)(uintptr_t)cursor_cell();
  uint32_t *rebuilt_delta = (uint32_t *)(uintptr_t)delta_cell();
  for (unsigned seed = 0; seed < 4; ++seed)
    for (unsigned kind = 0; kind < 6; ++kind)
      for (unsigned index = 0; index < 16; ++index)
        for (unsigned laps = 1; laps <= 4; ++laps) {
          uint8_t original_static[32], expected_static[32];
          uint8_t original_runtime[32], rebuilt_runtime[32], expected_runtime[32];
          for (unsigned i = 0; i < 32; ++i) {
            expected_static[i] = original_static[i] = rebuilt_static[i] =
                (uint8_t)(seed * 17 + i * 7);
            expected_runtime[i] = original_runtime[i] = rebuilt_runtime[i] =
                (uint8_t)(seed * 31 + i * 13);
          }
          uint8_t *original_cell = initial(kind, original_static, original_runtime);
          uint8_t *expected_cell = initial(kind, expected_static, expected_runtime);
          *rebuilt_cell = initial(kind, rebuilt_static, rebuilt_runtime);
          uint8_t *op = kind == 1 ? original_runtime : kind == 5 ? original_static : 0;
          uint8_t *rp = kind == 1 ? rebuilt_runtime : kind == 5 ? rebuilt_static : 0;
          uint8_t *ep = kind == 1 ? expected_runtime : kind == 5 ? expected_static : 0;
          for (unsigned round = 0; round < 5; ++round) {
            uint8_t *p = expected_cell ? expected_cell : ep ? ep : expected_static;
            for (unsigned iteration = 0; iteration < laps; ++iteration) {
              if (p == expected_static + 16) p = expected_static;
              p[2] ^= 0x5a;
              if (iteration + 1 < laps) p = expected_static + index;
            }
            expected_cell = p + 1;
            uint8_t *onext = counterpart(expected_cell, expected_static,
                expected_runtime, original_static, original_runtime);
            uint8_t *rnext = counterpart(expected_cell, expected_static,
                expected_runtime, rebuilt_static, rebuilt_runtime);
            if (!onext || !rnext) return 1;
            uint32_t original_delta = 0;
            wanted_pointer = (uintptr_t)onext;
            wanted_base = (uintptr_t)original_static;
            wanted_delta = (uint32_t)wanted_pointer - (uint32_t)wanted_base;
            if (original(&original_cell, op, original_static, &original_delta,
                         index, laps) != wanted_pointer) return 2;
            if (original_cell != onext || original_delta != wanted_delta) return 3;
            wanted_pointer = (uintptr_t)rnext;
            wanted_base = (uintptr_t)rebuilt_static;
            wanted_delta = (uint32_t)wanted_pointer - (uint32_t)wanted_base;
            if (probe((uintptr_t)rp, index, laps) != wanted_pointer) return 4;
            if (*rebuilt_cell != rnext || *rebuilt_delta != wanted_delta) return 5;
            if (memcmp(original_static, expected_static, 32) ||
                memcmp(rebuilt_static, expected_static, 32)) return 6;
            if (memcmp(original_runtime, expected_runtime, 32) ||
                memcmp(rebuilt_runtime, expected_runtime, 32)) return 7;
            if (bad_call) return 8;
          }
        }
  return calls != 4 * 6 * 16 * 4 * 5 * 2;
}
)c";
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
  Out.flush();
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    source_call_execution_test::compileAndRun(
        Harness, {IRPath, Level, "-fsanitize=address,undefined",
                  "-fno-sanitize-recover=all"});
    source_call_execution_test::compileAndRun(
        Source + Harness,
        {Level, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"});
  }
#endif
}

TEST(MedLLVMDirectData, RuntimeMirrorLoopMatchesNativeMemoryEffects) {
#if !defined(__aarch64__) && !defined(__arm64__)
  GTEST_SKIP() << "The independent assembly oracle requires an AArch64 host";
#else
  BinaryImage Image = image(Arch::AArch64, BinaryFormat::MachO);
  MedFunc F = runtimeMirrorMerge(Image, MirrorPointerForm::Copy, true, false);
  MedFunc Target = function(Image, 0x1888);
  finish(Target, Image);
  MedFunc Base = function(Image, CodeVA + 0x100);
  Base.Name = "static_base";
  Base.CC = CallingConv::ARM_AAPCS;
  Base.ReturnType = NdType::makeInt(8, false);
  MedVar Result;
  Result.Kind = MedVar::Reg;
  Result.TheArch = Image.Arch;
  Result.Id = 0;
  Result.SSAVer = 1;
  Result.Size = 8;
  Result.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
  MedOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Output = Result;
  Copy.addInput(address(Image, DataVA + 0x20));
  Base.Blocks.front().Ops.push_back(Copy);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Result);
  Base.Blocks.front().Ops.push_back(Return);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F, Target, Base}, Context);
  ASSERT_TRUE(Module != nullptr);
  Module->setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
  llvm::SmallString<128> IRPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-mirror-loop", "ll", IRPath));
  llvm::FileRemover RemoveIR(IRPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream IR(IRPath, EC);
    ASSERT_FALSE(EC);
    Module->print(IR, nullptr);
  }
  const std::string Harness = R"c(
#include <stdint.h>
#include <string.h>
extern uint64_t probe(uint64_t, uint64_t, uint64_t);
extern uint64_t static_base(void);
static uint64_t original(uint8_t *runtime, uint8_t *base,
                         uint64_t index, uint64_t laps) {
  uint32_t result;
  __asm__ volatile(
      "cmp %x[runtime], #0\n"
      "csel x8, %x[runtime], %x[base], ne\n"
      "mov x9, #0\n"
      "1:\n"
      "ldrb w10, [x8, #2]\n"
      "mov w11, #0x5a\n"
      "eor w11, w10, w11\n"
      "strb w11, [x8, #2]\n"
      "add x9, x9, #1\n"
      "cmp x9, %x[laps]\n"
      "b.hs 2f\n"
      "add x8, %x[base], %x[index]\n"
      "b 1b\n"
      "2:\n"
      "mov %w[result], w10\n"
      : [result] "=&r"(result)
      : [runtime] "r"(runtime), [base] "r"(base),
        [index] "r"(index), [laps] "r"(laps)
      : "x8", "x9", "x10", "x11", "cc", "memory");
  return result;
}
int main(void) {
  uint8_t *rebuilt_static = (uint8_t *)(uintptr_t)static_base();
  for (unsigned seed = 0; seed < 16; ++seed)
    for (unsigned kind = 0; kind < 3; ++kind)
      for (unsigned index = 0; index < 16; ++index)
        for (unsigned laps = 1; laps <= 6; ++laps) {
          uint8_t original_static[32], expected_static[32];
          uint8_t original_runtime[32], rebuilt_runtime[32], expected_runtime[32];
          for (unsigned i = 0; i < 32; ++i) {
            expected_static[i] = original_static[i] = rebuilt_static[i] =
                (uint8_t)(seed * 17 + i * 7);
            expected_runtime[i] = original_runtime[i] = rebuilt_runtime[i] =
                (uint8_t)(seed * 31 + i * 13);
          }
          uint8_t *op = kind == 0 ? 0 : kind == 1 ? original_runtime
                                                   : original_static + 8;
          uint8_t *rp = kind == 0 ? 0 : kind == 1 ? rebuilt_runtime
                                                   : rebuilt_static + 8;
          uint8_t *ep = kind == 0 ? expected_static : kind == 1 ? expected_runtime
                                                                : expected_static + 8;
          uint64_t expected = 0;
          for (unsigned iteration = 0; iteration < laps; ++iteration) {
            expected = ep[2];
            ep[2] ^= 0x5a;
            ep = expected_static + index;
          }
          if (original(op, original_static, index, laps) != expected) return 1;
          if (probe((uintptr_t)rp, index, laps) != expected) return 2;
          if (memcmp(original_static, expected_static, 32) ||
              memcmp(rebuilt_static, expected_static, 32)) return 3;
          if (memcmp(original_runtime, expected_runtime, 32) ||
              memcmp(rebuilt_runtime, expected_runtime, 32)) return 4;
        }
  return 0;
}
)c";
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
  Out.flush();
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    source_call_execution_test::compileAndRun(
        Harness, {IRPath, Level, "-fsanitize=address,undefined",
                  "-fno-sanitize-recover=all"});
    source_call_execution_test::compileAndRun(
        Source + Harness,
        {Level, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"});
  }
#endif
}

namespace {

class LinkedDataDebug : public NullDebugContext {
public:
  std::pair<va_t, va_t> Region{FlagVA, FlagVA + 32};
  std::optional<std::pair<va_t, va_t>>
  readOnlyDataRegion(va_t Address) const override {
    return Address >= Region.first && Address < Region.second
               ? std::optional(Region)
               : std::nullopt;
  }
};

BinaryImage mixedDataInCode(Arch A, BinaryFormat Format) {
  BinaryImage Image = image(A, Format, false);
  auto &Data = Image.Segments.back();
  Data.Size = Data.FileSz = limits::kMaxSingleGlobalEmbedLen + 0x1000;
  Data.Data.resize(Data.Size);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.DataInCode.insert(FlagVA);
  Image.DataPtrRelocSlots.insert(FlagVA + 8);
  for (unsigned I = 0; I < Image.getPointerSize(); ++I)
    Data.Data[FlagVA + 8 - DataVA + I] =
        static_cast<uint8_t>((FlagVA + 24) >> (I * 8));
  return Image;
}

std::unique_ptr<llvm::Module> emitLinkedData(const BinaryImage &Image,
                                             llvm::LLVMContext &Context,
                                             const DebugContext *Debug,
                                             bool Reverse = false) {
  MedFunc Base = function(Image), Interior = function(Image, CodeVA + 0x100);
  auto ReturnAddress = [&](MedFunc &Function, va_t Address) {
    MedOp Copy;
    Copy.Opcode = NdOp::COPY;
    Copy.Addr = Function.Entry;
    Copy.Output.Kind = MedVar::Reg;
    Copy.Output.TheArch = Image.Arch;
    Copy.Output.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
    Copy.Output.Size = Image.getPointerSize();
    Copy.Output.Id = 1;
    Copy.Output.SSAVer = 1;
    Copy.addInput(address(Image, Address));
    Function.Blocks.front().Ops.push_back(Copy);
    finish(Function, Image, Address);
    Function.Blocks.front().Ops.back().Inputs[0] = Copy.Output;
  };
  ReturnAddress(Base, FlagVA);
  ReturnAddress(Interior, FlagVA + 4);
  std::vector<MedFunc> Functions{Base, Interior};
  if (Reverse)
    std::reverse(Functions.begin(), Functions.end());
  MedLLVMEmitter Emitter;
  Emitter.setDebugContext(Debug);
  return Emitter.emit(Functions, Context, "linked-data", Image.Arch, {}, &Image,
                      Image.Format);
}

} // namespace

TEST(MedLLVMDirectData, LinkedDataRegionMirrorsMixedRecordsAndInteriorAliases) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Reverse : {false, true}) {
        for (bool Relocated : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Reverse);
          SCOPED_TRACE(Relocated);
          BinaryImage Image = mixedDataInCode(A, Format);
          if (!Relocated)
            Image.DataPtrRelocSlots.clear();
          LinkedDataDebug Debug;
          llvm::LLVMContext Context;
          auto Module = emitLinkedData(Image, Context, &Debug, Reverse);
          ASSERT_NE(Module, nullptr);
          EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          auto *Storage = Module->getNamedGlobal("__nd_codeptr_3040");
          ASSERT_NE(Storage, nullptr);
          EXPECT_EQ(
              Module->getDataLayout().getTypeAllocSize(Storage->getValueType()),
              32u);
          for (const auto &[Name, Expected] :
               {std::pair{"probe", 0}, std::pair{"target", 4}}) {
            auto *Function = Module->getFunction(Name);
            promoteRegisters(*Function);
            auto *Return =
                llvm::cast<llvm::ReturnInst>(Function->back().getTerminator());
            auto *Cast =
                llvm::dyn_cast<llvm::ConstantExpr>(Return->getReturnValue());
            ASSERT_NE(Cast, nullptr);
            ASSERT_EQ(Cast->getOpcode(), llvm::Instruction::PtrToInt);
            int64_t Offset = 0;
            EXPECT_EQ(llvm::GetPointerBaseWithConstantOffset(
                          Cast->getOperand(0), Offset, Module->getDataLayout()),
                      Storage);
            EXPECT_EQ(Offset, Expected);
          }
          // The relocated member refers to the same storage at offset 24,
          // rather than retaining a numeric address in the original code
          // segment.
          auto *Initializer =
              llvm::dyn_cast<llvm::ConstantStruct>(Storage->getInitializer());
          ASSERT_NE(Initializer, nullptr);
          if (Relocated) {
            ASSERT_EQ(Initializer->getNumOperands(), 3u);
            auto *Pointer =
                llvm::dyn_cast<llvm::ConstantExpr>(Initializer->getOperand(1));
            ASSERT_NE(Pointer, nullptr);
            ASSERT_EQ(Pointer->getOpcode(), llvm::Instruction::PtrToInt);
            int64_t Offset = 0;
            EXPECT_EQ(
                llvm::GetPointerBaseWithConstantOffset(
                    Pointer->getOperand(0), Offset, Module->getDataLayout()),
                Storage);
            EXPECT_EQ(Offset, 24);
          } else {
            ASSERT_EQ(Initializer->getNumOperands(), 1u);
            const auto *Bytes = llvm::dyn_cast<llvm::ConstantDataSequential>(
                Initializer->getOperand(0));
            ASSERT_NE(Bytes, nullptr);
            for (unsigned I = 0; I != 32; ++I)
              EXPECT_EQ(Bytes->getElementAsInteger(I),
                        Image.Segments.back().Data[FlagVA - DataVA + I]);
          }
        }
      }
}

TEST(MedLLVMDirectData, LinkedDataRegionRequiresCompletePointerStorage) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    const unsigned HalfPointer = getTargetRegInfo(A).PointerSize / 2;
    for (va_t Slot : {FlagVA - HalfPointer, FlagVA + 8 + HalfPointer,
                      FlagVA + 32 - HalfPointer}) {
      BinaryImage Image = mixedDataInCode(A, BinaryFormat::COFF);
      Image.DataPtrRelocSlots.insert(Slot);
      LinkedDataDebug Debug;
      llvm::LLVMContext Context;
      EXPECT_EQ(emitLinkedData(Image, Context, &Debug), nullptr);
    }
  }
}

TEST(MedLLVMDirectData, LinkedDataRegionRetainsExtentAndTargetRefusals) {
  for (unsigned Case = 0; Case != 4; ++Case) {
    SCOPED_TRACE(Case);
    BinaryImage Image = mixedDataInCode(Arch::X64, BinaryFormat::COFF);
    LinkedDataDebug Debug;
    if (Case == 1)
      Debug.Region.second =
          Debug.Region.first + limits::kMaxSingleGlobalEmbedLen + 1;
    if (Case == 2)
      Debug.Region.second = DataVA + Image.Segments.back().Data.size() + 1;
    if (Case == 3) {
      Image.CodePtrRelocSlots.insert(FlagVA + 16);
      for (unsigned I = 0; I != 8; ++I)
        Image.Segments.back().Data[FlagVA + 16 - DataVA + I] =
            static_cast<uint8_t>(uint64_t(0x1888) >> (I * 8));
    }
    llvm::LLVMContext Context;
    EXPECT_EQ(emitLinkedData(Image, Context, Case == 0 ? nullptr : &Debug),
              nullptr);
  }
}

TEST(MedLLVMDirectData, OriginalImageCursorsIgnoreUnrelatedPointerRelocations) {
  for (Arch A : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned SegmentPrefix : {0u, 0x100u})
        for (auto Provenance : {ConstantAddressProvenance::Address,
                                ConstantAddressProvenance::DataAddress,
                                ConstantAddressProvenance::AddressFragment}) {
          if (Provenance == ConstantAddressProvenance::AddressFragment &&
              A != Arch::AArch64)
            continue;
          if (SegmentPrefix &&
              Provenance != ConstantAddressProvenance::AddressFragment)
            continue;
          SCOPED_TRACE(SegmentPrefix);
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(static_cast<int>(Provenance));
          BinaryImage Image = image(A, Format);
          Image.Segments.back().VA += SegmentPrefix;
          const va_t BaseVA =
              Provenance == ConstantAddressProvenance::AddressFragment ? DataVA
                                                                       : FlagVA;
          const va_t CursorVA = BaseVA + SegmentPrefix;
          MedFunc F = function(Image);
          F.Name = "advance_cursor";
          F.ReturnType = NdType::makeInt(8, false);
          F.Blocks.resize(3);
          for (int I = 0; I != 3; ++I) {
            F.Blocks[I].Id = I;
            F.Blocks[I].StartAddr = CodeVA + I * 0x20;
            F.Blocks[I].EndAddr = CodeVA + (I + 1) * 0x20;
          }
          F.Blocks[0].Succs = {1};
          F.Blocks[1].Preds = {0, 1};
          F.Blocks[1].Succs = {1, 2};
          F.Blocks[2].Preds = {1};
          auto Value = [&](int Id, unsigned Size = 8) {
            MedVar V;
            V.Kind = MedVar::Temp;
            V.TheArch = A;
            V.Id = Id;
            V.SSAVer = 1;
            V.Size = Size;
            return V;
          };
          auto Scalar = [](uint64_t Bits, unsigned Size = 8) {
            return MedVar::makeConst(Bits, Size,
                                     ConstantAddressProvenance::Scalar);
          };
          auto Add = [&](unsigned Block, NdOp Opcode, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
            MedOp Op;
            Op.Opcode = Opcode;
            Op.Output = Output;
            Op.Addr = F.Blocks[Block].StartAddr + F.Blocks[Block].Ops.size();
            for (const auto &Input : Inputs)
              Op.addInput(Input);
            F.Blocks[Block].Ops.push_back(Op);
          };
          MedVar Count = Value(0);
          Count.Kind = MedVar::Param;
          Count.RegOff = getTargetRegInfo(A).integerParamRegs(Format)[0];
          F.Params.push_back(Count);
          Add(0, NdOp::COPY, Value(11),
              {MedVar::makeConst(BaseVA, 8, Provenance)});
          Add(0, NdOp::INT_ADD, Value(1), {Value(11), Scalar(SegmentPrefix)});
          Add(0, NdOp::INT_ADD, Value(10), {Value(1), Count});
          Add(0, NdOp::BRANCH, {}, {Scalar(F.Blocks[1].StartAddr)});
          F.Blocks[1].Phis.push_back(
              {Value(2), {{0, Value(1)}, {1, Value(3)}}});
          F.Blocks[1].Phis.push_back(
              {Value(4), {{0, Scalar(0)}, {1, Value(5)}}});
          Add(1, NdOp::LOAD, Value(6, 1), {Value(2)});
          Add(1, NdOp::INT_XOR, Value(7, 1), {Value(6, 1), Scalar(0x5a, 1)});
          Add(1, NdOp::STORE, {}, {Value(2), Value(7, 1)});
          Add(1, NdOp::INT_ADD, Value(3), {Value(2), Scalar(1)});
          Add(1, NdOp::INT_ADD, Value(5), {Value(4), Scalar(1)});
          Add(1, NdOp::INT_NOTEQUAL, Value(8, 1), {Value(3), Value(10)});
          Add(1, NdOp::COND_BR, {},
              {Scalar(F.Blocks[1].StartAddr), Value(8, 1)});
          MedVar Result = Value(9);
          Result.Kind = MedVar::Reg;
          Result.RegOff = getTargetRegInfo(A).IntReturnReg;
          Add(2, NdOp::COPY, Result, {Value(3)});
          Add(2, NdOp::RETURN, {}, {Result});
          MedFunc Literal = function(Image, CodeVA + 0x80);
          Literal.Name = "numeric_collision";
          Literal.ReturnType = NdType::makeInt(8, false);
          MedOp Copy;
          Copy.Opcode = NdOp::COPY;
          Copy.Output = Result;
          Copy.addInput(Scalar(CursorVA));
          Literal.Blocks.front().Ops.push_back(Copy);
          MedOp Return;
          Return.Opcode = NdOp::RETURN;
          Return.addInput(Result);
          Literal.Blocks.front().Ops.push_back(Return);
          MedFunc PageBits = function(Image, CodeVA + 0xc0);
          PageBits.Name = "image_page_bits";
          PageBits.ReturnType = NdType::makeInt(8, false);
          Copy.Opcode = NdOp::INT_AND;
          Copy.Inputs[0] = MedVar::makeConst(BaseVA, 8, Provenance);
          Copy.addInput(Scalar(0xfff));
          PageBits.Blocks.front().Ops.push_back(Copy);
          PageBits.Blocks.front().Ops.push_back(Return);
          llvm::LLVMContext Context;
          MedLLVMEmitter Emitter;
          Emitter.setOriginalImageStorageForSource(true);
          auto Module = Emitter.emit({F, Literal, PageBits}, Context,
                                     "original-cursor", A, {}, &Image, Format);
          ASSERT_NE(Module, nullptr);
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          unsigned OriginalSpans = 0;
          for (const auto &Global : Module->globals())
            OriginalSpans += llvm_original_image::isMarked(Global);
          ASSERT_EQ(OriginalSpans, 1u);
          CEmitterOptions Options;
          Options.TheArch = A;
          Options.Format = Format;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(
              LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
          Out.flush();
          const std::string Prefix = "extern uint8_t ";
          const size_t Start = Source.find(Prefix);
          ASSERT_NE(Start, std::string::npos) << Source;
          const size_t NameStart = Start + Prefix.size();
          const std::string Name =
              Source.substr(NameStart, Source.find('[', NameStart) - NameStart);
          const size_t Size =
              Image.Segments.back().VA + Image.Segments.back().Size - CodeVA;
          Source += std::string(A == Arch::AArch64 ? "\n_Alignas(4096) uint8_t "
                                                   : "\nuint8_t ") +
                    Name + "[" + std::to_string(Size) + "];\n#define image " +
                    Name + "\n#define offset " +
                    std::to_string(CursorVA - CodeVA) + "\n";
          Source +=
              "#define original_address " + std::to_string(CursorVA) + "\n";
          Source += "#define original_page " + std::to_string(BaseVA) + "\n";
          Source += "#define check_page_bits " +
                    std::to_string(A == Arch::AArch64) + "\n";
          Source += R"c(
int main(void) {
  for (unsigned count = 1; count <= 16; ++count) {
    for (unsigned i = 0; i < sizeof(image); ++i) image[i] = i * 13 + count;
    if (advance_cursor(count) != (uintptr_t)(image + offset + count)) return 1;
    if (numeric_collision() != original_address) return 2;
    if (check_page_bits && image_page_bits() != (original_page & 0xfff)) return 4;
    for (unsigned i = 0; i < sizeof(image); ++i) {
      uint8_t expected = i * 13 + count;
      if (i >= offset && i < offset + count) expected ^= 0x5a;
      if (image[i] != expected) return 3;
    }
  }
  return 0;
}
)c";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source, {Level, "-fsanitize=address,undefined",
                         "-fno-sanitize-recover=all"});
        }
}

TEST(MedLLVMDirectData, ScalarMasksKeepNumericRolesInPointerOffsets) {
  for (Arch A : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (unsigned Variant = 0; Variant != 4; ++Variant)
        for (auto Provenance : {ConstantAddressProvenance::Scalar,
                                ConstantAddressProvenance::DataAddress,
                                ConstantAddressProvenance::Unknown}) {
          SCOPED_TRACE(static_cast<int>(A));
          SCOPED_TRACE(static_cast<int>(Format));
          SCOPED_TRACE(Variant);
          SCOPED_TRACE(static_cast<int>(Provenance));
          const bool Copied = Variant & 1;
          const bool Selection = Variant & 2;
          BinaryImage Image = image(A, Format, false);
          Image.CodePtrRelocSlots.clear();
          MedFunc F = function(Image);
          F.Name = "numeric_mask_offset";
          F.ReturnType = NdType::makeInt(8, false);
          auto Value = [&](int Id, unsigned Size = 8) {
            MedVar V;
            V.Kind = MedVar::Temp;
            V.TheArch = A;
            V.Id = Id;
            V.SSAVer = 1;
            V.Size = Size;
            return V;
          };
          const auto Registers = getTargetRegInfo(A).integerParamRegs(Format);
          for (unsigned I = 0; I != 3; ++I) {
            MedVar Parameter = Value(I);
            Parameter.Kind = MedVar::Param;
            Parameter.RegOff = Registers[I];
            F.Params.push_back(Parameter);
          }
          auto Add = [&](NdOp Opcode, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
            MedOp Op;
            Op.Opcode = Opcode;
            Op.Output = Output;
            Op.Addr = CodeVA + 4 * F.Blocks.front().Ops.size();
            for (const auto &Input : Inputs)
              Op.addInput(Input);
            F.Blocks.front().Ops.push_back(Op);
          };
          // The mask's bits coincide with a materializable read-only object.
          // That coincidence grants no address role to a scalar occurrence.
          MedVar Mask = MedVar::makeConst(DataVA, 8, Provenance);
          if (Copied) {
            Add(NdOp::COPY, Value(10), {Mask});
            Mask = Value(10);
          }
          if (Selection) {
            Add(NdOp::SELECT, Value(11, 4), {F.Params[2], Mask, F.Params[1]});
            Add(NdOp::INT_ZEXT, Value(13), {Value(11, 4)});
          } else {
            Add(NdOp::INT_AND, Value(11), {F.Params[1], Mask});
            Add(NdOp::INT_AND, Value(12),
                {F.Params[2],
                 MedVar::makeConst(~uint64_t(DataVA), 8,
                                   ConstantAddressProvenance::Scalar)});
            Add(NdOp::INT_OR, Value(13), {Value(11), Value(12)});
          }
          Add(NdOp::INT_ADD, Value(14), {F.Params[0], Value(13)});
          Add(NdOp::LOAD, Value(15, 1), {Value(14)});
          MedVar Result = Value(16);
          Result.Kind = MedVar::Reg;
          Result.RegOff = getTargetRegInfo(A).IntReturnReg;
          Add(NdOp::INT_ZEXT, Result, {Value(15, 1)});
          Add(NdOp::RETURN, {}, {Result});
          llvm::LLVMContext Context;
          auto Module = emit(Image, {F}, Context);
          if (Provenance != ConstantAddressProvenance::Scalar) {
            EXPECT_EQ(Module, nullptr);
            continue;
          }
          ASSERT_NE(Module, nullptr);
          CEmitterOptions Options;
          Options.TheArch = A;
          Options.Format = Format;
          std::string Source;
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(
              LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
          Out.flush();
          Source +=
              "\n#define select_offset " + std::to_string(Selection) + "\n";
          Source += R"c(
int main(void) {
  static uint8_t bytes[65536];
  for (unsigned i = 0; i != sizeof(bytes); ++i)
    bytes[i] = (uint8_t)((i * 37) ^ (i >> 8));
  for (unsigned x = 0; x < 65536; x += 17)
    for (unsigned y = 0; y < 65536; y += 4093) {
      unsigned offset = select_offset ? (y ? 0x3000 : x)
                                      : (x & 0x3000) | (y & ~0x3000u);
      if ((uint8_t)numeric_mask_offset((uintptr_t)bytes, x, y) != bytes[offset])
        return 1;
    }
  return 0;
}
)c";
          for (llvm::StringRef Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Source, {Level, "-fsanitize=address,undefined",
                         "-fno-sanitize-recover=all"});
        }
}

TEST(MedLLVMDirectData, OriginalImageDoesNotCompleteOtherAddressFragments) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Case = 0; Case != 8; ++Case) {
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(Case);
      BinaryImage Image = image(Case == 0 ? Arch::X64 : Arch::AArch64, Format);
      Image.IsRelocatable = Case == 1;
      if (Case == 2)
        Image.Segments.back().Flags = SegmentFlags::Writable;
      if (Case == 3)
        ++Image.Segments.front().VA;
      const unsigned Size = Case == 4 ? 4 : 8;
      const uint64_t VA = Case == 5   ? DataVA + 1
                          : Case == 6 ? DataVA + 0x1000
                                      : DataVA;
      MedFunc F = function(Image);
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(address(Image, FlagVA));
      Store.addInput(MedVar::makeConst(
          VA, Size, ConstantAddressProvenance::AddressFragment));
      F.Blocks.front().Ops.push_back(Store);
      finish(F, Image);
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setOriginalImageStorageForSource(Case != 7);
      EXPECT_EQ(Emitter.emit({F}, Context, "incomplete-page", Image.Arch, {},
                             &Image, Format),
                nullptr);
    }
}

TEST(MedLLVMDirectData, TakingAnAddressPromotesEarlierByteAccesses) {
  BinaryImage Image = image(Arch::X64, BinaryFormat::COFF, true, CodeVA);
  MedFunc F = function(Image);
  store(F, Image, FlagVA, 4);
  load(F, Image, FlagVA + 1, 2);
  finish(F, Image, FlagVA);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  expectAliased(*Module, 2);
  // Promotion removes the private byte copy, rather than leaving a second
  // mutable identity beside the returned whole-run pointer.
  EXPECT_EQ(Module->global_size(), 1u);
  auto *Mirror = &*Module->global_begin();
  auto *Return = llvm::cast<llvm::ReturnInst>(
      Module->getFunction("probe")->back().getTerminator());
  const auto *Integer =
      llvm::dyn_cast<llvm::ConstantExpr>(Return->getReturnValue());
  ASSERT_NE(Integer, nullptr);
  ASSERT_EQ(Integer->getOpcode(), llvm::Instruction::PtrToInt);
  int64_t Offset = 0;
  EXPECT_EQ(llvm::GetPointerBaseWithConstantOffset(
                Integer->getOperand(0), Offset, Module->getDataLayout()),
            Mirror);
  EXPECT_EQ(Offset, FlagVA - DataVA);
}

TEST(MedLLVMDirectData, PointerAndScalarAccessOrderKeepsOneIdentity) {
  for (bool PointerFirst : {false, true}) {
    BinaryImage Image = image(Arch::X64, BinaryFormat::COFF, true, CodeVA);
    MedFunc F = function(Image);
    if (PointerFirst)
      load(F, Image, DataVA + 8, 8);
    store(F, Image, FlagVA, 4);
    load(F, Image, FlagVA + 1, 2);
    if (!PointerFirst)
      load(F, Image, DataVA + 8, 8);
    finish(F, Image);
    llvm::LLVMContext Context;
    auto Module = emit(Image, {F}, Context);
    ASSERT_NE(Module, nullptr);
    EXPECT_EQ(Module->global_size(), 1u);
  }
}

TEST(MedLLVMDirectData, UnrelatedDataPointersDoNotExpandDependencies) {
  BinaryImage Image = image();
  Image.CodePtrRelocSlots.erase(DataVA + 8);
  Image.DataPtrRelocSlots.insert(DataVA + 8);
  Segment Other = Image.Segments.back();
  Other.VA = 0x5000;
  Image.Segments.push_back(Other);
  for (unsigned I = 0; I != 8; ++I)
    Image.Segments[1].Data[8 + I] =
        static_cast<uint8_t>(uint64_t{0x5000} >> (8 * I));
  Image.CodePtrRelocSlots.insert(0x5008);
  MedFunc F = function(Image);
  load(F, Image, FlagVA, 4);
  finish(F, Image);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  EXPECT_EQ(Module->global_size(), 1u);
}

TEST(MedLLVMDirectData, PromotionAcrossFunctionsPreservesOverlappingAccesses) {
  for (bool AddressFirst : {false, true}) {
    BinaryImage Image = image(Arch::X64, BinaryFormat::COFF, true, CodeVA);
    MedFunc F = function(Image);
    store(F, Image, FlagVA, 4);
    load(F, Image, FlagVA + 1, 2);
    finish(F, Image);
    MedFunc Other = function(Image, CodeVA + 0x100);
    finish(Other, Image, FlagVA);
    llvm::LLVMContext Context;
    const std::vector<MedFunc> Functions = AddressFirst
                                               ? std::vector<MedFunc>{Other, F}
                                               : std::vector<MedFunc>{F, Other};
    auto Module = emit(Image, Functions, Context);
    ASSERT_NE(Module, nullptr);
    EXPECT_EQ(Module->global_size(), 1u);
    expectAliased(*Module, 2);
  }
}

TEST(MedLLVMDirectData, MaskedBodiesDoNotDemandTheirPointerDependencies) {
  BinaryImage Image = image();
  MedFunc Reader = function(Image);
  load(Reader, Image, FlagVA, 4);
  finish(Reader, Image);
  MedFunc Other = function(Image, CodeVA + 0x100);
  load(Other, Image, DataVA + 8, 8);
  finish(Other, Image);
  llvm::LLVMContext Context;
  std::vector<char> Mask{1, 0};
  auto Module = emit(Image, {Reader, Other}, Context, false, &Mask);
  ASSERT_NE(Module, nullptr);
  EXPECT_TRUE(Module->getFunction("target")->isDeclaration());
  EXPECT_FALSE(Module->getFunction("probe")->isDeclaration());
}

TEST(MedLLVMDirectData, ARelocatedPointerAlreadyAddressesTheWritableTable) {
  constexpr va_t Holder = 0x5000;
  constexpr va_t Slot = DataVA + 8;
  BinaryImage Image = image(Arch::MIPS64EL, BinaryFormat::ELF);
  Image.MIPS.emplace();
  Image.MIPS->ABI = MIPSABI::N64;
  Image.addSymbol("visit", 0x1888, 4, /*IsFunc=*/true);
  Segment Storage;
  Storage.VA = Holder;
  Storage.Flags = SegmentFlags::Readable;
  Storage.Size = Storage.FileSz = Image.getPointerSize();
  for (unsigned I = 0; I < Storage.Size; ++I)
    Storage.Data.push_back(static_cast<uint8_t>(Slot >> (8 * I)));
  Image.Segments.push_back(std::move(Storage));
  Image.DataPtrRelocSlots.insert(Holder);
  Image.DataPtrRelocTargetOwners.emplace(Holder, DataVA);
  MedFunc F = function(Image);
  F.CC = CallingConv::MIPS_N64;
  load(F, Image, Holder, 8);
  load(F, Image, Slot, 8);
  auto &Ops = F.Blocks.front().Ops;
  Ops[1].Inputs[0] = Ops[0].Output;
  finish(F, Image);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  auto *Probe = Module->getFunction("probe");
  ASSERT_NE(Probe, nullptr);
  promoteRegisters(*Probe);
  std::vector<llvm::LoadInst *> Loads;
  for (auto &B : *Probe)
    for (auto &I : B)
      if (auto *L = llvm::dyn_cast<llvm::LoadInst>(&I); L && L->isVolatile())
        Loads.push_back(L);
  ASSERT_EQ(Loads.size(), 2u);
  // The first load gets the relocated address. Subtracting the original
  // table base and adding the new base again would relocate it twice.
  const auto *Address =
      llvm::dyn_cast<llvm::IntToPtrInst>(Loads[1]->getPointerOperand());
  ASSERT_NE(Address, nullptr);
  EXPECT_EQ(Address->getOperand(0), Loads[0]);
}

TEST(MedLLVMDirectData, LinkedMIPSGOTPreservesPointerAlignmentInSource) {
  for (auto [A, ABI, CC] :
       {std::tuple{Arch::MIPS32EL, MIPSABI::O32, CallingConv::MIPS_O32},
        std::tuple{Arch::MIPS64N32EL, MIPSABI::N32, CallingConv::MIPS_N32},
        std::tuple{Arch::MIPS64EL, MIPSABI::N64, CallingConv::MIPS_N64}}) {
    SCOPED_TRACE(static_cast<int>(A));
    const unsigned Width = ABI == MIPSABI::N64 ? 8 : 4;
    constexpr va_t GP = DataVA + 0x7ff0;
    struct Layout {
      va_t Start;
      std::optional<va_t> Pointer;
      va_t GOT;
      unsigned Alignment;
    };
    for (Layout L :
         {Layout{CodeVA, GP, DataVA, Width}, Layout{CodeVA - 1, GP, DataVA, 1},
          Layout{CodeVA, std::nullopt, DataVA, 1},
          Layout{CodeVA, GP + 1, DataVA, 1}, Layout{CodeVA, GP, 0, 1},
          Layout{CodeVA, GP, DataVA + 1, 1},
          Layout{CodeVA, GP, DataVA + 0x80, 1}}) {
      SCOPED_TRACE(L.Start);
      SCOPED_TRACE(L.GOT);
      BinaryImage Image = image(A, BinaryFormat::ELF);
      Image.Bits = Width == 8 ? Bitness::Bits64 : Bitness::Bits32;
      Image.Segments.front().VA = L.Start;
      Image.CodePtrRelocSlots.clear();
      Image.MIPS.emplace();
      Image.MIPS->ABI = ABI;
      Image.MIPS->PICGP = L.Pointer;
      Image.DynInfo.PltGotAddr = L.GOT;
      MedFunc F = function(Image);
      F.CC = CC;
      store(F, Image, FlagVA, 1);
      finish(F, Image);
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setOriginalImageStorageForSource(true);
      auto Module = Emitter.emit({F}, Context, "source-got", Image.Arch, {},
                                 &Image, Image.Format);
      ASSERT_NE(Module, nullptr);
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      unsigned Spans = 0;
      for (const auto &Global : Module->globals())
        if (llvm_original_image::isMarked(Global)) {
          EXPECT_EQ(Global.getAlign().valueOrOne().value(), L.Alignment);
          ++Spans;
        }
      EXPECT_EQ(Spans, 1u);
      CEmitterOptions Options;
      Options.TheArch = A;
      Options.Format = Image.Format;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
      Out.flush();
      const std::string Prefix =
          "_Alignas(" + std::to_string(Width) + ") extern uint8_t ";
      EXPECT_EQ(Source.find(Prefix) != std::string::npos, L.Alignment == Width)
          << Source;
    }
  }
}

TEST(MedLLVMDirectData, AtomicByteStorageRetainsOriginalAddressAlignment) {
  BinaryImage Image = image();
  MedFunc F = function(Image);
  load(F, Image, FlagVA, 4);
  F.Blocks.front().Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
  finish(F, Image);
  llvm::LLVMContext Context;
  auto Module = emit(Image, {F}, Context);
  ASSERT_NE(Module, nullptr);
  unsigned Reads = 0;
  for (auto &BB : *Module->getFunction("probe"))
    for (auto &I : BB)
      if (auto *Read = llvm::dyn_cast<llvm::LoadInst>(&I);
          Read && Read->isAtomic()) {
        int64_t Offset = 0;
        const auto *Storage = llvm::dyn_cast<llvm::GlobalVariable>(
            llvm::GetPointerBaseWithConstantOffset(
                Read->getPointerOperand(), Offset, Module->getDataLayout()));
        ASSERT_NE(Storage, nullptr);
        EXPECT_GE(Storage->getAlign().valueOrOne().value(), 4u);
        EXPECT_EQ(Offset % 4, 0);
        EXPECT_EQ(Read->getAlign().value(), 4u);
        ++Reads;
      }
  EXPECT_EQ(Reads, 1u);
}

TEST(MedLLVMDirectData, ShardsRetainTheirSharedWholeRunContract) {
  BinaryImage Image = image(Arch::X64, BinaryFormat::COFF, true, CodeVA);
  MedFunc F = function(Image);
  load(F, Image, FlagVA, 4);
  finish(F, Image);
  llvm::LLVMContext Context;
  std::vector<char> Mask{1};
  auto Module = emit(Image, {F}, Context, true, &Mask);
  ASSERT_NE(Module, nullptr);
  EXPECT_EQ(Module->global_size(), 1u);
  EXPECT_TRUE(Module->global_begin()->hasLinkOnceODRLinkage());
  EXPECT_TRUE(
      llvm::isa<llvm::StructType>(Module->global_begin()->getValueType()));
}

TEST(MedLLVMDirectData, LargeGapsGrowOverlappingFiniteStorage) {
  for (Arch A : {Arch::X64, Arch::X86, Arch::AArch64, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Writable : {false, true})
        for (bool Reverse : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(A));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Writable);
          SCOPED_TRACE(Reverse);
          BinaryImage Image = image(A, Format, Writable);
          // The pointer gap exceeds the embedding limit independently of the
          // requested eight-byte object. Keep an unresolved executable target
          // elsewhere in the same segment to expose accidental promotion.
          auto &Data = Image.Segments.back();
          Data.Size = Data.FileSz = 2 * 1024 * 1024;
          Data.Data.resize(Data.Size);
          Image.CodePtrRelocSlots.erase(DataVA + 0x78);
          MedFunc F = function(Image);
          if (Reverse)
            load(F, Image, FlagVA + 1, 2);
          store(F, Image, FlagVA, 8);
          load(F, Image, FlagVA + 1, 2);
          finish(F, Image);
          llvm::LLVMContext Context;
          auto Module = emit(Image, {F}, Context);
          ASSERT_NE(Module, nullptr);
          EXPECT_EQ(Module->global_size(), 1u);
          EXPECT_EQ(
              Module->global_begin()->getValueType()->getArrayNumElements(),
              8u);
          const llvm::Value *Storage = nullptr;
          unsigned Accesses = 0;
          for (auto &BB : *Module->getFunction("probe"))
            for (auto &I : BB) {
              llvm::Value *Pointer = nullptr;
              if (auto *L = llvm::dyn_cast<llvm::LoadInst>(&I);
                  L && L->isVolatile())
                Pointer = L->getPointerOperand();
              if (auto *S = llvm::dyn_cast<llvm::StoreInst>(&I);
                  S && S->isVolatile())
                Pointer = S->getPointerOperand();
              if (!Pointer)
                continue;
              int64_t Offset = 0;
              const auto *Base = llvm::GetPointerBaseWithConstantOffset(
                  Pointer, Offset, Module->getDataLayout());
              if (!Storage)
                Storage = Base;
              EXPECT_EQ(Base, Storage);
              EXPECT_EQ(Offset, llvm::isa<llvm::StoreInst>(I) ? 0 : 1);
              ++Accesses;
            }
          EXPECT_EQ(Accesses, Reverse ? 3u : 2u);
        }
}

TEST(MedLLVMDirectData, LargeGapBridgingAndPromotionKeepOneStorage) {
  for (bool Promote : {false, true}) {
    BinaryImage Image = image(Arch::X64, BinaryFormat::COFF, true, CodeVA);
    auto &Data = Image.Segments.back();
    Data.Size = Data.FileSz = 2 * 1024 * 1024;
    Data.Data.resize(Data.Size);
    Image.CodePtrRelocSlots.erase(DataVA + 0x78);
    MedFunc F = function(Image);
    load(F, Image, FlagVA + 8, 4);
    store(F, Image, FlagVA, 4);
    load(F, Image, FlagVA + 2, 8); // Bridge both earlier byte objects.
    finish(F, Image, Promote ? FlagVA : 0);
    llvm::LLVMContext Context;
    auto Module = emit(Image, {F}, Context);
    ASSERT_NE(Module, nullptr);
    EXPECT_EQ(Module->global_size(), 1u);
    const llvm::Value *Storage = nullptr;
    unsigned Accesses = 0;
    for (auto &BB : *Module->getFunction("probe"))
      for (auto &I : BB) {
        llvm::Value *Pointer = nullptr;
        if (auto *L = llvm::dyn_cast<llvm::LoadInst>(&I); L && L->isVolatile())
          Pointer = L->getPointerOperand();
        if (auto *S = llvm::dyn_cast<llvm::StoreInst>(&I); S && S->isVolatile())
          Pointer = S->getPointerOperand();
        if (!Pointer)
          continue;
        int64_t Offset = 0;
        const auto *Base = llvm::GetPointerBaseWithConstantOffset(
            Pointer, Offset, Module->getDataLayout());
        if (!Storage)
          Storage = Base;
        EXPECT_EQ(Base, Storage);
        const unsigned Displacements[] = {8, 0, 2};
        EXPECT_EQ(Offset,
                  (Promote ? FlagVA - DataVA : 0) + Displacements[Accesses++]);
      }
    EXPECT_EQ(Accesses, 3u);
  }
}

TEST(MedLLVMDirectData, LargeGapBackwardGrowthPreservesAtomicAlignment) {
  for (bool Promote : {false, true}) {
    BinaryImage Image =
        image(Arch::X64, BinaryFormat::COFF, true, Promote ? CodeVA : 0x1888);
    auto &Data = Image.Segments.back();
    Data.Size = Data.FileSz = 2 * 1024 * 1024;
    Data.Data.resize(Data.Size);
    Image.CodePtrRelocSlots.erase(DataVA + 0x78);
    MedFunc F = function(Image);
    load(F, Image, FlagVA, 4);
    F.Blocks.front().Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
    store(F, Image, FlagVA - 1, 2);
    finish(F, Image, Promote ? FlagVA : 0);
    llvm::LLVMContext Context;
    auto Module = emit(Image, {F}, Context);
    ASSERT_NE(Module, nullptr);
    EXPECT_EQ(Module->global_size(), 1u);
    unsigned Reads = 0;
    for (auto &BB : *Module->getFunction("probe"))
      for (auto &I : BB)
        if (auto *Read = llvm::dyn_cast<llvm::LoadInst>(&I);
            Read && Read->isAtomic()) {
          int64_t Offset = 0;
          auto *Storage = llvm::dyn_cast<llvm::GlobalVariable>(
              llvm::GetPointerBaseWithConstantOffset(
                  Read->getPointerOperand(), Offset, Module->getDataLayout()));
          ASSERT_NE(Storage, nullptr);
          EXPECT_TRUE(Storage->getName().starts_with("__nd_codeptr_3000"));
          EXPECT_EQ(Offset, FlagVA - DataVA);
          EXPECT_GE(Storage->getAlign().valueOrOne().value(), 4u);
          EXPECT_EQ(Offset % 4, 0);
          ++Reads;
        }
    EXPECT_EQ(Reads, 1u);
  }
}

TEST(MedLLVMDirectData, LargeGapsKeepAdjacentSegmentsIndependent) {
  for (Arch A : {Arch::X64, Arch::X86, Arch::AArch64, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(A));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(Reverse);
        BinaryImage Image = image(A, Format, true);
        // The last finite bytes of one mapping touch the first finite bytes of
        // another. Their storage and permissions remain independent in either
        // access order, even though both relocation-free gaps exceed the limit.
        auto &First = Image.Segments.back();
        First.Size = First.FileSz = 2 * 1024 * 1024;
        First.Data.resize(First.Size, 0x35);
        Image.CodePtrRelocSlots.erase(DataVA + 0x78);
        const va_t Boundary = First.VA + First.Size;
        Segment Second;
        Second.VA = Boundary;
        Second.Size = Second.FileSz = First.Size;
        Second.Data.resize(Second.Size, 0x79);
        Second.Flags = SegmentFlags::Readable;
        Image.CodePtrRelocSlots.insert(Second.VA + Second.Size - 8);
        Image.Segments.push_back(std::move(Second));

        MedFunc F = function(Image);
        const va_t Addresses[] = {Boundary - 4, Boundary};
        load(F, Image, Addresses[Reverse ? 1 : 0], 4);
        load(F, Image, Addresses[Reverse ? 0 : 1], 4);
        finish(F, Image);
        llvm::LLVMContext Context;
        auto Module = emit(Image, {F}, Context);
        ASSERT_NE(Module, nullptr);
        EXPECT_EQ(Module->global_size(), 2u);
        unsigned Reads = 0;
        for (auto &BB : *Module->getFunction("probe"))
          for (auto &I : BB)
            if (auto *Read = llvm::dyn_cast<llvm::LoadInst>(&I);
                Read && Read->isVolatile()) {
              int64_t Offset = 0;
              auto *Storage = llvm::dyn_cast<llvm::GlobalVariable>(
                  llvm::GetPointerBaseWithConstantOffset(
                      Read->getPointerOperand(), Offset,
                      Module->getDataLayout()));
              ASSERT_NE(Storage, nullptr);
              ASSERT_LT(Reads, 2u);
              const bool IsSecond =
                  Addresses[Reverse ? 1 - Reads : Reads] == Boundary;
              EXPECT_EQ(Storage->isConstant(), IsSecond);
              auto *Bytes = llvm::dyn_cast<llvm::ConstantDataArray>(
                  Storage->getInitializer());
              ASSERT_NE(Bytes, nullptr);
              ASSERT_GE(Offset, 0);
              ASSERT_LE(static_cast<uint64_t>(Offset) + 4,
                        Bytes->getNumElements());
              for (unsigned Byte = 0; Byte != 4; ++Byte)
                EXPECT_EQ(Bytes->getElementAsInteger(Offset + Byte),
                          IsSecond ? 0x79u : 0x35u);
              ++Reads;
            }
        EXPECT_EQ(Reads, 2u);
      }
}

} // namespace
