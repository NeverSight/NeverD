//===- RegistrationSEHFrameProofTests.cpp - PE32 frame proofs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/llvm/X86/MedLLVMRegistrationSEHProof.h"
#include "../../../lib/backend/llvm/X86/WindowsRegistrationFramePrivate.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/WindowsRegistrationFrame.h"
#include "neverd/backend/llvm/X86/X86RegistrationSEHJump.h"

#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

using namespace neverd;

namespace {

MedFunc cookieCall() {
  MedFunc Function;
  Function.ExceptionMetadata.emplace();
  Function.ExceptionMetadata->Registration.emplace();
  Function.RegistrationStates.emplace();
  auto &States = *Function.RegistrationStates;
  States.SecurityCookiesComplete = true;
  States.CookieCheckVA = 0x2000;
  States.CookieChecks.push_back({0x1010, 0x1015, 3});
  MedBlock Block;
  Block.Id = 1;
  MedOp Root;
  Root.Opcode = NdOp::COPY;
  Root.Addr = 0x1000;
  Root.OriginSeq = 2;
  Root.Output.Kind = MedVar::Temp;
  Root.Output.Id = 12;
  Root.Output.SSAVer = 1;
  Root.Output.Size = 4;
  Block.Ops.push_back(Root);
  States.FrameValues.push_back({Root.Addr, Root.OriginSeq, std::nullopt});
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1010;
  Call.OriginSeq = 3;
  Call.addInput(MedVar::makeConst(0x2000, 4));
  Block.Ops.push_back(Call);
  Function.Blocks.push_back(Block);
  MedCallInfo Info;
  Info.BlockId = 1;
  Info.OpIdx = 1;
  Info.Args.push_back(Root.Output);
  Function.CallInfos.push_back(Info);
  return Function;
}

bool provesFramePrivacy(const MedFunc &Function) {
  return x86_registration::getPrivateSEHFrameValues(
             Function, *Function.RegistrationStates,
             [](const MedOp &) { return false; })
      .has_value();
}

TEST(RegistrationSEHFrameProof, CheckedDecodedCookieIsNotAFrameEscape) {
  auto Function = cookieCall();
  EXPECT_TRUE(provesFramePrivacy(Function));
}

TEST(RegistrationSEHFrameProof, CookieExemptionRequiresItsExactSourceCall) {
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Function = cookieCall();
    auto &States = *Function.RegistrationStates;
    auto &Call = Function.Blocks.front().Ops.back();
    switch (Mutation) {
    case 0:
      States.SecurityCookiesComplete = false;
      break;
    case 1:
      States.CookieChecks.clear();
      break;
    case 2:
      Call.Addr += 1;
      break;
    case 3:
      Call.OriginSeq += 1;
      break;
    case 4:
      Call.Inputs[0].ConstVal += 1;
      break;
    case 5:
      Function.CallInfos.front().Args.front().Size = 8;
      break;
    case 6:
      Function.CallInfos.front().Args.push_back(MedVar::makeConst(0, 4));
      break;
    case 7:
      Function.CallInfos.front().OpIdx = 2;
      break;
    }
    EXPECT_FALSE(provesFramePrivacy(Function));
  }
}

TEST(RegistrationSEHFrameProof, SourceFilterMayPassOnlyProvenScratch) {
  enum class Change {
    None,
    Native,
    MissingPush,
    ExternalPush,
    ReadPush,
    WrongArgument,
    Uninitialized,
    PastEntry,
    Capture,
    ReturnAddress,
    ReturnLocal,
    ReturnBits,
    WrongTarget,
    Volatile,
    IndirectAccess,
    NoDefinition,
    Budget
  };
  for (Change C :
       {Change::None, Change::Native, Change::MissingPush, Change::ExternalPush,
        Change::ReadPush, Change::WrongArgument, Change::Uninitialized,
        Change::PastEntry, Change::Capture, Change::ReturnAddress,
        Change::ReturnLocal, Change::ReturnBits, Change::WrongTarget,
        Change::Volatile, Change::IndirectAccess, Change::NoDefinition,
        Change::Budget}) {
    SCOPED_TRACE(static_cast<int>(C));
    llvm::LLVMContext Context;
    llvm::Module Module("filter-argument", Context);
    Module.setDataLayout("e-m:x-p:32:32-i64:64-n8:16:32-S32");
    llvm::IRBuilder<> B(Context);
    auto *Word = B.getInt32Ty();
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word}, false),
        llvm::GlobalValue::ExternalLinkage, "helper", Module);
    F->setDSOLocal(true);
    rewrite_source::setOriginalVA(*F, C == Change::WrongTarget ? 0x100002000ULL
                                                               : 0x2000);
    if (C != Change::NoDefinition) {
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
      auto *Arg = F->getArg(0);
      auto *Ptr = B.CreateIntToPtr(Arg, B.getPtrTy());
      auto *V = B.CreateAlignedLoad(Word, Ptr, llvm::Align(1));
      V->setVolatile(C == Change::Volatile);
      auto *Field =
          B.CreateAdd(Arg, B.getInt32(C == Change::PastEntry ? 8 : 4));
      auto *Destination = B.CreateIntToPtr(
          C == Change::IndirectAccess ? static_cast<llvm::Value *>(V) : Field,
          B.getPtrTy());
      B.CreateAlignedStore(
          C == Change::Capture ? static_cast<llvm::Value *>(Arg) : V,
          Destination, llvm::Align(1));
      // The high bytes may retain the address until a narrow result
      // discards them. Losing bits from the low byte is also observable.
      auto *Bits = B.CreateAnd(
          Arg, B.getInt32(C == Change::ReturnBits ? 0xffffff01 : 0xffffff00));
      auto *Low = B.CreateTrunc(B.CreateOr(Bits, V), B.getInt8Ty());
      if (C == Change::ReturnLocal)
        B.CreateRet(B.CreatePtrToInt(B.CreateAlloca(Word), Word));
      else
        B.CreateRet(C == Change::ReturnAddress ? Arg : B.CreateZExt(Low, Word));
    }
    auto *Parent = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), false),
        llvm::GlobalValue::ExternalLinkage, "parent", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Parent);
    B.SetInsertPoint(Entry);
    auto *Slot = B.CreateAlloca(Word);
    B.CreateRetVoid();
    auto *Body = llvm::BasicBlock::Create(Context, "callback", Parent);
    B.SetInsertPoint(Body);
    auto *Seed = B.CreateStore(B.getInt32(0), Slot);
    auto *SP = B.CreateLoad(Word, Slot);
    auto *Base = B.CreateAdd(SP, B.getInt32(-8));
    auto *Second = B.CreateAdd(SP, B.getInt32(-4));
    auto AsPtr = [&](llvm::Value *V) {
      return B.CreateIntToPtr(V, B.getPtrTy());
    };
    B.CreateStore(B.getInt32(7), AsPtr(Base));
    if (C != Change::Uninitialized)
      B.CreateStore(B.getInt32(0), AsPtr(Second));
    auto *Push = AsPtr(B.CreateAdd(SP, B.getInt32(-12)));
    if (C != Change::MissingPush)
      B.CreateStore(C == Change::WrongArgument ? Second : Base,
                    C == Change::ExternalPush ? AsPtr(B.getInt32(0x123400))
                                              : Push);
    auto *Call = B.CreateCall(F, {Base});
    auto *VA = B.getInt64(0x1234);
    Call->setMetadata(
        language_eh_md::InternalSourceCallAttachment,
        llvm::MDNode::get(Context, llvm::ConstantAsMetadata::get(VA)));
    if (C == Change::ReadPush)
      B.CreateLoad(Word, Push);
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    X86RegistrationCallbackFrame Frame;
    Frame.InferStackBounds = true;
    Frame.StackBytes = limits::kMaxRegistrationEHStateWork;
    Frame.StackPointerOffset = Frame.StackBytes;
    size_t Work = C == Change::Budget ? limits::kMaxRegistrationEHStateWork : 0;
    std::set<llvm::AllocaInst *> Slots;
    auto Error = x86_registration::checkPrivateStack(
        Module.getDataLayout(), *Body, {Body},
        {{Seed, X86RegistrationRootKind::StackPointer}}, Frame, Slots, Work,
        nullptr, {}, nullptr, C != Change::Native);
    if (C == Change::None) {
      ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
      EXPECT_EQ(Frame.StackBytes, 16U);
    } else {
      EXPECT_TRUE(bool(Error));
      llvm::consumeError(std::move(Error));
    }
  }
}

TEST(RegistrationSEHFrameProof, CallbackStoresRequireBoundedPrivateScratch) {
  for (unsigned Mutation = 0; Mutation != 3; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("callback-scratch", Context);
    Module.setDataLayout("e-m:x-p:32:32-i64:64-n8:16:32-S32");
    auto *Parent = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context), false),
        llvm::GlobalValue::ExternalLinkage, "parent", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Parent);
    llvm::IRBuilder<> B(Entry);
    auto *Slot = B.CreateAlloca(B.getInt32Ty());
    B.CreateRetVoid();
    auto *Callback = llvm::BasicBlock::Create(Context, "callback", Parent);
    B.SetInsertPoint(Callback);
    auto *Seed = B.CreateStore(B.getInt32(0), Slot);
    auto *SP = B.CreateLoad(B.getInt32Ty(), Slot);
    auto *Address = B.CreateIntToPtr(
        B.CreateAdd(SP, B.getInt32(Mutation == 1 ? 0 : -4)), B.getPtrTy());
    auto *Scratch = B.CreateStore(B.getInt32(23), Address);
    llvm::Value *Value =
        Mutation == 2 ? static_cast<llvm::Value *>(SP) : B.getInt32(42);
    auto *Outside = B.CreateStore(
        Value,
        llvm::ConstantExpr::getIntToPtr(B.getInt32(0x1234000), B.getPtrTy()));
    B.CreateRetVoid();
    const X86RegistrationRootSeed Root{Seed,
                                       X86RegistrationRootKind::StackPointer};
    X86RegistrationCallbackRequest Request;
    Request.Entry = Callback;
    Request.Blocks = {Callback};
    Request.Frame.RootSeeds = {&Root, 1};
    Request.Frame.InferStackBounds = true;
    const auto Stores =
        x86_registration::getCheckedSEHCallbackStores({Request});
    if (Mutation) {
      EXPECT_FALSE(Stores);
    } else {
      ASSERT_TRUE(Stores);
      EXPECT_EQ(Stores->size(), 1u);
      EXPECT_TRUE(Stores->count(Scratch));
      EXPECT_FALSE(Stores->count(Outside));
    }
  }
}

TEST(RegistrationSEHFrameProof, CallbackJumpFramesRequireTheExactParent) {
  for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("callback-jump-parent", Context);
    auto *I32 = llvm::Type::getInt32Ty(Context);
    auto *Parent = llvm::Function::Create(llvm::FunctionType::get(I32, false),
                                          llvm::GlobalValue::ExternalLinkage,
                                          "parent", Module);
    auto *Other = llvm::Function::Create(Parent->getFunctionType(),
                                         llvm::GlobalValue::ExternalLinkage,
                                         "other", Module);
    auto *Callback = llvm::Function::Create(Parent->getFunctionType(),
                                            llvm::GlobalValue::InternalLinkage,
                                            "filter", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Callback);
    llvm::IRBuilder<> B(Entry);
    auto *Runtime = B.CreateCall(
        llvm::Intrinsic::getOrInsertDeclaration(
            &Module, llvm::Intrinsic::frameaddress, {B.getPtrTy()}),
        {B.getInt32(Mutation == 1 ? 0 : 1)});
    if (Mutation == 5) {
      auto *Body = llvm::BasicBlock::Create(Context, "body", Callback);
      B.CreateBr(Body);
      B.SetInsertPoint(Body);
    }
    auto *Recover = B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                                     &Module, llvm::Intrinsic::eh_recoverfp),
                                 {Mutation == 2 ? Other : Parent, Runtime});
    if (Mutation == 3)
      B.CreateCall(Recover->getCalledFunction(), {Parent, Runtime});
    if (Mutation == 4)
      Recover->setArgOperand(1, llvm::ConstantPointerNull::get(B.getPtrTy()));
    B.CreateRet(B.getInt32(1));
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    EXPECT_EQ(getX86RegistrationSEHJumpParentFrame(*Callback, *Parent),
              Mutation ? nullptr : Recover);
  }
}

} // namespace
