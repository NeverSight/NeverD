//===- RegistrationSEHRuntimeFrameTests.cpp - SEH runtime memory proof ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep saved frame addresses across bound runtimes only with callback closure.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/llvm/RegistrationFrameProof.h"
#include "neverd/backend/llvm/RegistrationFrameRuntime.h"

#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

#include <utility>

namespace {
using namespace neverd::coff_registration;

TEST(RegistrationSEHRuntimeFrame, NoBorrowNeedsCompleteCallbackPreservation) {
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("runtime-frame", Context);
    Module.setDataLayout("e-m:x-p:32:32-i64:64-n8:16:32-S32");
    auto *Parent = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context), false),
        llvm::GlobalValue::ExternalLinkage, "parent", Module);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", Parent));
    auto *Frame = B.CreateAlloca(B.getInt8Ty(), B.getInt32(64));
    B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                     &Module, llvm::Intrinsic::localescape),
                 {Frame});
    auto *Saved = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt32(32));
    auto *Address = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt32(16));
    B.CreateStore(B.CreatePtrToInt(Address, B.getInt32Ty()), Saved);
    auto Runtime = Module.getOrInsertFunction(
        "bound_runtime", llvm::FunctionType::get(B.getVoidTy(), false));
    auto *Call = B.CreateCall(Runtime);
    RegistrationSEHJumpContract Jumps;
    Jumps.Calls.insert(Call);
    if (Mutation != 1)
      Jumps.NoFrameBorrowCalls.insert(Call);
    if (Mutation == 6)
      Jumps.Calls.insert(B.CreateCall(Runtime));
    auto *Reload = B.CreateLoad(B.getInt32Ty(), Saved);
    B.CreateStore(B.getInt32(42), B.CreateIntToPtr(Reload, B.getPtrTy()));
    B.CreateRetVoid();

    auto *Callback = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), {B.getInt8Ty(), B.getPtrTy()},
                                false),
        llvm::GlobalValue::InternalLinkage, "callback", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Callback));
    auto *Recovered =
        B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                         &Module, llvm::Intrinsic::localrecover),
                     {Parent, Callback->getArg(1), B.getInt32(0)});
    if (Mutation >= 2 && Mutation <= 4) {
      const unsigned Offset = Mutation == 2 ? 32 : Mutation == 3 ? 31 : 36;
      B.CreateStore(B.getInt32(0),
                    B.CreateGEP(B.getInt8Ty(), Recovered, B.getInt32(Offset)));
    }
    if (Mutation == 5)
      B.CreateCall(Runtime);
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    RegistrationSEHExceptionContract SEH;
    auto Error =
        validateFramePrivacy(*Parent, {Callback}, Frame, {}, {}, {}, {}, 0, {},
                             nullptr, Mutation == 7 ? nullptr : &SEH, &Jumps);
    const bool Failed = bool(Error);
    EXPECT_EQ(Failed, Mutation != 0 && Mutation != 4)
        << llvm::toString(std::move(Error));
    llvm::consumeError(std::move(Error));
  }
}

TEST(RegistrationSEHRuntimeFrame, ParentResumeUsesTheBoundCallbackSpill) {
  for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("parent-resume", Context);
    Module.setDataLayout("e-m:x-p:32:32-i64:64-n8:16:32-S32");
    auto *Parent = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(Context), false),
        llvm::GlobalValue::ExternalLinkage, "parent", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Parent);
    auto *Dispatch = llvm::BasicBlock::Create(Context, "dispatch", Parent);
    auto *Resume = llvm::BasicBlock::Create(Context, "resume", Parent);
    auto *Invalid = llvm::BasicBlock::Create(Context, "invalid", Parent);
    llvm::IRBuilder<> B(Entry);
    auto *Frame = B.CreateAlloca(B.getInt8Ty(), B.getInt32(64));
    auto *Saved = B.CreateAlloca(B.getInt32Ty());
    auto *JumpContext = B.CreateAlloca(B.getPtrTy(), B.getInt32(5));
    B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                     &Module, llvm::Intrinsic::localescape),
                 {Frame, Saved, JumpContext});
    B.CreateBr(Dispatch);
    B.SetInsertPoint(Dispatch);
    auto *Select = B.CreateSwitch(B.getInt32(1), Invalid, 1);
    Select->addCase(B.getInt32(1), Resume);
    B.SetInsertPoint(Invalid);
    B.CreateUnreachable();
    B.SetInsertPoint(Resume);
    auto *Pointer = B.CreateLoad(B.getInt32Ty(), Saved);
    B.CreateStore(B.getInt32(42), B.CreateIntToPtr(Pointer, B.getPtrTy()));
    B.CreateRetVoid();
    auto *Callback = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), {B.getInt8Ty(), B.getPtrTy()},
                                false),
        llvm::GlobalValue::InternalLinkage, "callback", Module);
    auto *Transfer = llvm::BasicBlock::Create(Context, "transfer", Callback);
    B.SetInsertPoint(Transfer);
    auto Recover = [&](unsigned Index) {
      return B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                              &Module, llvm::Intrinsic::localrecover),
                          {Parent, Callback->getArg(1), B.getInt32(Index)});
    };
    llvm::Value *Address = Recover(0);
    auto *Slot = Recover(1);
    auto *JumpBuffer = Recover(2);
    if (Mutation == 5)
      Address = B.CreateAlloca(B.getInt32Ty());
    B.CreateStore(B.CreatePtrToInt(Address, B.getInt32Ty()), Slot);
    if (Mutation == 3)
      B.CreateStore(B.getInt32(0), Slot);
    if (Mutation == 4)
      B.CreateStore(B.getInt8(0), Slot);
    auto *Jump = B.CreateCall(
        llvm::Intrinsic::getOrInsertDeclaration(
            &Module, Mutation == 6 ? llvm::Intrinsic::eh_sjlj_setjmp
                                   : llvm::Intrinsic::eh_sjlj_longjmp),
        {JumpBuffer});
    B.CreateUnreachable();
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    RegistrationSEHParentExitContract Exits;
    Exits.Dispatch = Select;
    if (Mutation != 1)
      Exits.Calls.insert(Jump);
    if (Mutation != 2)
      Exits.ResumptionPredecessors[Resume].push_back(Transfer);
    RegistrationSEHExceptionContract SEH;
    auto Error =
        validateFramePrivacy(*Parent, {Callback}, Frame, {}, {}, {}, {}, 0, {},
                             nullptr, &SEH, nullptr, nullptr, &Exits);
    const bool Failed = bool(Error);
    EXPECT_EQ(Failed, Mutation != 0) << llvm::toString(std::move(Error));
  }
}

// A full local unwind inside a termination callback starts at the native state
// of the callback's invocations. It runs only the enclosing termination
// funclets and their callbacks, not the callback that called it.
TEST(RegistrationSEHRuntimeFrame, LocalUnwindRunsOnlyEnclosingTerminations) {
  for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("local-unwind", Context);
    Module.setDataLayout("e-m:x-p:32:32-i64:64-n8:16:32-S32");
    llvm::IRBuilder<> B(Context);
    auto *Parent = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), false),
        llvm::GlobalValue::ExternalLinkage, "parent", Module);
    Parent->setPersonalityFn(llvm::cast<llvm::Constant>(
        Module
            .getOrInsertFunction("_except_handler3",
                                 llvm::FunctionType::get(B.getInt32Ty(), true))
            .getCallee()));
    auto *CallbackType = llvm::FunctionType::get(
        B.getVoidTy(), {B.getInt8Ty(), B.getPtrTy()}, false);
    auto *Inner = llvm::Function::Create(
        CallbackType, llvm::GlobalValue::InternalLinkage, "inner", Module);
    auto *Outer = llvm::Function::Create(
        CallbackType, llvm::GlobalValue::InternalLinkage, "outer", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Parent);
    auto *Done = llvm::BasicBlock::Create(Context, "done", Parent);
    auto *OuterPad = llvm::BasicBlock::Create(Context, "outer.pad", Parent);
    auto *InnerPad = llvm::BasicBlock::Create(Context, "inner.pad", Parent);
    auto Intrinsic = [&](llvm::Intrinsic::ID ID) {
      return llvm::Intrinsic::getOrInsertDeclaration(&Module, ID);
    };
    B.SetInsertPoint(Entry);
    auto *Frame = B.CreateAlloca(B.getInt8Ty(), B.getInt32(64));
    auto *Register = B.CreateAlloca(B.getInt32Ty());
    B.CreateCall(Intrinsic(llvm::Intrinsic::localescape), {Frame, Register});
    auto *Address = B.CreateCall(Intrinsic(llvm::Intrinsic::localaddress));
    // The ordinary finally call runs at the enclosing state. Inside the inner
    // scope (2) its local unwind would run the inner callback again.
    if (Mutation == 5)
      B.CreateCall(Inner, {B.getInt8(0), Address});
    if (Mutation == 5)
      B.CreateBr(Done);
    else
      B.CreateInvoke(Inner, Done, Mutation == 2 ? InnerPad : OuterPad,
                     {B.getInt8(0), Address});
    B.SetInsertPoint(Done);
    B.CreateRetVoid();
    auto Funclet = [&](llvm::BasicBlock *Pad, llvm::Function *Callback,
                       llvm::BasicBlock *Unwind) {
      B.SetInsertPoint(Pad);
      auto *Token =
          B.CreateCleanupPad(llvm::ConstantTokenNone::get(Context), {});
      if (Mutation == 4 && Callback == Outer)
        B.CreateStore(B.getInt32(0), Register);
      auto *Local = B.CreateCall(Intrinsic(llvm::Intrinsic::localaddress));
      B.CreateCall(Callback, {B.getInt8(1), Local},
                   {llvm::OperandBundleDef("funclet", Token)});
      B.CreateCleanupRet(Token, Unwind);
    };
    Funclet(OuterPad, Outer, nullptr);
    Funclet(InnerPad, Inner, OuterPad);
    auto Recover = [&](llvm::Function *Callback, unsigned Index) {
      return B.CreateCall(Intrinsic(llvm::Intrinsic::localrecover),
                          {Parent, Callback->getArg(1), B.getInt32(Index)});
    };
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Inner));
    auto *InnerFrame = Recover(Inner, 0);
    auto *InnerRegister = Recover(Inner, 1);
    B.CreateStore(
        B.CreatePtrToInt(B.CreateGEP(B.getInt8Ty(), InnerFrame, B.getInt32(16)),
                         B.getInt32Ty()),
        InnerRegister);
    auto Bridge = Module.getOrInsertFunction(
        "local_unwind",
        llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false));
    auto *Unwind =
        B.CreateCall(Bridge, {llvm::ConstantPointerNull::get(B.getPtrTy())});
    auto *Reload = B.CreateLoad(B.getInt32Ty(), InnerRegister);
    B.CreateStore(B.getInt32(42), B.CreateIntToPtr(Reload, B.getPtrTy()));
    B.CreateRetVoid();
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Outer));
    if (Mutation == 1)
      B.CreateStore(B.getInt32(0), Recover(Outer, 1));
    if (Mutation == 3)
      B.CreateStore(B.getInt32(0), B.CreateGEP(B.getInt8Ty(), Recover(Outer, 0),
                                               B.getInt32(48)));
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    RegistrationSEHLocalUnwindContract LocalUnwinds;
    LocalUnwinds.Calls.insert(Unwind);
    RegistrationSEHExceptionContract SEH;
    auto Error = validateFramePrivacy(*Parent, {Inner, Outer}, Frame, {}, {},
                                      {}, {}, 0, {}, nullptr, &SEH, nullptr,
                                      nullptr, nullptr, &LocalUnwinds);
    const bool Failed = bool(Error);
    EXPECT_EQ(Failed, Mutation != 0 && Mutation != 3)
        << llvm::toString(std::move(Error));
    llvm::consumeError(std::move(Error));
  }
}

// A termination callback runs only at its IR invocations, so a parent cell it
// reads holds what each invocation site saw. Unknown or late definitions and
// funclets that a local unwind can also enter keep the entry unwritten.
TEST(RegistrationSEHRuntimeFrame, CallbackEntryReadsParentCellsAtItsCalls) {
  for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("callback-entry", Context);
    Module.setDataLayout("e-m:x-p:32:32-i64:64-n8:16:32-S32");
    llvm::IRBuilder<> B(Context);
    auto *Parent = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), false),
        llvm::GlobalValue::ExternalLinkage, "parent", Module);
    Parent->setPersonalityFn(llvm::cast<llvm::Constant>(
        Module
            .getOrInsertFunction("_except_handler3",
                                 llvm::FunctionType::get(B.getInt32Ty(), true))
            .getCallee()));
    auto *CallbackType = llvm::FunctionType::get(
        B.getVoidTy(), {B.getInt8Ty(), B.getPtrTy()}, false);
    auto *Finally = llvm::Function::Create(
        CallbackType, llvm::GlobalValue::InternalLinkage, "finally", Module);
    // An enclosing __except filter runs in the search pass, before the
    // termination funclet that the unwind then reaches.
    auto *Filter = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), false),
        llvm::GlobalValue::InternalLinkage, "filter", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Parent);
    auto *Normal = llvm::BasicBlock::Create(Context, "normal", Parent);
    auto *Done = llvm::BasicBlock::Create(Context, "done", Parent);
    auto *Pad = llvm::BasicBlock::Create(Context, "pad", Parent);
    auto *Dispatch = llvm::BasicBlock::Create(Context, "dispatch", Parent);
    auto *Catch = llvm::BasicBlock::Create(Context, "catch", Parent);
    auto Intrinsic = [&](llvm::Intrinsic::ID ID) {
      return llvm::Intrinsic::getOrInsertDeclaration(&Module, ID);
    };
    B.SetInsertPoint(Entry);
    auto *Frame = B.CreateAlloca(B.getInt8Ty(), B.getInt32(64));
    B.CreateCall(Intrinsic(llvm::Intrinsic::localescape), {Frame});
    auto *Saved = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt32(32));
    auto *Address = B.CreatePtrToInt(
        B.CreateGEP(B.getInt8Ty(), Frame, B.getInt32(16)), B.getInt32Ty());
    if (Mutation != 3)
      B.CreateStore(Address, Saved);
    // The protected body may raise; the finally then runs from its funclet.
    B.CreateInvoke(Module.getOrInsertFunction(
                       "body", llvm::FunctionType::get(B.getVoidTy(), false)),
                   Normal, Pad);
    B.SetInsertPoint(Normal);
    auto *Local = B.CreateCall(Intrinsic(llvm::Intrinsic::localaddress));
    B.CreateCall(Finally, {B.getInt8(0), Local});
    B.CreateBr(Done);
    B.SetInsertPoint(Done);
    if (Mutation == 3)
      B.CreateStore(Address, Saved);
    B.CreateRetVoid();
    B.SetInsertPoint(Pad);
    auto *Token = B.CreateCleanupPad(llvm::ConstantTokenNone::get(Context), {});
    if (Mutation == 1)
      B.CreateStore(B.getInt32(0), Saved);
    auto *PadLocal = B.CreateCall(Intrinsic(llvm::Intrinsic::localaddress));
    B.CreateCall(Finally, {B.getInt8(1), PadLocal},
                 {llvm::OperandBundleDef("funclet", Token)});
    B.CreateCleanupRet(Token, Mutation >= 5 ? Dispatch : nullptr);
    B.SetInsertPoint(Dispatch);
    auto *Switch =
        B.CreateCatchSwitch(llvm::ConstantTokenNone::get(Context), nullptr, 1);
    Switch->addHandler(Catch);
    B.SetInsertPoint(Catch);
    auto *Handler = B.CreateCatchPad(Switch, {Filter});
    B.CreateCatchRet(Handler, Done);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Finally));
    auto *Recovered = B.CreateCall(Intrinsic(llvm::Intrinsic::localrecover),
                                   {Parent, Finally->getArg(1), B.getInt32(0)});
    auto *Reload = B.CreateLoad(
        B.getInt32Ty(), B.CreateGEP(B.getInt8Ty(), Recovered, B.getInt32(32)));
    B.CreateStore(B.getInt32(42), B.CreateIntToPtr(Reload, B.getPtrTy()));
    RegistrationSEHLocalUnwindContract LocalUnwinds;
    if (Mutation == 4)
      LocalUnwinds.Calls.insert(B.CreateCall(
          Module.getOrInsertFunction(
              "local_unwind",
              llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false)),
          {llvm::ConstantPointerNull::get(B.getPtrTy())}));
    B.CreateRetVoid();
    if (Mutation == 2) {
      auto *Other = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), false),
          llvm::GlobalValue::ExternalLinkage, "other", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Other));
      B.CreateCall(Finally, {B.getInt8(0),
                             llvm::ConstantPointerNull::get(B.getPtrTy())});
      B.CreateRetVoid();
    }
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Filter));
    auto *ParentFrame = B.CreateCall(
        Intrinsic(llvm::Intrinsic::eh_recoverfp),
        {Parent, B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                                  &Module, llvm::Intrinsic::frameaddress,
                                  {B.getPtrTy()}),
                              {B.getInt32(1)})});
    auto *FilterFrame = B.CreateCall(Intrinsic(llvm::Intrinsic::localrecover),
                                     {Parent, ParentFrame, B.getInt32(0)});
    if (Mutation >= 5)
      B.CreateStore(B.getInt32(0),
                    B.CreateGEP(B.getInt8Ty(), FilterFrame,
                                B.getInt32(Mutation == 5 ? 32 : 48)));
    B.CreateRet(B.getInt32(1));
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    RegistrationSEHExceptionContract SEH;
    RegistrationSEHScopeState Scopes;
    Scopes.CatchReturns[Handler] =
        llvm::cast<llvm::CatchReturnInst>(Catch->getTerminator());
    auto Error = validateFramePrivacy(*Parent, {Finally, Filter}, Frame, {}, {},
                                      {}, {}, 0, {}, nullptr, &SEH, nullptr,
                                      &Scopes, nullptr, &LocalUnwinds);
    const bool Failed = bool(Error);
    EXPECT_EQ(Failed, Mutation != 0 && Mutation != 6)
        << llvm::toString(std::move(Error));
    llvm::consumeError(std::move(Error));
  }
}
} // namespace
