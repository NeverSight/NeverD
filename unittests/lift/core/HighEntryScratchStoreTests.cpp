//===- HighEntryScratchStoreTests.cpp - Entry scratch stores read back ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A private frame store of a scratch register's value at entry (an alignment
// `push rax`) goes only when no path lets anything observe a byte of it
// before the function overwrites that byte.
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/lift/X86/X86Regs.h"

namespace neverd {
void elimUndefinedEntryScratchStores(HighFunc &Function, Arch Architecture,
                                     BinaryFormat Format);
} // namespace neverd
using namespace neverd;

namespace {

struct Frame {
  Arch A;
  uint16_t Word;
  explicit Frame(Arch A) : A(A), Word(getTargetRegInfo(A).PointerSize) {}

  ExprPtr reg(uint64_t Offset, int Id, int Version = 0) const {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = A;
    V.Id = Id;
    V.SSAVer = Version;
    V.RegOff = Offset;
    V.Size = Word;
    return HighExpr::makeVar(V, NdType::makeInt(Word, false));
  }
  ExprPtr sp() const { return reg(getTargetRegInfo(A).StackPointer, 1); }
  ExprPtr rax() const { return reg(x86reg::RAX, 2); }
  ExprPtr temp(int Id, uint16_t Size) const {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = A;
    V.Id = Id;
    V.Size = Size;
    return HighExpr::makeVar(V, NdType::makeInt(Size, false));
  }
  ExprPtr slot(int64_t Below) const {
    auto Address = HighExpr::makeBinop(NdOp::INT_SUB, sp(),
                                       HighExpr::makeConst(Below, Word));
    Address->Type = NdType::makeInt(Word, false);
    return Address;
  }
  HighStmt store(ExprPtr Address, ExprPtr Value) const {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.StoreAddr = std::move(Address);
    S.StoreVal = std::move(Value);
    return S;
  }
  ExprPtr load(ExprPtr Address, uint16_t Size) const {
    return HighExpr::makeLoad(std::move(Address), NdType::makeInt(Size, false));
  }
  HighStmt assign(ExprPtr Dst, ExprPtr Value) const {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Dst = std::move(Dst);
    S.Val = std::move(Value);
    return S;
  }
  HighStmt call(std::vector<ExprPtr> Arguments = {}) const {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr = HighExpr::makeCall("g", 0x2000, std::move(Arguments));
    return S;
  }
  HighStmt returning(ExprPtr Value) const {
    HighStmt S;
    S.Kind = StmtKind::Return;
    S.RetVal = std::move(Value);
    return S;
  }
  HighFunc function(std::vector<HighStmt> Body) const {
    HighFunc F;
    F.Name = "f";
    F.FrameSize = 16;
    F.Body = std::move(Body);
    return F;
  }
};

bool removed(const HighFunc &F, size_t Index = 0) {
  return F.Body[Index].Kind == StmtKind::Block;
}

// SysV keeps the three unnamed integer registers in their ABI homes even
// when the only named parameters of the forwarder occupy RDI, RSI and RDX.
HighFunc variadicFrame(const Frame &X) {
  HighFunc F;
  F.FrameSize = 256;
  F.IsVariadic = true;
  F.VaListDisplacement = -224;
  F.VaRegisterSaveArea = -192;
  F.VaNamedIntegerRegisters = 3;
  for (uint64_t Reg : {x86reg::RDI, x86reg::RSI, x86reg::RDX})
    F.Params.push_back({"", NdType::makeInt(8, false), Reg});
  F.Body.push_back(X.store(X.slot(168), X.reg(x86reg::RCX, 3)));
  F.Body.push_back(X.store(X.slot(160), X.reg(x86reg::R8, 4)));
  F.Body.push_back(X.store(X.slot(152), X.reg(x86reg::R9, 5)));
  F.Body.push_back(X.store(X.slot(224), HighExpr::makeConst(0x3000000018, 8)));
  F.Body.push_back(
      X.store(X.slot(216), HighExpr::makeBinop(NdOp::INT_ADD, X.sp(),
                                               HighExpr::makeConst(8, 8))));
  F.Body.back().StoreVal->Type = NdType::makeInt(8, false);
  F.Body.push_back(X.store(X.slot(208), X.slot(192)));
  F.Body.push_back(X.call({X.slot(224)}));
  F.Body.back().CallExpr->CallSiteAddr = 0x1010;
  F.VaListCalls[0x1010] = true;
  return F;
}

TEST(HighEntryScratchStores, AnUnnamedWordIsSavedOnlyInItsOwnPlainSlot) {
  const Frame X(Arch::X64);
  HighFunc F = variadicFrame(X);
  F.VaListDisplacement.reset();
  F.Params.push_back({"", NdType::makeInt(8, false), x86reg::RCX});
  auto &S = F.Body.front();
  S.StoreVal->Var.Kind = MedVar::Param;
  auto Save = [&] { return variadicIntegerRegisterSave(F, X.A, 3); };
  EXPECT_EQ(Save(), &S);
  recognizeVaStartForwarder(F, X.A);
  EXPECT_FALSE(F.VaStart);
  F.VaNamedIntegerRegisters = 4;
  EXPECT_EQ(Save(), nullptr);
  F.VaNamedIntegerRegisters = 3;
  S.ObservedStore = true;
  EXPECT_EQ(Save(), nullptr);
  S.ObservedStore = false;
  S.StoreAddr = X.slot(160);
  EXPECT_EQ(Save(), nullptr);
  S.StoreAddr = X.slot(168);
  F.Params[3].RegOff = x86reg::R8;
  EXPECT_EQ(Save(), nullptr);
  F.Params[3].RegOff = x86reg::RCX;
  F.VaRegisterSaveArea.reset();
  EXPECT_EQ(Save(), nullptr);
}

TEST(HighEntryScratchStores, VariadicForwarderSavesIncomingRegisters) {
  const Frame X(Arch::X64);
  HighFunc F = variadicFrame(X);
  recognizeVaStartForwarder(F, X.A);
  ASSERT_TRUE(F.VaStart);
  EXPECT_EQ(F.VaStart->NamedParams, 3u);
  EXPECT_EQ(F.VaStart->Passes.count({0x1010, 0}), 1u);
}

TEST(HighEntryScratchStores, VariadicOffsetsMayBeInitializedSeparately) {
  const Frame X(Arch::X64);
  HighFunc F = variadicFrame(X);
  F.Body[3].StoreVal = HighExpr::makeConst(24, 4);
  F.Body.insert(F.Body.begin() + 4,
                X.store(X.slot(220), HighExpr::makeConst(48, 4)));
  recognizeVaStartForwarder(F, X.A);
  ASSERT_TRUE(F.VaStart);
  EXPECT_EQ(F.VaStart->NamedParams, 3u);
}

TEST(HighEntryScratchStores, OtherWritesToTheListAreNotVaStart) {
  const Frame X(Arch::X64);
  const auto Reject = [&](HighStmt Write) {
    HighFunc F = variadicFrame(X);
    F.Body.insert(F.Body.end() - 1, std::move(Write));
    recognizeVaStartForwarder(F, X.A);
    EXPECT_FALSE(F.VaStart);
  };
  Reject(X.store(X.slot(224), X.slot(16)));
  Reject(X.store(X.slot(224), HighExpr::makeConst(0x3000000010, 8)));
  Reject(X.store(X.slot(224), HighExpr::makeConst(24, 1)));
  Reject(X.store(X.slot(220), HighExpr::makeConst(64, 4)));
  Reject(X.store(X.slot(216), X.slot(16)));
  Reject(X.store(X.slot(208), X.slot(184)));
  Reject(X.store(X.slot(228), HighExpr::makeConst(0, 8)));
  Reject(X.assign(X.temp(42, 8), X.load(X.slot(228), 8)));
  Reject(X.assign(X.temp(43, 8), X.load(X.slot(4), 8)));
  HighStmt Observed = X.store(X.slot(208), X.slot(192));
  Observed.ObservedStore = true;
  Reject(Observed);
  HighStmt Ordered = X.store(X.slot(224), HighExpr::makeConst(24, 4));
  Ordered.MemoryOrdering = NdMemoryOrdering::Release;
  Reject(Ordered);
  HighStmt Memory = X.assign(X.load(X.slot(208), 8), X.slot(192));
  Memory.Dst->MemoryOrdering = NdMemoryOrdering::Release;
  Reject(Memory);
}

// A separate output record starts with a pointer to a local byte buffer.
// The helper gets the record and the va_list together. The forwarder
// itself reads the buffer directly, without following the stored pointer.
HighFunc bufferedForwarder(const Frame &X) {
  HighFunc F = variadicFrame(X);
  F.Body.back().CallExpr->Operands.push_back(X.slot(256));
  F.Body.insert(F.Body.begin(), X.store(X.slot(256), X.slot(16)));
  F.Body.push_back(X.returning(X.load(X.slot(16), 1)));
  return F;
}

TEST(HighEntryScratchStores, ForwarderPassesASeparateLocalOutputBuffer) {
  const Frame X(Arch::X64);
  HighFunc F = bufferedForwarder(X);
  recognizeVaStartForwarder(F, X.A);
  ASSERT_TRUE(F.VaStart);
  EXPECT_EQ(F.VaStart->Passes.size(), 1u);
  EXPECT_EQ(F.VaStart->Passes.count({0x1010, 0}), 1u);
  EXPECT_TRUE(F.VaStart->Junk.empty());
}

TEST(HighEntryScratchStores, AtomicUpdatesKeepTheirOwnFrameWord) {
  const Frame X(Arch::X64);
  for (NdOp Opcode :
       {NdOp::ATOMIC_ADD, NdOp::ATOMIC_XCHG, NdOp::ATOMIC_CMPXCHG}) {
    SCOPED_TRACE(ndOpName(Opcode));
    const auto Update = [&](ExprPtr Address) {
      auto E = HighExpr::makeBinop(Opcode, std::move(Address),
                                   HighExpr::makeConst(0, 4));
      if (Opcode == NdOp::ATOMIC_CMPXCHG)
        E->Operands.push_back(HighExpr::makeConst(1, 4));
      E->Type = NdType::makeInt(4, false);
      E->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      return E;
    };
    const auto Check = [&](ExprPtr E, bool Safe) {
      HighFunc F = bufferedForwarder(X);
      F.Body.push_back(X.assign(X.temp(9, 4), E));
      recognizeVaStartForwarder(F, X.A);
      EXPECT_EQ(bool(F.VaStart), Safe);
      EXPECT_EQ(F.Body.back().Val, E);
      EXPECT_EQ(E->MemoryOrdering, NdMemoryOrdering::SequentiallyConsistent);
    };
    // The old contents are the result, not the address of the word.
    Check(Update(X.slot(228)), true);
    Check(Update(X.slot(227)), false); // crosses into the list
    Check(Update(X.slot(195)), false); // crosses into the register saves
    Check(Update(X.slot(2)), false);   // crosses the return address
    Check(Update(X.slot(249)), false); // touches the stored buffer pointer
    Check(Update(HighExpr::makeBinop(NdOp::INT_ADD, X.slot(232), X.temp(8, 8))),
          false);
    auto WrongWidth = Update(X.slot(228));
    WrongWidth->Operands.back() = HighExpr::makeConst(0, 8);
    Check(WrongWidth, false);
    auto ExchangeAddress = Update(X.slot(232));
    ExchangeAddress->Operands.back() = X.slot(224);
    Check(ExchangeAddress, false);
    auto Segmented = Update(X.slot(232));
    Segmented->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    Check(Segmented, false);
  }
}

TEST(HighEntryScratchStores, StoredFramePointersMustStaySeparateFromVaStart) {
  const Frame X(Arch::X64);
  const auto Reject = [&](auto Change) {
    HighFunc F = bufferedForwarder(X);
    Change(F);
    recognizeVaStartForwarder(F, X.A);
    EXPECT_FALSE(F.VaStart);
  };
  Reject([&](HighFunc &F) { F.Body[0].StoreVal = X.slot(224); });
  Reject([&](HighFunc &F) { F.Body[0].StoreVal = X.slot(17); });
  Reject([&](HighFunc &F) { F.Body[0].StoreVal = X.slot(0); });
  Reject([&](HighFunc &F) { F.Body[0].StoreAddr = X.slot(257); });
  Reject([&](HighFunc &F) { F.Body[0].StoreAddr = X.rax(); });
  Reject([&](HighFunc &F) {
    F.Body[0].StoreAddr = X.slot(228);
    F.Body[F.Body.size() - 2].CallExpr->Operands.back() = X.slot(228);
  });
  Reject([&](HighFunc &F) {
    F.Body.back().RetVal = X.load(X.load(X.slot(256), 8), 1);
  });
  Reject([&](HighFunc &F) { F.Body.back().RetVal = X.load(X.slot(249), 1); });
  Reject([&](HighFunc &F) {
    F.Body.push_back(X.store(X.slot(250), HighExpr::makeConst(0, 1)));
  });
  Reject([&](HighFunc &F) { F.Body.push_back(X.call({X.slot(256)})); });
  Reject([&](HighFunc &F) {
    F.Body[F.Body.size() - 2].CallExpr->Operands.back() = X.slot(248);
  });
}

TEST(HighEntryScratchStores, VariadicSavesRequireAnUnchangedIncomingWord) {
  const Frame X(Arch::X64);
  const auto Reject = [&](auto Change) {
    HighFunc F = variadicFrame(X);
    Change(F);
    recognizeVaStartForwarder(F, X.A);
    EXPECT_FALSE(F.VaStart);
  };
  Reject([&](HighFunc &F) { F.Body[0].StoreAddr = X.slot(167); });
  Reject([&](HighFunc &F) { F.Body[0].StoreVal = X.reg(x86reg::R8, 4); });
  Reject([&](HighFunc &F) {
    F.Body[0] = X.store(X.slot(176), X.reg(x86reg::RDX, 6));
  });
  Reject([](HighFunc &F) { F.Body[0].StoreVal->Var.SSAVer = 1; });
  Reject([](HighFunc &F) { F.Body[0].StoreVal->Var.RenameTag = 7; });
  Reject([](HighFunc &F) { F.Body[0].StoreVal->Var.Size = 4; });
  Reject([](HighFunc &F) { F.Body[0].StoreVal->Type = NdType::makeInt(4); });
  Reject([](HighFunc &F) { F.Body[0].ObservedStore = true; });
  Reject([&](HighFunc &F) {
    F.Body.insert(F.Body.begin(), X.assign(X.reg(x86reg::RCX, 3), X.rax()));
  });
  Reject([&](HighFunc &F) {
    F.Body.push_back(X.returning(X.reg(x86reg::RCX, 3)));
  });
}

// x64fpc_chain, x64o68_fptern: `push rax`, an intrinsic, then the slot is
// overwritten, a call runs and the slot is read.  RAX has no value at a
// System V entry and no read can see the pushed bytes.
TEST(HighEntryScratchStores, AnOverwrittenAlignmentPushIsNotReadBack) {
  const Frame X(Arch::X64);
  auto Mxcsr = HighExpr::makeCall("neverd_x86_read_mxcsr", 0, {});
  Mxcsr->IntrinsicId = Intrinsic::X86ReadMXCSR;
  Mxcsr->Type = NdType::makeInt(4, false);
  HighFunc F =
      X.function({X.store(X.slot(8), X.rax()), X.assign(X.temp(4, 4), Mxcsr),
                  X.store(X.slot(8), X.temp(5, 8)), X.call(),
                  X.returning(X.load(X.slot(8), 8))});
  elimUndefinedEntryScratchStores(F, Arch::X64, BinaryFormat::ELF);
  EXPECT_TRUE(removed(F));
  EXPECT_EQ(F.Body[2].Kind, StmtKind::Store);
}

// x64o210_dualchase, x64o69_f32acc: only the upper half of the slot is
// rewritten and read; the lower half stays pending across calls and is never
// read.  A read of all eight bytes would still see four pushed ones.
TEST(HighEntryScratchStores, OnlyBytesStillPendingAreReadBack) {
  const Frame X(Arch::X64);
  for (const uint16_t ReadBytes : {4, 8}) {
    SCOPED_TRACE(ReadBytes);
    HighFunc F = X.function(
        {X.store(X.slot(8), X.rax()), X.store(X.slot(4), X.temp(5, 4)),
         X.call(),
         X.returning(X.load(X.slot(ReadBytes == 4 ? 4 : 8), ReadBytes))});
    elimUndefinedEntryScratchStores(F, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(removed(F), ReadBytes == 4);
  }
}

// A path that reaches the read without the overwrite keeps the store, and so
// does a loop whose read comes before its overwrite.
TEST(HighEntryScratchStores, AReadOnAnyPathBeforeTheOverwriteKeepsThePush) {
  const Frame X(Arch::X64);
  HighStmt Guarded;
  Guarded.Kind = StmtKind::If;
  Guarded.Cond = X.temp(6, 1);
  Guarded.Body = {X.store(X.slot(8), X.temp(5, 8))};
  HighFunc Branch = X.function({X.store(X.slot(8), X.rax()), Guarded,
                                X.returning(X.load(X.slot(8), 8))});
  elimUndefinedEntryScratchStores(Branch, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(removed(Branch));

  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = X.temp(6, 1);
  Loop.Body = {X.assign(X.temp(7, 8), X.load(X.slot(8), 8)),
               X.store(X.slot(8), X.temp(5, 8))};
  HighFunc Cycle = X.function({X.store(X.slot(8), X.rax()), Loop,
                               X.returning(HighExpr::makeConst(0, 8))});
  elimUndefinedEntryScratchStores(Cycle, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(removed(Cycle));
}

// `push rax; push r12; call g; pop rdx; pop rax`: the pops step a pointer the
// function computes only after the call, and the second reads RAX's word back.
TEST(HighEntryScratchStores, APopAfterACallReadsThePushBack) {
  const Frame X(Arch::X64);
  for (const bool Second : {false, true}) {
    SCOPED_TRACE(Second);
    const auto Next = HighExpr::makeBinop(NdOp::INT_ADD, X.temp(7, 8),
                                          HighExpr::makeConst(8, 8));
    Next->Type = NdType::makeInt(8, false);
    HighFunc F = X.function(
        {X.store(X.slot(8), X.rax()), X.store(X.slot(16), X.temp(5, 8)),
         X.call(), X.assign(X.temp(7, 8), X.slot(16)),
         X.assign(X.temp(8, 8), Next),
         X.returning(X.load(X.temp(Second ? 8 : 7, 8), 8))});
    elimUndefinedEntryScratchStores(F, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(removed(F), !Second);
  }
}

// x64o69_f32rec: `if (!n) return; push rax; [rsp+4] = x; call g; y = [rsp+4]`
// computes the pushed word's address past a branch. The spill overwrites the
// upper half only where that computation ran before it.
TEST(HighEntryScratchStores, AnOverwriteThroughAnAddressAssignedByThenCounts) {
  const Frame X(Arch::X64);
  for (const bool Always : {false, true}) {
    SCOPED_TRACE(Always);
    HighStmt Leaves;
    Leaves.Kind = StmtKind::If;
    Leaves.Cond = X.temp(3, 1);
    Leaves.Body = {X.returning(X.temp(4, 4))};
    HighStmt Computes = X.assign(X.temp(7, 8), X.slot(8));
    if (!Always) {
      HighStmt Sometimes;
      Sometimes.Kind = StmtKind::If;
      Sometimes.Cond = X.temp(6, 1);
      Sometimes.Body = {std::move(Computes)};
      Computes = std::move(Sometimes);
    }
    const auto Upper = [&] {
      auto Address = HighExpr::makeBinop(NdOp::INT_ADD, X.temp(7, 8),
                                         HighExpr::makeConst(4, 8));
      Address->Type = NdType::makeInt(8, false);
      return Address;
    };
    HighFunc F =
        X.function({std::move(Leaves), std::move(Computes),
                    X.store(X.slot(8), X.rax()), X.store(Upper(), X.temp(5, 4)),
                    X.call(), X.returning(X.load(Upper(), 4))});
    elimUndefinedEntryScratchStores(F, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(removed(F, 2), Always);
  }
}

// A load at a run-time index into the frame may read the word; one through a
// pointer from elsewhere does not.
TEST(HighEntryScratchStores, ALoadAtAnUnknownFrameOffsetMayReadThePush) {
  const Frame X(Arch::X64);
  for (const bool InFrame : {false, true}) {
    SCOPED_TRACE(InFrame);
    const auto Address = HighExpr::makeBinop(
        NdOp::INT_ADD, InFrame ? X.slot(16) : X.temp(9, 8), X.temp(6, 8));
    Address->Type = NdType::makeInt(8, false);
    HighFunc F = X.function({X.store(X.slot(8), X.rax()), X.call(),
                             X.returning(X.load(Address, 8))});
    elimUndefinedEntryScratchStores(F, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(removed(F), !InFrame);
  }
}

// A call or fault can reach the landing pad before the later call.
TEST(HighEntryScratchStores, ALandingPadSeesThePushAtTheFirstPossibleFault) {
  const Frame X(Arch::X64);
  for (const auto Op : {NdOp::CALL, NdOp::LOAD, NdOp::INT_DIV, NdOp::INT_ADD})
    for (const bool OverwrittenFirst : {true, false}) {
      SCOPED_TRACE(ndOpName(Op));
      SCOPED_TRACE(OverwrittenFirst);
      const HighStmt Overwrite = X.store(X.slot(8), X.temp(5, 8));
      HighStmt Step = X.call();
      if (Op == NdOp::LOAD)
        Step = X.assign(X.temp(8, 8), X.load(X.temp(6, 8), 8));
      else if (Op != NdOp::CALL)
        Step = X.assign(
            X.temp(8, 8),
            HighExpr::makeBinop(Op, HighExpr::makeConst(77, 8), X.temp(6, 8)));
      std::vector<HighStmt> Body{X.store(X.slot(8), X.rax()), Step, Overwrite,
                                 X.call(),
                                 X.returning(HighExpr::makeConst(0, 8))};
      if (OverwrittenFirst)
        std::swap(Body[1], Body[2]);
      for (size_t I = 1; I <= 3; ++I)
        Body[I].Addr = 0x1010 + I;
      Body.push_back(X.assign(X.temp(7, 8), X.load(X.slot(8), 8)));
      Body.back().Addr = 0x1040;
      Body.push_back(X.returning(X.temp(7, 8)));
      HighFunc F = X.function(std::move(Body));
      auto &EH = F.ExceptionMetadata.emplace();
      EH.Personality = ExceptionPersonality::GxxPersonalityV0;
      EH.Itanium.emplace();
      EH.Itanium->IsCallSiteAddressForm = true;
      ItaniumCallSite Site;
      Site.GuardedRange = {0x1010, 0x1015};
      Site.LandingPadVA = 0x1040;
      EH.Itanium->CallSites.push_back(Site);
      elimUndefinedEntryScratchStores(F, Arch::X64, BinaryFormat::ELF);
      EXPECT_EQ(removed(F), OverwrittenFirst || Op == NdOp::INT_ADD);
    }
}

// A function that stores both R10 and R11 as it was entered with them was not
// called: it keeps the registers of the code it interrupted, RAX among them,
// for whom its call may show them to.
TEST(HighEntryScratchStores, AnInterruptedRoutinesSavesStay) {
  const Frame X(Arch::X64);
  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF})
    for (const bool Both : {true, false}) {
      SCOPED_TRACE(Both);
      HighFunc F =
          X.function({X.store(X.slot(8), X.rax()),
                      X.store(X.slot(16), X.reg(x86reg::R10, 10)),
                      X.store(X.slot(24), Both ? X.reg(x86reg::R11, 11)
                                               : HighExpr::makeConst(0, 8)),
                      X.call(), X.returning(HighExpr::makeConst(0, 8))});
      F.FrameSize = 32;
      elimUndefinedEntryScratchStores(F, Arch::X64, Format);
      EXPECT_EQ(removed(F, 0), !Both);
      EXPECT_EQ(removed(F, 1), !Both);
      EXPECT_FALSE(removed(F, 2));
    }
}

// i386 gives EAX no convention this pass may rely on (a regparm caller sets
// it), so the store goes only by a proof that holds for any value: no call
// before the overwrite (it may read an outgoing stack slot, or be setjmp),
// no frame address handed on or stored, no load the proof cannot place.
TEST(HighEntryScratchStores, AnyOtherScratchRegisterNeedsACallFreeOverwrite) {
  const Frame X(Arch::X86);
  enum { Overwritten, CallFirst, AddressStored, AddressPassed, IndexedLoad };
  for (const int Mode :
       {Overwritten, CallFirst, AddressStored, AddressPassed, IndexedLoad}) {
    SCOPED_TRACE(Mode);
    std::vector<HighStmt> Body{X.store(X.slot(4), X.rax())};
    if (Mode == CallFirst)
      Body.push_back(X.call());
    if (Mode == AddressStored)
      Body.push_back(X.store(HighExpr::makeConst(0x4000, 4), X.slot(4)));
    if (Mode == AddressPassed)
      Body.push_back(X.call({X.slot(4)}));
    if (Mode == IndexedLoad) {
      auto Indexed =
          HighExpr::makeBinop(NdOp::INT_ADD, X.slot(4), X.temp(8, 4));
      Indexed->Type = NdType::makeInt(4, false);
      Body.push_back(X.assign(X.temp(9, 4), X.load(Indexed, 4)));
    }
    Body.push_back(X.store(X.slot(4), X.temp(5, 4)));
    // A later call no longer matters: the pushed bytes are gone.
    Body.push_back(X.call());
    Body.push_back(X.returning(X.load(X.slot(4), 4)));
    HighFunc F = X.function(std::move(Body));
    elimUndefinedEntryScratchStores(F, Arch::X86, BinaryFormat::ELF);
    EXPECT_EQ(removed(F), Mode == Overwritten);
  }
}

} // namespace
