//===- LLVMCFrameMemoryTests.cpp - Frame memory preservation tests
//----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/c/pass/LLVMC/LLVMCPasses.h"

#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"

#include <vector>

namespace {
using namespace neverd;

struct FrameFixture {
  llvm::LLVMContext Context;
  llvm::Module Module{"frame-memory", Context};
  llvm::IRBuilder<> B{Context};
  llvm::Function *Fn;
  llvm::AllocaInst *Frame;
  llvm::Value *Base;

  FrameFixture() {
    Module.setDataLayout("e-p:64:64");
    Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getInt1Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "frame_memory", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 152), nullptr,
                           "frame");
    Base = B.CreatePtrToInt(B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(72)),
                            B.getInt64Ty(), "rsp_init");
  }

  llvm::Value *address(llvm::Value *Origin, int64_t Offset) {
    return B.CreateIntToPtr(B.CreateAdd(Origin, B.getInt64(Offset)),
                            B.getPtrTy());
  }
};

TEST(LLVMCFrameMemory, AByteBorrowKeepsExactlyItsOverlappingStoresLive) {
  for (bool Retain : {false, true}) {
    SCOPED_TRACE(Retain);
    FrameFixture F;
    auto &B = F.B;
    auto *First = F.address(F.Base, -48);
    auto *Last = F.address(F.Base, -40);
    auto *Other = F.address(F.Base, -32);
    auto *A = B.CreateStore(B.getInt64(0), First);
    auto *Z = B.CreateStore(B.getInt64(1), Last);
    auto *Unrelated = B.CreateStore(B.getInt64(2), Other);
    auto *Observed = B.CreateStore(B.getInt64(3), F.address(F.Base, -16), true);
    auto Read =
        F.Module.getOrInsertFunction("read_bytes", B.getVoidTy(), B.getPtrTy());
    // An eight-byte span straddles two words. Its address is not the
    // start of either word, so testing only exact slot equality is wrong.
    auto *Call = B.CreateCall(Read, {F.address(F.Base, -45)});
    if (Retain)
      B.CreateCall(Read, {First});
    B.CreateRet(B.getInt32(0));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn,
                           [&](const llvm::CallBase &Use, unsigned) {
                             return &Use == Call ? 8u : 0u;
                           });
    EXPECT_FALSE(State.DeadFrameStores.count(A));
    EXPECT_FALSE(State.DeadFrameStores.count(Z));
    EXPECT_FALSE(State.DeadFrameStores.count(Observed));
    EXPECT_EQ(State.DeadFrameStores.count(Unrelated), Retain ? 0u : 1u);
  }
}

TEST(LLVMCFrameMemory, AByteBorrowCanUseASignExtendedFullPointer) {
  for (bool Narrow : {false, true})
    for (bool Known : {false, true}) {
      SCOPED_TRACE(testing::Message() << Narrow << Known);
      FrameFixture F;
      auto &B = F.B;
      if (!Narrow)
        F.Module.setDataLayout("e-p:32:32");
      auto *Local = B.CreateGEP(B.getInt8Ty(), F.Frame, B.getInt32(24));
      auto *Save = B.CreateGEP(B.getInt8Ty(), F.Frame, B.getInt32(32));
      auto *Init = B.CreateStore(B.getInt32(5), Local);
      auto *Other = B.CreateStore(B.getInt64(7), Save);
      auto *Pointer = B.CreatePtrToInt(Local, B.getInt32Ty());
      auto *Carrier = B.CreateSExt(Pointer, B.getInt64Ty());
      auto Read = F.Module.getOrInsertFunction("read_bytes", B.getVoidTy(),
                                               B.getInt64Ty());
      B.CreateCall(Read, {Carrier});
      auto *Ret = B.CreateRet(B.getInt32(0));
      LLVMCAnalysisState State;
      const auto Borrow = [&](const llvm::CallBase &, unsigned) {
        return Known ? 4u : 0u;
      };
      analyzeDeadFrameStores(State, *F.Fn, Borrow);
      EXPECT_FALSE(State.DeadFrameStores.count(Init));
      EXPECT_EQ(State.DeadFrameStores.count(Other), Known && !Narrow ? 1u : 0u);
      ASSERT_EQ(State.FrameEscapes.size(), 1u);
      EXPECT_EQ(State.FrameEscapes.front().BorrowedBytes,
                Known && !Narrow ? 4u : 0u);
      EXPECT_EQ(hasOnlyBoundedFrameAccesses(State, *F.Frame), Known && !Narrow);
      // Never claim the full register's sign bits are a pointer.
      EXPECT_FALSE(State.FramePointerLocations.count(Carrier));

      // Using the very same carrier as an integer exposes the address.
      B.SetInsertPoint(Ret);
      Ret->setOperand(0, B.CreateTrunc(Carrier, B.getInt32Ty()));
      analyzeDeadFrameStores(State, *F.Fn, Borrow);
      EXPECT_FALSE(hasOnlyBoundedFrameAccesses(State, *F.Frame));
    }
}

TEST(LLVMCFrameMemory, EntrySpillNeedsAFullOverwriteOnEveryReadingPath) {
  enum Case {
    All,
    Missing,
    Partial,
    Padding,
    Volatile,
    Escape,
    LostBits,
    Wide
  };
  for (Case Kind :
       {All, Missing, Partial, Padding, Volatile, Escape, LostBits, Wide}) {
    SCOPED_TRACE(Kind);
    FrameFixture F;
    F.Module.setTargetTriple(llvm::Triple("i686-pc-windows-msvc"));
    if (Kind != Wide)
      F.Module.setDataLayout("e-p:32:32");
    auto &B = F.B;
    auto *Seed = llvm_source_unknown::createEntrySeed(B, B.getInt32Ty());
    auto *ESP = B.CreateTrunc(F.Base, B.getInt32Ty());
    auto *Word = B.CreateSub(ESP, B.getInt32(8));
    auto *Ptr = B.CreateIntToPtr(Word, B.getPtrTy());
    auto *Store = B.CreateStore(Seed, Ptr, Kind == Volatile);
    auto *Left = llvm::BasicBlock::Create(F.Context, "left", F.Fn);
    auto *Right = llvm::BasicBlock::Create(F.Context, "right", F.Fn);
    auto *Join = llvm::BasicBlock::Create(F.Context, "join", F.Fn);
    B.CreateCondBr(F.Fn->getArg(0), Left, Right);
    B.SetInsertPoint(Left);
    if (Kind == Escape) {
      auto Observer =
          F.Module.getOrInsertFunction("inspect", B.getVoidTy(), B.getPtrTy());
      B.CreateCall(Observer, {Ptr});
    }
    if (Kind == LostBits) {
      auto *Short = B.CreateTrunc(Word, B.getInt16Ty());
      auto *Other = B.CreateIntToPtr(Short, B.getPtrTy());
      B.CreateLoad(B.getInt8Ty(), Other, true);
    }
    B.CreateStore(B.getInt32(1), Ptr);
    B.CreateBr(Join);
    B.SetInsertPoint(Right);
    if (Kind == Partial)
      B.CreateStore(B.getInt16(2), Ptr);
    else if (Kind == Padding) {
      // A store of {i8, i32} spans the word, but its first field only
      // accounts for the low byte. Do not rely on the padding bytes.
      auto *Pair = llvm::StructType::get(B.getInt8Ty(), B.getInt32Ty());
      B.CreateStore(llvm::Constant::getNullValue(Pair), Ptr);
    } else if (Kind != Missing)
      B.CreateStore(B.getInt32(2), Ptr);
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    B.CreateRet(B.CreateLoad(B.getInt32Ty(), F.address(F.Base, -8)));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Store), Kind == All ? 1u : 0u);
  }
}

TEST(LLVMCFrameMemory, CounterPrunesOnlyInfeasibleSpillReads) {
  enum Case {
    Disjoint,
    Overlap,
    Partial,
    EarlyExit,
    UnknownExit,
    Escape,
    ExtraIndex,
    Volatile,
    UnknownStart,
    UnknownStep,
    OutOfRange
  };
  for (Case Kind :
       {Disjoint, Overlap, Partial, EarlyExit, UnknownExit, Escape, ExtraIndex,
        Volatile, UnknownStart, UnknownStep, OutOfRange}) {
    SCOPED_TRACE(Kind);
    FrameFixture F;
    F.Module.setTargetTriple(llvm::Triple("arm-unknown-linux-gnueabihf"));
    F.Module.setDataLayout("e-p:32:32");
    auto &B = F.B;
    auto *Bytes = B.CreatePtrToInt(F.Frame, B.getInt32Ty());
    auto *Ptr = B.CreateGEP(B.getInt8Ty(), F.Frame, B.getInt32(32));
    auto *Seed = llvm_source_unknown::createEntrySeed(B, B.getInt32Ty());
    auto *Store = B.CreateStore(Seed, Ptr);
    Store->setVolatile(Kind == Volatile);
    auto *Variable = B.CreateZExt(F.Fn->getArg(0), B.getInt32Ty());
    if (Kind == Escape) {
      auto Inspect =
          F.Module.getOrInsertFunction("inspect", B.getVoidTy(), B.getPtrTy());
      B.CreateCall(Inspect, {Ptr});
    }
    auto Block = [&](const char *Name) {
      return llvm::BasicBlock::Create(F.Context, Name, F.Fn);
    };
    auto *Header = Block("header");
    auto *Test = Block("test");
    auto *Read = Block("read");
    auto *Latch = Block("latch");
    auto *Done = Block("done");
    B.CreateBr(Header);
    B.SetInsertPoint(Header);
    auto *Count = B.CreatePHI(B.getInt32Ty(), 2);
    Count->addIncoming(Kind == UnknownStart ? Variable : B.getInt32(0),
                       &F.Fn->getEntryBlock());
    auto *Indexed = B.CreateAdd(Bytes, Count);
    const unsigned Offset = Kind == Overlap      ? 28
                            : Kind == Partial    ? 26
                            : Kind == OutOfRange ? 148
                                                 : 24;
    auto *Addr = B.CreateAdd(Indexed, B.getInt32(Offset));
    if (Kind == ExtraIndex)
      Addr = B.CreateAdd(Addr, B.CreateZExt(F.Fn->getArg(0), B.getInt32Ty()));
    auto *Word =
        B.CreateLoad(B.getInt32Ty(), B.CreateIntToPtr(Addr, B.getPtrTy()));
    B.CreateCondBr(B.CreateICmpEQ(Count, B.getInt32(0)), Latch, Test);
    B.SetInsertPoint(Test);
    auto *Pred =
        Kind == UnknownExit
            ? F.Fn->getArg(0)
            : B.CreateICmpEQ(Count, B.getInt32(Kind == EarlyExit ? 8 : 4));
    B.CreateCondBr(Pred, Latch, Read);
    B.SetInsertPoint(Read);
    B.CreateRet(B.CreateLoad(B.getInt32Ty(), Ptr));
    B.SetInsertPoint(Latch);
    auto *Next =
        B.CreateAdd(Count, Kind == UnknownStep ? Variable : B.getInt32(4));
    Count->addIncoming(Next, Latch);
    B.CreateCondBr(B.CreateICmpEQ(Next, B.getInt32(8)), Done, Header);
    B.SetInsertPoint(Done);
    B.CreateRet(Word);
    ASSERT_FALSE(llvm::verifyFunction(*F.Fn, &llvm::errs()));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Store), Kind == Disjoint ? 1u : 0u);
    EXPECT_TRUE(State.RawFrameAllocas.count(F.Frame));
    EXPECT_FALSE(hasOnlyBoundedFrameAccesses(State, *F.Frame));
  }
}

TEST(LLVMCFrameMemory, EarlierOverlappingReadMattersOnlyOnABackEdge) {
  for (bool Loop : {false, true}) {
    SCOPED_TRACE(Loop);
    FrameFixture F;
    F.Module.setTargetTriple(llvm::Triple("i686-pc-windows-msvc"));
    F.Module.setDataLayout("e-p:32:32");
    auto &B = F.B;
    auto *Seed = llvm_source_unknown::createEntrySeed(B, B.getInt32Ty());
    auto *Word = B.CreateTrunc(F.Base, B.getInt32Ty());
    auto *Ptr = B.CreateIntToPtr(Word, B.getPtrTy());
    auto *Body = llvm::BasicBlock::Create(F.Context, "body", F.Fn);
    auto *Exit = llvm::BasicBlock::Create(F.Context, "exit", F.Fn);
    B.CreateStore(B.getInt32(7), Ptr);
    B.CreateBr(Body);
    B.SetInsertPoint(Body);
    auto *Byte = B.CreateLoad(B.getInt8Ty(), F.address(F.Base, 3), true);
    auto *Store = B.CreateStore(Seed, Ptr);
    if (Loop)
      B.CreateCondBr(F.Fn->getArg(0), Body, Exit);
    else
      B.CreateBr(Exit);
    B.SetInsertPoint(Exit);
    B.CreateRet(B.CreateZExt(Byte, B.getInt32Ty()));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Store), Loop ? 0u : 1u);
  }
}

TEST(LLVMCFrameMemory, ExceptionOnlyReadKeepsTheEntrySpill) {
  for (bool Overlap : {false, true}) {
    SCOPED_TRACE(Overlap);
    FrameFixture F;
    F.Module.setTargetTriple(llvm::Triple("i686-pc-windows-msvc"));
    F.Module.setDataLayout("e-p:32:32");
    auto &B = F.B;
    F.Fn->setPersonalityFn(llvm::cast<llvm::Constant>(
        F.Module.getOrInsertFunction("_except_handler3", B.getInt32Ty())
            .getCallee()));
    auto *Seed = llvm_source_unknown::createEntrySeed(B, B.getInt32Ty());
    auto *Word = B.CreateTrunc(F.Base, B.getInt32Ty());
    auto *Ptr = B.CreateIntToPtr(Word, B.getPtrTy());
    auto *Store = B.CreateStore(Seed, Ptr);
    auto *Normal = llvm::BasicBlock::Create(F.Context, "normal", F.Fn);
    auto *Cleanup = llvm::BasicBlock::Create(F.Context, "cleanup", F.Fn);
    B.CreateInvoke(F.Module.getOrInsertFunction("work", B.getVoidTy()), Normal,
                   Cleanup);
    B.SetInsertPoint(Normal);
    B.CreateStore(B.getInt32(7), Ptr);
    B.CreateRet(B.getInt32(0));
    B.SetInsertPoint(Cleanup);
    auto *Pad = B.CreateCleanupPad(llvm::ConstantTokenNone::get(F.Context), {});
    B.CreateLoad(B.getInt8Ty(), F.address(F.Base, Overlap ? 3 : 4), true);
    B.CreateCleanupRet(Pad, nullptr);
    ASSERT_FALSE(llvm::verifyFunction(*F.Fn, &llvm::errs()));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Store), Overlap ? 0u : 1u);
  }
}

TEST(LLVMCFrameMemory, TargetIndexWidthPreservesNegativeTypedOffsets) {
  for (const char *Layout : {"e-p:32:32", "e-p:64:64:64:32", "e-p:64:64"}) {
    SCOPED_TRACE(Layout);
    FrameFixture F;
    F.Module.setDataLayout(Layout);
    auto *Top = F.B.CreateGEP(F.B.getInt8Ty(), F.Frame, F.B.getInt64(72));
    auto *Back = F.B.CreateGEP(F.B.getInt32Ty(), Top, F.B.getInt64(-3));
    auto *Store = F.B.CreateStore(F.B.getInt32(739), Back);
    auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Back);
    F.B.CreateRet(Load);
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    const auto It = State.FramePointerLocations.find(Back);
    ASSERT_NE(It, State.FramePointerLocations.end());
    EXPECT_EQ(It->second.first, F.Frame);
    EXPECT_EQ(It->second.second, 60);
    EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  }
}

TEST(LLVMCFrameMemory, NoFrameFunctionClearsPreviousFrameFacts) {
  FrameFixture F;
  F.B.CreateStore(F.B.getInt32(739), F.address(F.Base, 0));
  F.B.CreateRet(F.B.getInt32(0));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  ASSERT_NE(State.DeadFrameAllocas.count(F.Frame), 0u);
  ASSERT_FALSE(State.DeadFrameStores.empty());
  ASSERT_FALSE(State.FramePointerLocations.empty());

  auto *Plain = llvm::Function::Create(
      llvm::FunctionType::get(F.B.getInt32Ty(), {F.B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "plain_memory", F.Module);
  F.B.SetInsertPoint(llvm::BasicBlock::Create(F.Context, "entry", Plain));
  auto *Home = F.B.CreateAlloca(F.B.getInt32Ty());
  F.B.CreateStore(F.B.getInt32(41), Home);
  F.B.CreateStore(F.B.CreateLoad(F.B.getInt32Ty(), Home), Plain->getArg(0));
  F.B.CreateRet(F.B.CreateLoad(F.B.getInt32Ty(), Plain->getArg(0)));
  analyzeDeadFrameStores(State, *Plain);
  EXPECT_TRUE(State.DeadFrameAllocas.empty());
  EXPECT_TRUE(State.DeadFrameStores.empty());
  EXPECT_TRUE(State.FramePointerLocations.empty());
  EXPECT_TRUE(State.RawFrameLocations.empty());
  EXPECT_TRUE(State.RawFrameAllocas.empty());
  EXPECT_TRUE(State.FrameEscapes.empty());
}

TEST(LLVMCFrameMemory, FrameDiscoveryIncludesLaterBlocks) {
  llvm::LLVMContext Context;
  llvm::Module Module("later-frame", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {}, false),
      llvm::GlobalValue::ExternalLinkage, "later_frame", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
  auto *Later = llvm::BasicBlock::Create(Context, "later", Fn);
  B.CreateBr(Later);
  B.SetInsertPoint(Later);
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 32));
  auto *Address = B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(4));
  auto *Store = B.CreateStore(B.getInt32(739), Address);
  B.CreateRet(B.CreateLoad(B.getInt32Ty(), Address));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *Fn);
  EXPECT_EQ(State.FramePointerLocations.at(Address),
            (std::pair<const llvm::AllocaInst *, int64_t>{Frame, 4}));
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
}

TEST(LLVMCFrameMemory, PhiReadsKeepBothBranchStores) {
  FrameFixture F;
  auto *Normal = llvm::BasicBlock::Create(F.Context, "normal", F.Fn);
  auto *Handler = llvm::BasicBlock::Create(F.Context, "handler", F.Fn);
  auto *Join = llvm::BasicBlock::Create(F.Context, "join", F.Fn);
  auto *Adjusted = F.B.CreateSub(F.Base, F.B.getInt64(56));
  F.B.CreateCondBr(F.Fn->getArg(0), Normal, Handler);
  F.B.SetInsertPoint(Normal);
  auto *NormalStore =
      F.B.CreateStore(F.B.getInt32(-100), F.address(Adjusted, 32));
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Handler);
  auto *HandlerStore = F.B.CreateStore(F.B.getInt32(41), F.address(F.Base, 32));
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Join);
  auto *Address = F.B.CreatePHI(F.B.getInt64Ty(), 2);
  Address->addIncoming(Adjusted, Normal);
  Address->addIncoming(F.Base, Handler);
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), F.address(Address, 32));
  F.B.CreateRet(Load);

  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(NormalStore), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(HandlerStore), 0u);
  EXPECT_EQ(State.RawFrameLocations.count({F.Frame, 48}), 1u);
  EXPECT_EQ(State.RawFrameLocations.count({F.Frame, 104}), 1u);
  EXPECT_EQ(State.RawFrameLocationsInRecord,
            (std::set<std::pair<const llvm::AllocaInst *, int64_t>>{
                {F.Frame, 48}, {F.Frame, 104}}));
  EXPECT_EQ(State.FramePointerLocations.count(Load->getPointerOperand()), 0u);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(NormalStore), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(HandlerStore), 0u);
  EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
}

TEST(LLVMCFrameMemory, PhiStoresKeepTheirBytesAndTheJoinInTheFrame) {
  // A store through a join of two frame addresses, made after an offset is
  // added to the join, writes bytes a direct read may take. Each place it
  // can write stays raw for the bytes it covers, and so does the place the
  // join itself points at, which the C variable holds before the offset.
  FrameFixture F;
  auto *Normal = llvm::BasicBlock::Create(F.Context, "normal", F.Fn);
  auto *Other = llvm::BasicBlock::Create(F.Context, "other", F.Fn);
  auto *Join = llvm::BasicBlock::Create(F.Context, "join", F.Fn);
  auto *Lower = F.B.CreateSub(F.Base, F.B.getInt64(56));
  F.B.CreateCondBr(F.Fn->getArg(0), Normal, Other);
  F.B.SetInsertPoint(Normal);
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Other);
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Join);
  auto *Address = F.B.CreatePHI(F.B.getInt64Ty(), 2);
  Address->addIncoming(Lower, Normal);
  Address->addIncoming(F.Base, Other);
  F.B.CreateStore(F.B.getInt64(7), F.address(Address, 8));
  auto *Direct = F.B.CreateLoad(F.B.getInt32Ty(), F.address(F.Base, 12));
  F.B.CreateRet(Direct);

  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  // The frame base is 72 bytes into the frame: the store reaches 24 and 80.
  for (const int64_t Written : {24, 80}) {
    ASSERT_EQ(State.RawFrameLocations.count({F.Frame, Written}), 1u);
    EXPECT_EQ(State.RawFrameExtents.at({F.Frame, Written}), 8u);
  }
  for (const int64_t Joined : {16, 72}) {
    ASSERT_EQ(State.RawFrameLocations.count({F.Frame, Joined}), 1u);
    EXPECT_EQ(State.RawFrameExtents.at({F.Frame, Joined}), 1u);
  }
  // A frame record keeps its members where the frame's bytes are: only a
  // read through such a pointer leaves its place unnamed there.
  EXPECT_TRUE(State.RawFrameLocationsInRecord.empty());
  EXPECT_TRUE(State.RawFrameAllocas.empty());
}

TEST(LLVMCFrameMemory, EqualPhiAddressesShareTheStoresFrameLocation) {
  FrameFixture F;
  auto *Normal = llvm::BasicBlock::Create(F.Context, "normal", F.Fn);
  auto *Handler = llvm::BasicBlock::Create(F.Context, "handler", F.Fn);
  auto *Join = llvm::BasicBlock::Create(F.Context, "join", F.Fn);
  F.B.CreateCondBr(F.Fn->getArg(0), Normal, Handler);
  F.B.SetInsertPoint(Normal);
  auto *NormalSP = F.B.CreateSub(F.Base, F.B.getInt64(56));
  auto *NormalPtr = F.address(NormalSP, 32);
  F.B.CreateStore(F.B.getInt32(-100), NormalPtr);
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Handler);
  auto *HandlerSP = F.B.CreateSub(F.Base, F.B.getInt64(56));
  auto *HandlerPtr = F.address(HandlerSP, 32);
  F.B.CreateStore(F.B.getInt32(41), HandlerPtr);
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Join);
  auto *SP = F.B.CreatePHI(F.B.getInt64Ty(), 2);
  SP->addIncoming(NormalSP, Normal);
  SP->addIncoming(HandlerSP, Handler);
  auto *JoinedPtr = F.address(SP, 32);
  F.B.CreateRet(F.B.CreateLoad(F.B.getInt32Ty(), JoinedPtr));

  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  for (const llvm::Value *Ptr : {NormalPtr, HandlerPtr, JoinedPtr}) {
    const auto It = State.FramePointerLocations.find(Ptr);
    ASSERT_NE(It, State.FramePointerLocations.end());
    EXPECT_EQ(It->second.first, F.Frame);
    EXPECT_EQ(It->second.second, 48);
  }
  EXPECT_EQ(State.RawFrameLocations.count({F.Frame, 48}), 0u);
}

TEST(LLVMCFrameMemory, StoreOnOneBranchCannotFeedJoinedLoad) {
  FrameFixture F;
  auto *Left = llvm::BasicBlock::Create(F.Context, "left", F.Fn);
  auto *Right = llvm::BasicBlock::Create(F.Context, "right", F.Fn);
  auto *Join = llvm::BasicBlock::Create(F.Context, "join", F.Fn);
  auto *Ptr = F.address(F.Base, 8);
  F.B.CreateCondBr(F.Fn->getArg(0), Left, Right);
  F.B.SetInsertPoint(Left);
  auto *Store = F.B.CreateStore(F.B.getInt32(17), Ptr);
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Right);
  F.B.CreateBr(Join);
  F.B.SetInsertPoint(Join);
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Ptr);
  F.B.CreateRet(Load);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
}

TEST(LLVMCFrameMemory, MutableCarrierIsNotAnSSAFrameAddressProof) {
  FrameFixture F;
  auto *Carrier = F.B.CreateAlloca(F.B.getPtrTy());
  F.B.CreateStore(F.address(F.Base, 8), Carrier);
  auto *Mutate = llvm::Function::Create(
      llvm::FunctionType::get(F.B.getVoidTy(), {F.B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "mutate_carrier", F.Module);
  F.B.CreateCall(Mutate, {Carrier});
  auto *Ptr = F.B.CreateLoad(F.B.getPtrTy(), Carrier);
  F.B.CreateRet(F.B.CreateLoad(F.B.getInt32Ty(), Ptr));

  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_EQ(State.FramePointerLocations.count(Ptr), 0u);
}

TEST(LLVMCFrameMemory, UnresolvedSubLoadKeepsFrame) {
  FrameFixture F;
  auto *Ptr = F.address(F.Base, 8);
  auto *Store = F.B.CreateStore(F.B.getInt32(17), Ptr);
  auto *Adjusted = F.B.CreateSub(F.Base, F.B.getInt64(24));
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), F.address(Adjusted, 32));
  F.B.CreateRet(Load);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  // A proved address may forward; otherwise the backing store must survive.
  EXPECT_TRUE(State.ForwardedLoads.count(Load) ||
              (!State.DeadFrameAllocas.count(F.Frame) &&
               !State.DeadFrameStores.count(Store)));
}

TEST(LLVMCFrameMemory, DifferentWidthReadCannotUseWholeStoredValue) {
  FrameFixture F;
  auto *Ptr = F.address(F.Base, 8);
  auto *Store = F.B.CreateStore(F.B.getInt64(0x1234567800000011ULL), Ptr);
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Ptr);
  F.B.CreateRet(Load);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
}

TEST(LLVMCFrameMemory, StraightLineStoreStillForwards) {
  FrameFixture F;
  auto *Ptr = F.address(F.Base, 8);
  auto *Value = F.B.getInt32(17);
  auto *Store = F.B.CreateStore(Value, Ptr);
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Ptr);
  F.B.CreateRet(Load);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.ForwardedLoads[Load], Value);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 1u);
}

TEST(LLVMCFrameMemory, BitOffsetsNeedKnownZeroAddressBits) {
  for (unsigned Width : {32u, 64u})
    for (unsigned Mask : {4u, 12u, 16u})
      for (bool Shifted : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Width << ":" << Mask << ":" << Shifted);
        FrameFixture F;
        auto &B = F.B;
        if (Width == 32)
          F.Module.setDataLayout("e-p:32:32");
        F.Frame->setAlignment(llvm::Align(16));
        auto *Origin = B.CreatePtrToInt(F.Frame, B.getIntNTy(Width));
        auto *Base =
            Shifted ? B.CreateAdd(Origin, B.getIntN(Width, 4)) : Origin;
        auto *Address = B.CreateIntToPtr(
            B.CreateOr(Base, B.getIntN(Width, Mask)), B.getPtrTy());
        auto *Slot = B.CreateGEP(B.getInt8Ty(), F.Frame, B.getInt32(Mask));
        auto *Store = B.CreateStore(B.getInt32(17), Slot);
        auto *Load = B.CreateLoad(B.getInt32Ty(), Address);
        B.CreateRet(Load);
        ASSERT_FALSE(llvm::verifyModule(F.Module));
        LLVMCAnalysisState State;
        analyzeDeadFrameStores(State, *F.Fn);
        analyzeStoreForwarding(State, *F.Fn);
        if (!Shifted && Mask < 16) {
          ASSERT_TRUE(State.FramePointerLocations.count(Address));
          EXPECT_EQ(State.FramePointerLocations.at(Address).second, Mask);
          EXPECT_EQ(State.ForwardedLoads[Load], Store->getValueOperand());
        } else {
          EXPECT_FALSE(State.FramePointerLocations.count(Address));
          EXPECT_FALSE(State.ForwardedLoads.count(Load));
          EXPECT_FALSE(State.DeadFrameStores.count(Store));
        }
      }
}

TEST(LLVMCFrameMemory, DisjointBitsOnAnAdjustedBaseAreAByteOffset) {
  for (bool Disjoint : {false, true}) {
    FrameFixture F;
    auto &B = F.B;
    F.Frame->setAlignment(llvm::Align(16));
    auto *Adjusted = B.CreateAdd(F.Base, B.getInt64(-72));
    auto *Bits = B.CreateOr(Adjusted, B.getInt64(12));
    llvm::cast<llvm::PossiblyDisjointInst>(Bits)->setIsDisjoint(Disjoint);
    auto *Address = B.CreateIntToPtr(Bits, B.getPtrTy());
    auto *Store = B.CreateStore(B.getInt32(19), F.address(F.Base, -60));
    auto *Load = B.CreateLoad(B.getInt32Ty(), Address);
    B.CreateRet(Load);
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    analyzeStoreForwarding(State, *F.Fn);
    if (Disjoint) {
      ASSERT_TRUE(State.FramePointerLocations.count(Address));
      EXPECT_EQ(State.FramePointerLocations.at(Address).second, 12);
      EXPECT_EQ(State.ForwardedLoads[Load], Store->getValueOperand());
    } else {
      EXPECT_FALSE(State.FramePointerLocations.count(Address));
      EXPECT_FALSE(State.ForwardedLoads.count(Load));
      EXPECT_FALSE(State.DeadFrameStores.count(Store));
    }
  }
}

TEST(LLVMCFrameMemory, NarrowedAddressCannotForwardFromOriginalFrame) {
  for (bool TruncatePointer : {false, true}) {
    SCOPED_TRACE(TruncatePointer);
    FrameFixture F;
    auto *Ptr = F.address(F.Base, 8);
    auto *Store = F.B.CreateStore(F.B.getInt32(17), Ptr);
    llvm::Value *Narrow =
        TruncatePointer
            ? F.B.CreatePtrToInt(Ptr, F.B.getInt32Ty())
            : F.B.CreateTrunc(F.B.CreatePtrToInt(Ptr, F.B.getInt64Ty()),
                              F.B.getInt32Ty());
    auto *Wrapped = F.B.CreateIntToPtr(F.B.CreateZExt(Narrow, F.B.getInt64Ty()),
                                       F.B.getPtrTy());
    auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Wrapped);
    F.B.CreateRet(Load);
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    analyzeStoreForwarding(State, *F.Fn);
    // Removing the upper address bits can select unrelated memory. It does
    // not prove an exact read from the original frame allocation.
    EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
    EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
    EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
    EXPECT_EQ(State.FramePointerLocations.count(Wrapped), 0u);
  }
}

TEST(LLVMCFrameMemory, PartialOverlappingReadKeepsProducer) {
  FrameFixture F;
  auto *Store = F.B.CreateStore(F.B.getInt64(0x1234567800000011ULL),
                                F.address(F.Base, 8));
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), F.address(F.Base, 12));
  F.B.CreateRet(Load);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
}

TEST(LLVMCFrameMemory, LoadedScalarIsNotItsStorageAddress) {
  FrameFixture F;
  auto *Ptr = F.address(F.Base, 8);
  auto *Value = F.B.getInt64(4096);
  F.B.CreateStore(Value, Ptr);
  auto *Load = F.B.CreateLoad(F.B.getInt64Ty(), Ptr);
  auto *Indirect = F.B.CreateLoad(F.B.getInt32Ty(),
                                  F.B.CreateIntToPtr(Load, F.B.getPtrTy()));
  F.B.CreateRet(Indirect);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.ForwardedLoads[Load], Value);
  EXPECT_EQ(State.ForwardedLoads.count(Indirect), 0u);
}

TEST(LLVMCFrameMemory, SelectReadsKeepBothPossibleStores) {
  FrameFixture F;
  auto *A = F.address(F.Base, 8);
  auto *B = F.address(F.Base, 16);
  auto *SA = F.B.CreateStore(F.B.getInt32(17), A);
  auto *SB = F.B.CreateStore(F.B.getInt32(41), B);
  auto *Load =
      F.B.CreateLoad(F.B.getInt32Ty(), F.B.CreateSelect(F.Fn->getArg(0), A, B));
  F.B.CreateRet(Load);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(SA), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(SB), 0u);
  EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
}

TEST(LLVMCFrameMemory, MixedAddressAlternativesCannotForward) {
  for (bool UsePhi : {false, true}) {
    for (bool Literal : {false, true}) {
      SCOPED_TRACE(UsePhi);
      SCOPED_TRACE(Literal);
      FrameFixture F;
      auto *FramePtr = F.address(F.Base, 8);
      auto *Store = F.B.CreateStore(F.B.getInt32(17), FramePtr);
      llvm::Value *Other = nullptr;
      if (Literal) {
        Other = F.B.CreateIntToPtr(F.B.getInt64(4096), F.B.getPtrTy());
      } else {
        Other = F.B.CreateAlloca(F.B.getInt32Ty());
        F.B.CreateStore(F.B.getInt32(41), Other);
      }
      llvm::Value *Ptr = nullptr;
      if (UsePhi) {
        auto *Left = llvm::BasicBlock::Create(F.Context, "left", F.Fn);
        auto *Right = llvm::BasicBlock::Create(F.Context, "right", F.Fn);
        auto *Join = llvm::BasicBlock::Create(F.Context, "join", F.Fn);
        F.B.CreateCondBr(F.Fn->getArg(0), Left, Right);
        F.B.SetInsertPoint(Left);
        F.B.CreateBr(Join);
        F.B.SetInsertPoint(Right);
        F.B.CreateBr(Join);
        F.B.SetInsertPoint(Join);
        auto *Phi = F.B.CreatePHI(F.B.getPtrTy(), 2);
        Phi->addIncoming(FramePtr, Left);
        Phi->addIncoming(Other, Right);
        Ptr = Phi;
      } else {
        Ptr = F.B.CreateSelect(F.Fn->getArg(0), FramePtr, Other);
      }
      auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Ptr);
      F.B.CreateRet(Load);
      LLVMCAnalysisState State;
      analyzeDeadFrameStores(State, *F.Fn);
      analyzeStoreForwarding(State, *F.Fn);
      EXPECT_EQ(State.ForwardedLoads.count(Load), 0u);
      EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
      EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
    }
  }
}

TEST(LLVMCFrameMemory, MixedDestinationStoreKeepsExternalWrite) {
  FrameFixture F;
  auto *Other = F.B.CreateAlloca(F.B.getInt32Ty());
  auto *Ptr = F.B.CreateSelect(F.Fn->getArg(0), F.address(F.Base, 8), Other);
  auto *Store = F.B.CreateStore(F.B.getInt32(17), Ptr);
  F.B.CreateRet(F.B.CreateLoad(F.B.getInt32Ty(), Other));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
}

TEST(LLVMCFrameMemory, ExportedFrameAddressKeepsStoredBytes) {
  FrameFixture F;
  auto *Out = new llvm::GlobalVariable(F.Module, F.B.getPtrTy(), false,
                                       llvm::GlobalValue::ExternalLinkage,
                                       nullptr, "out");
  auto *Store = F.B.CreateStore(F.B.getInt32(17), F.address(F.Base, 8));
  auto *Escape = F.B.CreateStore(F.Frame, Out);
  F.B.CreateRet(F.B.getInt32(0));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(Escape), 0u);
  EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
}

/// Whether an escape of \p State passes on the address of \p Location.
bool escapes(const LLVMCAnalysisState &State,
             std::pair<const llvm::AllocaInst *, int64_t> Location) {
  for (const auto &Escape : State.FrameEscapes)
    if (Escape.Locations.count(Location))
      return true;
  return false;
}

bool escapesUnresolved(const LLVMCAnalysisState &State,
                       const llvm::AllocaInst *Frame) {
  for (const auto &Escape : State.FrameEscapes)
    if (Escape.UnresolvedFrames.count(Frame))
      return true;
  return false;
}

/// `init(&s); return s.buf;`: a call fills a record the function hands it.
llvm::Function *declareInit(FrameFixture &F) {
  return llvm::Function::Create(
      llvm::FunctionType::get(F.B.getVoidTy(), {F.B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "init", F.Module);
}

TEST(LLVMCFrameMemory, AFrameAddressPassedToACallEscapes) {
  FrameFixture F;
  F.B.CreateCall(declareInit(F), {F.address(F.Base, -16)});
  F.B.CreateRet(F.B.CreateLoad(F.B.getInt32Ty(), F.address(F.Base, -8)));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_TRUE(escapes(State, {F.Frame, 56}));
  EXPECT_FALSE(escapesUnresolved(State, F.Frame));
}

TEST(LLVMCFrameMemory, ACallMayReadEveryWordOfItsRecord) {
  // The callee's record extends past any width this function shows.
  FrameFixture F;
  std::vector<llvm::StoreInst *> Stores;
  for (int64_t Word = 0; Word < 4; ++Word)
    Stores.push_back(F.B.CreateStore(F.B.getInt64(Word + 1),
                                     F.address(F.Base, -40 + 8 * Word)));
  F.B.CreateCall(declareInit(F), {F.address(F.Base, -40)});
  F.B.CreateRet(F.B.getInt32(0));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  for (const llvm::StoreInst *Store : Stores)
    EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
}

TEST(LLVMCFrameMemory, AnIndexedFrameAddressEscapesUnbounded) {
  FrameFixture F;
  auto *Index = F.B.CreateZExt(F.Fn->getArg(0), F.B.getInt64Ty());
  auto *Element = F.B.CreateAdd(F.Base, F.B.CreateShl(Index, 3));
  F.B.CreateCall(declareInit(F), {F.address(Element, -16)});
  F.B.CreateRet(F.B.getInt32(0));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_TRUE(escapesUnresolved(State, F.Frame));
}

TEST(LLVMCFrameMemory, AFrameValuePassedToACallIsNoEscape) {
  FrameFixture F;
  auto *Value = F.B.CreateLoad(F.B.getInt64Ty(), F.address(F.Base, -16));
  F.B.CreateCall(declareInit(F), {F.B.CreateIntToPtr(Value, F.B.getPtrTy())});
  F.B.CreateRet(F.B.getInt32(0));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_TRUE(State.FrameEscapes.empty());
}

TEST(LLVMCFrameMemory, DeadResultKeepsObservableMemoryOperation) {
  for (unsigned Kind = 0; Kind != 3; ++Kind) {
    SCOPED_TRACE(Kind);
    FrameFixture F;
    auto *External = new llvm::GlobalVariable(
        F.Module, F.B.getInt32Ty(), false, llvm::GlobalValue::ExternalLinkage,
        nullptr, "external");
    llvm::Instruction *Effect = nullptr;
    if (Kind < 2) {
      auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), External);
      if (Kind == 0)
        Load->setVolatile(true);
      else
        Load->setAtomic(llvm::AtomicOrdering::SequentiallyConsistent);
      Effect = Load;
    } else {
      Effect = F.B.CreateAtomicRMW(
          llvm::AtomicRMWInst::Add, External, F.B.getInt32(1),
          llvm::MaybeAlign(4), llvm::AtomicOrdering::SequentiallyConsistent);
    }
    auto *Dead = F.B.CreateAlloca(llvm::ArrayType::get(F.B.getInt8Ty(), 16));
    F.B.CreateStore(Effect, Dead);
    auto *Ptr = F.address(F.Base, 8);
    F.B.CreateStore(F.B.getInt32(17), Ptr);
    auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Ptr);
    F.B.CreateRet(Load);
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Effect), 0u);
    analyzeStoreForwarding(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Effect), 0u);
    EXPECT_EQ(State.ForwardedLoads.count(Load), 1u);
  }
}

TEST(LLVMCFrameMemory, DeadInvokeResultKeepsCallAndUnwind) {
  FrameFixture F;
  auto *Normal = llvm::BasicBlock::Create(F.Context, "normal", F.Fn);
  auto *Unwind = llvm::BasicBlock::Create(F.Context, "unwind", F.Fn);
  auto *Dead = F.B.CreateAlloca(llvm::ArrayType::get(F.B.getInt8Ty(), 16));
  auto *Ptr = F.address(F.Base, 8);
  F.B.CreateStore(F.B.getInt32(17), Ptr);
  auto Callee = F.Module.getOrInsertFunction("may_throw", F.B.getInt32Ty());
  auto Personality = F.Module.getOrInsertFunction(
      "personality", llvm::FunctionType::get(F.B.getInt32Ty(), true));
  F.Fn->setPersonalityFn(llvm::cast<llvm::Constant>(Personality.getCallee()));
  auto *Invoke = F.B.CreateInvoke(Callee, Normal, Unwind);
  F.B.SetInsertPoint(Normal);
  F.B.CreateStore(Invoke, Dead);
  auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Ptr);
  F.B.CreateRet(Load);
  F.B.SetInsertPoint(Unwind);
  auto *Pad = F.B.CreateLandingPad(
      llvm::StructType::get(F.B.getPtrTy(), F.B.getInt32Ty()), 0);
  Pad->setCleanup(true);
  auto *Resume = F.B.CreateResume(Pad);
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Invoke), 0u);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Invoke), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(Resume), 0u);
  EXPECT_EQ(State.ForwardedLoads.count(Load), 1u);
}

TEST(LLVMCFrameMemory, ObservableFrameStoreRemainsWithoutRead) {
  for (bool Atomic : {false, true}) {
    FrameFixture F;
    auto *Store = F.B.CreateStore(F.B.getInt32(17), F.address(F.Base, 8));
    if (Atomic)
      Store->setAtomic(llvm::AtomicOrdering::SequentiallyConsistent);
    else
      Store->setVolatile(true);
    F.B.CreateRet(F.B.getInt32(0));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    analyzeStoreForwarding(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
    EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
  }
}
TEST(LLVMCFrameMemory, AtomicFrameReadKeepsEarlierStore) {
  for (bool CompareExchange : {false, true}) {
    FrameFixture F;
    auto *Ptr = F.address(F.Base, 8);
    auto *Store = F.B.CreateStore(F.B.getInt32(17), Ptr);
    llvm::Instruction *Effect = nullptr;
    if (CompareExchange)
      Effect = F.B.CreateAtomicCmpXchg(
          Ptr, F.B.getInt32(17), F.B.getInt32(41), llvm::MaybeAlign(4),
          llvm::AtomicOrdering::SequentiallyConsistent,
          llvm::AtomicOrdering::SequentiallyConsistent);
    else
      Effect = F.B.CreateAtomicRMW(
          llvm::AtomicRMWInst::Add, Ptr, F.B.getInt32(1), llvm::MaybeAlign(4),
          llvm::AtomicOrdering::SequentiallyConsistent);
    F.B.CreateRet(F.B.getInt32(0));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    analyzeStoreForwarding(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
    EXPECT_EQ(State.DeadFrameStores.count(Effect), 0u);
    EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
  }
}
TEST(LLVMCFrameMemory, ExportedCarrierKeepsItsFrameAddressStore) {
  FrameFixture F;
  auto *Carrier = F.B.CreateAlloca(F.B.getPtrTy());
  auto *Store = F.B.CreateStore(F.B.getInt32(17), F.address(F.Base, 8));
  auto *Escape = F.B.CreateStore(F.Frame, Carrier);
  auto Consume =
      F.Module.getOrInsertFunction("consume", F.B.getVoidTy(), F.B.getPtrTy());
  F.B.CreateCall(Consume, {Carrier});
  auto *Dead = F.B.CreateAlloca(llvm::ArrayType::get(F.B.getInt8Ty(), 16));
  F.B.CreateStore(F.B.CreateLoad(F.B.getPtrTy(), Carrier), Dead);
  F.B.CreateRet(F.B.getInt32(0));
  LLVMCAnalysisState State;
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
  EXPECT_EQ(State.DeadFrameStores.count(Escape), 0u);
  EXPECT_EQ(State.DeadFrameAllocas.count(F.Frame), 0u);
}
TEST(LLVMCFrameMemory, ObservableCarrierReadKeepsItsValueProducer) {
  for (unsigned Kind = 0; Kind != 3; ++Kind) {
    SCOPED_TRACE(Kind);
    FrameFixture F;
    auto *Carrier = F.B.CreateAlloca(F.B.getInt32Ty());
    auto *Producer = F.B.CreateAdd(
        F.B.CreateZExt(F.Fn->getArg(0), F.B.getInt32Ty()), F.B.getInt32(1));
    auto *Store = F.B.CreateStore(Producer, Carrier);
    auto *Load = F.B.CreateLoad(F.B.getInt32Ty(), Carrier);
    if (Kind == 0)
      Load->setVolatile(true);
    else
      Load->setAtomic(Kind == 1 ? llvm::AtomicOrdering::Unordered
                                : llvm::AtomicOrdering::SequentiallyConsistent);
    auto *DeadStore = F.B.CreateStore(Load, F.address(F.Base, 8));
    F.B.CreateRet(F.B.getInt32(0));
    LLVMCAnalysisState State;
    analyzeDeadFrameStores(State, *F.Fn);
    EXPECT_EQ(State.DeadFrameStores.count(DeadStore), 1u);
    EXPECT_EQ(
        State.DeadFrameStores.count(llvm::cast<llvm::Instruction>(Producer)),
        0u);
    EXPECT_EQ(State.DeadFrameStores.count(Store), 0u);
    EXPECT_EQ(State.DeadFrameStores.count(Load), 0u);
    analyzeStoreForwarding(State, *F.Fn);
    EXPECT_EQ(
        State.DeadFrameStores.count(llvm::cast<llvm::Instruction>(Producer)),
        0u);
  }
}
TEST(LLVMCFrameMemory, ForwardedExpressionKeepsItsMaterializedInputsLive) {
  FrameFixture F;
  auto *Input = F.B.CreateZExt(F.Fn->getArg(0), F.B.getInt32Ty());
  auto *Materialized = F.B.CreateAdd(Input, F.B.getInt32(17));
  auto *InlineRoot = F.B.CreateOr(Materialized, F.B.getInt32(64));
  const auto Slot = F.address(F.Base, -8);
  const auto Store = F.B.CreateStore(InlineRoot, Slot);
  const auto Reload = F.B.CreateLoad(F.B.getInt32Ty(), Slot);
  F.B.CreateRet(Reload);
  LLVMCAnalysisState State;
  State.Inlinable.insert(llvm::cast<llvm::Instruction>(InlineRoot));
  analyzeDeadFrameStores(State, *F.Fn);
  analyzeStoreForwarding(State, *F.Fn);
  ASSERT_TRUE(State.ForwardedLoads.contains(Reload));
  ASSERT_EQ(State.ForwardedLoads.at(Reload), InlineRoot);
  EXPECT_TRUE(State.DeadFrameStores.count(Store));
  EXPECT_TRUE(State.DeadFrameStores.count(Reload));
  EXPECT_FALSE(
      State.DeadFrameStores.count(llvm::cast<llvm::Instruction>(Materialized)));
}
} // namespace
