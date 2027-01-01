//===- ResolverGraphCacheTests.cpp - Frozen proof graph reuse -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

using namespace neverd;

namespace neverd::detail {

// Exercise the production graph/value query, including its resource account.
// The access shim changes graph facts directly so equal-size mutations cannot
// accidentally pass a test that only adds/removes instructions.
struct ResolverGraphCacheTestAccess {
  using Query = CFGBuilder::JumpTableValueQuery;
  using Relation = CFGBuilder::JumpTableValueRelation;
  using Occurrence = CFGBuilder::JumpTableValueOccurrence;
  using Scope = CFGBuilder::ResolverQueryScope;

  struct Answer {
    std::vector<bool> Values;
    std::vector<bool> QueryComplete;
    std::vector<uint64_t> Masks;
    std::vector<std::optional<va_t>> Addresses;
    bool Complete = false;
    size_t Remaining = 0;
    bool operator==(const Answer &) const = default;
  };

  /// These queries' feasible sets lie below 64, so each is kept as one word.
  static std::vector<uint64_t>
  lowWords(const std::vector<CFGBuilder::JumpTableFeasibleSet> &Sets) {
    std::vector<uint64_t> Words;
    for (const auto &Set : Sets) {
      EXPECT_LE(Set.bitWidth(), 64u);
      uint64_t Word = 0;
      for (unsigned Value = 0; Value < 64; ++Value)
        if (Set.test(Value))
          Word |= uint64_t{1} << Value;
      Words.push_back(Word);
    }
    return Words;
  }

  enum class LoadCase {
    Single,
    Reload,
    StoreBarrier,
    CallBarrier,
    Ordered,
    Width
  };

  static Query seedDemandedLoadAddress(CFGBuilder &B, const BinaryImage &Image,
                                       LoadCase Kind, uint16_t LoadSize = 1) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100};
    auto &R = B.Insns[0x100];
    R.Addr = 0x100;
    R.Size = 1;
    auto Emit = [&](NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      LowOp Op;
      Op.Addr = R.Addr;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
      return R.Ops.back();
    };
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    NdVar Address = NdVar::reg(0, Width);
    // The address is deliberately deep and non-affine. A load occurrence
    // remains one value even when its unrelated address exceeds proof depth.
    for (unsigned I = 0; I < 64; ++I) {
      const auto Next = NdVar::tmp(0x8000 + I * 16, Width);
      Emit(NdOp::INT_XOR, Next, {Address, NdVar::scalar(I + 1, Width)});
      Address = Next;
    }
    const auto First =
        NdVar::tmp(0x9000, Kind == LoadCase::Width ? LoadSize + 1 : LoadSize);
    const int FirstSeq = Emit(NdOp::LOAD, First, {Address}).Seq;
    NdVar Candidate = First;
    if (Kind != LoadCase::Single) {
      if (Kind == LoadCase::StoreBarrier)
        Emit(NdOp::STORE, {}, {Address, NdVar::scalar(7, LoadSize)});
      if (Kind == LoadCase::CallBarrier)
        Emit(NdOp::CALL, {}, {NdVar::address(0x400, Width)});
      Candidate = NdVar::tmp(0x9100, LoadSize);
      auto &Load = Emit(NdOp::LOAD, Candidate, {Address});
      if (Kind == LoadCase::Ordered)
        Load.MemoryOrdering = NdMemoryOrdering::Acquire;
    }
    auto &End = B.Insns[0x101];
    End.Addr = 0x101;
    End.Size = 1;
    End.IsRet = true;
    LowOp Ret;
    Ret.Opcode = NdOp::RETURN;
    Ret.Addr = End.Addr;
    Ret.addInput(Candidate);
    End.Ops.push_back(Ret);
    Query Q;
    Q.Candidate = Candidate;
    Q.UseAddr = End.Addr;
    Q.UseSeq = 0;
    Q.Alternatives = {{First, R.Addr, FirstSeq, true}};
    Q.AllowZeroExtension = true;
    return Q;
  }

  enum class ReloadGuardCase {
    Unchanged,
    DirectEquality,
    Register,
    TwoGuards,
    OtherAddress,
    Store,
    Call,
    Atomic,
    OrderedRead,
    OrderedReload,
    Width,
    IndependentRoot,
    Bypass,
    PointerChange,
    Intrinsic,
    Opposite,
    Signed
  };

  static Query seedGuardedReload(CFGBuilder &B, const BinaryImage &Image,
                                 ReloadGuardCase Kind) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x110, 0x120, 0x200};
    if (Kind == ReloadGuardCase::IndependentRoot)
      B.PersistentCFGRoots.insert(0x120);
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    const NdVar Address = NdVar::reg(8, Width);
    const NdVar First = NdVar::tmp(0x8000, 4);
    const NdVar Difference = NdVar::tmp(0x8010, 4);
    const NdVar Condition = NdVar::tmp(0x8020, 1);
    const NdVar Inverted = NdVar::tmp(0x8030, 1);
    const NdVar Candidate =
        NdVar::reg(0, Kind == ReloadGuardCase::Width ? 2 : 4);
    auto Emit = [&](va_t Address, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 0x10;
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
      return R.Ops.back();
    };
    auto Branch = [&](va_t Address, va_t Target,
                      std::optional<NdVar> Condition = std::nullopt) {
      if (Condition)
        Emit(Address, NdOp::COND_BR, {},
             {NdVar::cst(Target, Width), *Condition});
      else
        Emit(Address, NdOp::BRANCH, {}, {NdVar::cst(Target, Width)});
      auto &R = B.Insns.at(Address);
      R.IsBranch = true;
      R.IsCond = Condition.has_value();
      R.BranchTarget = Target;
    };
    auto &FirstLoad = Emit(0x100, NdOp::LOAD, First, {Address});
    if (Kind == ReloadGuardCase::OrderedRead)
      FirstLoad.MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Kind == ReloadGuardCase::TwoGuards || Kind == ReloadGuardCase::Signed) {
      Emit(0x100,
           Kind == ReloadGuardCase::Signed ? NdOp::INT_SLESS : NdOp::INT_LESS,
           Condition, {First, NdVar::scalar(7, 4)});
      Emit(0x100, NdOp::BOOL_NOT, Inverted, {Condition});
      Branch(0x100, 0x200, Inverted);
    } else {
      if (Kind != ReloadGuardCase::DirectEquality)
        Emit(0x100, NdOp::INT_SUB, Difference, {First, NdVar::scalar(6, 4)});
      Emit(0x100,
           Kind == ReloadGuardCase::Opposite ? NdOp::INT_EQUAL
                                             : NdOp::INT_NOTEQUAL,
           Condition,
           {Kind == ReloadGuardCase::DirectEquality ? First : Difference,
            NdVar::scalar(Kind == ReloadGuardCase::DirectEquality ? 6 : 0, 4)});
      Branch(0x100, 0x200, Condition);
    }
    if (Kind == ReloadGuardCase::Store)
      Emit(0x110, NdOp::STORE, {}, {Address, NdVar::reg(16, 4)});
    if (Kind == ReloadGuardCase::Call)
      Emit(0x110, NdOp::CALL, {}, {NdVar::address(0x400, Width)});
    if (Kind == ReloadGuardCase::Atomic)
      Emit(0x110, NdOp::ATOMIC_XCHG, NdVar::tmp(0x8040, 4),
           {Address, NdVar::reg(16, 4)});
    if (Kind == ReloadGuardCase::PointerChange)
      Emit(0x110, NdOp::COPY, Address, {NdVar::reg(16, Width)});
    if (Kind == ReloadGuardCase::Intrinsic)
      Emit(0x110, NdOp::INTRINSIC, {}, {Address});
    if (Kind == ReloadGuardCase::TwoGuards) {
      const NdVar Lower = NdVar::tmp(0x8050, 1);
      Emit(0x110, NdOp::INT_LESS, Lower, {First, NdVar::scalar(3, 4)});
      Branch(0x110, 0x200, Lower);
    } else {
      Branch(0x110, 0x120);
    }
    NdVar ReloadAddress = Address;
    if (Kind == ReloadGuardCase::OtherAddress) {
      ReloadAddress = NdVar::tmp(0x8060, Width);
      Emit(0x120, NdOp::INT_ADD, ReloadAddress,
           {Address, NdVar::scalar(4, Width)});
    }
    auto &Reload = Emit(
        0x120, Kind == ReloadGuardCase::Register ? NdOp::COPY : NdOp::LOAD,
        Candidate, {Kind == ReloadGuardCase::Register ? First : ReloadAddress});
    if (Kind == ReloadGuardCase::OrderedReload)
      Reload.MemoryOrdering = NdMemoryOrdering::Acquire;
    Emit(0x130, NdOp::RETURN, {}, {Candidate});
    B.Insns.at(0x130).IsRet = true;
    if (Kind == ReloadGuardCase::Bypass)
      Branch(0x200, 0x120);
    else {
      Emit(0x200, NdOp::RETURN, {}, {NdVar::scalar(99, 4)});
      B.Insns.at(0x200).IsRet = true;
    }
    Query Q;
    Q.Candidate = Candidate;
    Q.UseAddr = 0x130;
    Q.UseSeq = 0;
    Q.Relation = Relation::UnsignedFeasibleSet;
    Q.UnsignedUpperBound = 8;
    return Q;
  }

  static Query seedGuardedFrameReload(CFGBuilder &B, const BinaryImage &Image,
                                      ReloadGuardCase Kind) {
    const auto Q = seedGuardedReload(B, Image, Kind);
    B.CurrentFuncEntry = 0xf0;
    B.PersistentCFGRoots.erase(0x100);
    B.PersistentCFGRoots.insert(0xf0);
    B.BlockStarts.insert(0xf0);
    auto &R = B.Insns[0xf0];
    R.Addr = 0xf0;
    R.Size = 0x10;
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    const auto Address = NdVar::reg(8, Width);
    LowOp Frame;
    Frame.Addr = R.Addr;
    Frame.Opcode = NdOp::INT_SUB;
    Frame.Output = Address;
    Frame.addInput(
        NdVar::reg(getTargetRegInfo(Image.Arch).StackPointer, Width));
    Frame.addInput(NdVar::scalar(32, Width));
    R.Ops.push_back(Frame);
    LowOp Store;
    Store.Addr = R.Addr;
    Store.Seq = 1;
    Store.Opcode = NdOp::STORE;
    Store.addInput(Address);
    Store.addInput(NdVar::reg(24, 4));
    R.Ops.push_back(Store);
    return Q;
  }

  static void changeGuardedFrameRead(CFGBuilder &B, bool Guard, bool Atomic) {
    auto &Op = B.Insns.at(Guard ? 0x100 : 0x120).Ops.front();
    if (Atomic)
      Op.MemoryOrdering = NdMemoryOrdering::Acquire;
    else
      Op.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  }

  static void
  addDisjointFrameAccess(CFGBuilder &B, const BinaryImage &Image,
                         NdMemoryAddressSpace Space, NdOp Opcode = NdOp::STORE,
                         NdMemoryOrdering Ordering = NdMemoryOrdering::None) {
    auto &R = B.Insns.at(0x110);
    auto Branch = R.Ops.back();
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    LowOp Address;
    Address.Addr = R.Addr;
    Address.Opcode = NdOp::INT_SUB;
    Address.Output = NdVar::tmp(0x9200, Width);
    Address.addInput(NdVar::reg(8, Width));
    Address.addInput(NdVar::scalar(8, Width));
    LowOp Access;
    Access.Addr = R.Addr;
    Access.Seq = 1;
    Access.Opcode = Opcode;
    Access.MemoryAddressSpace = Space;
    Access.MemoryOrdering = Ordering;
    Access.addInput(Address.Output);
    if (Opcode == NdOp::LOAD)
      Access.Output = NdVar::tmp(0x9208, 4);
    else
      Access.addInput(NdVar::reg(16, 4));
    Branch.Seq = 2;
    R.Ops = {Address, Access, Branch};
  }

  static Query seedObservedFrameReload(CFGBuilder &B, const BinaryImage &Image,
                                       ReloadGuardCase Kind,
                                       bool CallBeforeObservation = false) {
    const auto Q = seedGuardedFrameReload(B, Image, Kind);
    auto &Entry = B.Insns.at(0xf0);
    Entry.Ops.pop_back(); // No initializing STORE is available to this proof.
    if (CallBeforeObservation) {
      const auto &TRI = getTargetRegInfo(Image.Arch);
      const auto Width = static_cast<uint16_t>(Image.getPointerSize());
      auto Address = Entry.Ops.front();
      const auto Frame = NdVar::reg(TRI.FramePointer, Width);
      LowOp Save;
      Save.Opcode = NdOp::COPY;
      Save.Addr = Entry.Addr;
      Save.Output = Frame;
      Save.addInput(NdVar::reg(TRI.StackPointer, Width));
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = Entry.Addr;
      Call.Seq = 1;
      Call.addInput(NdVar::address(0x400, Width));
      Address.Inputs[0] = Frame;
      Address.Seq = 2;
      Entry.Ops = {Save, Call, Address};
    }
    const auto Original = B.Insns.at(0x110).Ops;
    addDisjointFrameAccess(B, Image, NdMemoryAddressSpace::Default);
    auto &Ops = B.Insns.at(0x110).Ops;
    Ops.pop_back();
    Ops.insert(Ops.end(), Original.begin(), Original.end());
    for (size_t I = 0; I < Ops.size(); ++I)
      Ops[I].Seq = static_cast<int>(I);
    return Q;
  }

  static void changeObservation(CFGBuilder &B, unsigned Mutation) {
    if (Mutation == 0)
      B.Insns.at(0x100).Ops.front().MemoryAddressSpace =
          NdMemoryAddressSpace::X86FS;
    if (Mutation == 1)
      B.Insns.at(0x120).Ops.front().MemoryAddressSpace =
          NdMemoryAddressSpace::X86GS;
    if (Mutation == 2)
      B.Insns.at(0x100).IsInstructionGuard = true;
    if (Mutation == 3)
      B.Insns.at(0x120).IsInstructionGuard = true;
    if (Mutation == 4)
      B.Insns.at(0x100).Ops.front().Output = NdVar::scalar(6, 4);
    if (Mutation == 5) {
      auto &Store = B.Insns.at(0x110).Ops[1];
      Store.Inputs[0] = NdVar::reg(8, Store.Inputs[0].Size);
      Store.Inputs[1].Size = 1;
    }
    if (Mutation == 6)
      B.Insns.at(0x110).Ops[1].MemoryOrdering = NdMemoryOrdering::Release;
  }

  static Query seedObservedFrameLoop(CFGBuilder &B, const BinaryImage &Image,
                                     bool WritesOnBackedge) {
    const auto Q =
        seedObservedFrameReload(B, Image, ReloadGuardCase::DirectEquality);
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    auto &Latch = B.Insns.at(0x130);
    Latch.IsRet = false;
    Latch.IsBranch = Latch.IsCond = true;
    Latch.BranchTarget = 0x100;
    Latch.Ops.clear();
    if (WritesOnBackedge) {
      LowOp Store;
      Store.Addr = Latch.Addr;
      Store.Opcode = NdOp::STORE;
      Store.addInput(NdVar::reg(8, Width));
      Store.addInput(NdVar::reg(24, 4));
      Latch.Ops.push_back(Store);
    }
    LowOp Branch;
    Branch.Addr = Latch.Addr;
    Branch.Seq = static_cast<int>(Latch.Ops.size());
    Branch.Opcode = NdOp::COND_BR;
    Branch.addInput(NdVar::address(0x100, Width));
    Branch.addInput(NdVar::reg(16, 1));
    Latch.Ops.push_back(Branch);
    auto Exit = B.Insns.at(0x200);
    Exit.Addr = 0x140;
    Exit.Ops.front().Addr = Exit.Addr;
    B.Insns.emplace(Exit.Addr, Exit);
    B.BlockStarts.insert({0x130, 0x140});
    return Q;
  }

  static void seed(CFGBuilder &B, const BinaryImage &Image,
                   unsigned Length = 3) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    for (unsigned I = 0; I <= Length; ++I) {
      const va_t Address = 0x100 + I;
      CFGBuilder::InsnRecord R{};
      R.Addr = Address;
      R.Size = 1;
      LowOp Op;
      Op.Addr = Address;
      if (I == Length) {
        R.IsRet = true;
        Op.Opcode = NdOp::RETURN;
        Op.addInput(NdVar::tmp((I - 1) * 8, 8));
      } else {
        Op.Opcode = NdOp::COPY;
        Op.Output = NdVar::tmp(I * 8, 8);
        Op.addInput(I ? NdVar::tmp((I - 1) * 8, 8) : NdVar::cst(7, 8));
      }
      R.Ops.push_back(Op);
      B.Insns.emplace(Address, std::move(R));
      B.BlockStarts.insert(Address);
    }
  }

  // Two nested loops share H and A. A late definition at D reaches the exit
  // along entry -> H -> A -> D -> A -> H -> exit. Unknown condition loads
  // preserve both branch arms. Querying H first must not freeze the exit's
  // intermediate {2} prefix before D contributes 4.
  static std::vector<Query> seedPendingCycle(CFGBuilder &B,
                                             const BinaryImage &Image,
                                             bool Memory,
                                             bool Arithmetic = false) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    const auto SP =
        NdVar::reg(getTargetRegInfo(Image.Arch).StackPointer, Width);
    const auto Lane = NdVar::reg(0, 4);
    auto Emit = [&](va_t Address, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 0x10;
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
      return R.Ops.back();
    };
    std::vector<Query> Queries;
    for (unsigned I = 0; I < 5; ++I) {
      const va_t Address = 0x100 + I * 0x10;
      B.BlockStarts.insert(Address);
      const auto Slot = NdVar::tmp(0x9000 + I * 16, Width);
      const auto Read = NdVar::tmp(0xa000 + I * 16, 4);
      if (Memory)
        Emit(Address, NdOp::INT_ADD, Slot,
             {SP, NdVar::scalar(uint64_t{0} - 4, Width)});
      if (I == 0 || I == 3) {
        NdVar Value = NdVar::scalar(I == 0 ? 2 : 4, 4);
        if (Arithmetic && I == 3) {
          if (Memory)
            Emit(Address, NdOp::LOAD, Read, {Slot});
          const auto Updated = Memory ? Read : Lane;
          Emit(Address, NdOp::INT_ADD, Updated, {Updated, NdVar::scalar(1, 4)});
          Value = Updated;
        }
        if (Memory)
          Emit(Address, NdOp::STORE, {}, {Slot, Value});
        else if (!Arithmetic || I != 3)
          Emit(Address, NdOp::COPY, Lane, {Value});
      }
      if (Memory && (I == 1 || I == 4))
        Emit(Address, NdOp::LOAD, Read, {Slot});
      const auto Candidate = Memory ? Read : Lane;
      int UseSeq;
      if (I == 1 || I == 2) {
        const auto Condition = NdVar::tmp(0x8000 + I * 16, 1);
        Emit(Address, NdOp::LOAD, Condition, {NdVar::reg(8, Width)});
        const va_t Target = I == 1 ? 0x140 : 0x110;
        UseSeq = Emit(Address, NdOp::COND_BR, {},
                      {NdVar::cst(Target, Width), Condition})
                     .Seq;
        auto &R = B.Insns.at(Address);
        R.IsBranch = R.IsCond = true;
        R.BranchTarget = Target;
      } else if (I == 4) {
        UseSeq = Emit(Address, NdOp::RETURN, {}, {Candidate}).Seq;
        B.Insns.at(Address).IsRet = true;
      } else {
        const va_t Target = I == 0 ? 0x110 : 0x120;
        UseSeq =
            Emit(Address, NdOp::BRANCH, {}, {NdVar::cst(Target, Width)}).Seq;
        auto &R = B.Insns.at(Address);
        R.IsBranch = true;
        R.BranchTarget = Target;
      }
      if (I == 1 || I == 4) {
        Query Q;
        Q.Candidate = Candidate;
        Q.UseAddr = Address;
        Q.UseSeq = UseSeq;
        Q.Relation = Relation::UnsignedFeasibleSet;
        Q.UnsignedUpperBound = 8;
        Queries.push_back(Q);
      }
    }
    return Queries;
  }

  static void clobberPendingCycle(CFGBuilder &B, const BinaryImage &Image) {
    auto &R = B.Insns.at(0x130);
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = R.Addr;
    Call.addInput(NdVar::address(0x4000, Image.getPointerSize()));
    R.Ops.insert(R.Ops.begin(), Call);
    for (size_t I = 0; I != R.Ops.size(); ++I)
      R.Ops[I].Seq = int(I);
  }

  /// A value set in the first of \p Length blocks and read in the last. The
  /// blocks between leave its register alone, or each moves it to another one.
  static Query seedPredecessorLane(CFGBuilder &B, const BinaryImage &Image,
                                   unsigned Length, bool EachMovesIt = false) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    auto Lane = NdVar::reg(0, 8);
    for (unsigned I = 0; I <= Length; ++I) {
      const va_t Address = 0x100 + I;
      CFGBuilder::InsnRecord R{};
      R.Addr = Address;
      R.Size = 1;
      LowOp Op;
      Op.Addr = Address;
      if (I == 0) {
        Op.Opcode = NdOp::COPY;
        Op.Output = Lane;
        Op.addInput(NdVar::cst(7, 8));
      } else if (I == Length) {
        R.IsRet = true;
        Op.Opcode = NdOp::RETURN;
        Op.addInput(Lane);
      } else {
        if (EachMovesIt) {
          LowOp Move;
          Move.Addr = Address;
          Move.Opcode = NdOp::COPY;
          Move.Output = NdVar::reg(I % 2 ? 8 : 0, 8);
          Move.addInput(Lane);
          Lane = Move.Output;
          R.Ops.push_back(Move);
          Op.Seq = 1;
        }
        R.IsBranch = true;
        R.BranchTarget = Address + 1;
        Op.Opcode = NdOp::BRANCH;
        Op.addInput(NdVar::cst(Address + 1, 8));
      }
      R.Ops.push_back(Op);
      B.Insns.emplace(Address, std::move(R));
      B.BlockStarts.insert(Address);
    }
    Query Q;
    Q.Candidate = Lane;
    Q.UseAddr = 0x100 + Length;
    Q.UseSeq = 0;
    Q.Alternatives = {{NdVar::cst(7, 8), InvalidVA, -1, false}};
    return Q;
  }

  static Query seedUnusedPredicate(CFGBuilder &B, const BinaryImage &Image,
                                   NdOp Opcode, unsigned Variant = 0) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x191, 0x200};
    auto Emit = [&](va_t Address, NdOp Op, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 1;
      LowOp Instruction;
      Instruction.Addr = Address;
      Instruction.Seq = R.Ops.size();
      Instruction.Opcode = Op;
      Instruction.Output = Output;
      for (const NdVar &Input : Inputs)
        Instruction.addInput(Input);
      R.Ops.push_back(Instruction);
    };
    const NdVar Lane = NdVar::reg(0, 4);
    Emit(0x100, NdOp::COPY, Lane, {NdVar::scalar(2, 4)});
    NdVar Input = NdVar::reg(8, 1);
    // The known candidate is independent of this condition's deep operand.
    // Reconstructing the operand would exceed the ordinary expression depth.
    for (unsigned I = 0; I < 96; ++I) {
      const NdVar Next = NdVar::tmp(0x1000 + I * 8, 1);
      Emit(0x101 + I, NdOp::COPY, Next, {Input});
      Input = Next;
    }
    NdVar Condition = NdVar::tmp(0x9000, 1);
    NdVar Output = Condition;
    if (Variant == 5)
      Output.Size = 2; // A partial view does not establish an exact producer.
    Emit(0x180, Opcode, Output, {Input, NdVar::scalar(1, 1)});
    if (Variant == 1 || Variant == 2) {
      const NdVar Alias = NdVar::tmp(0x9008, 1);
      Emit(0x181, Variant == 1 ? NdOp::COPY : NdOp::BOOL_NOT, Alias,
           {Condition});
      Condition = Alias;
    } else if (Variant == 3) {
      B.Insns.at(0x180).IsInstructionGuard = true;
    } else if (Variant == 4) {
      B.BlockStarts.insert(
          0x190); // Keep cross-block producers on the full path.
      Emit(0x18f, NdOp::BRANCH, {},
           {NdVar::cst(0x190, Image.getPointerSize())});
      B.Insns.at(0x18f).IsBranch = true;
      B.Insns.at(0x18f).BranchTarget = 0x190;
    }
    Emit(0x190, NdOp::COND_BR, {},
         {NdVar::cst(0x200, Image.getPointerSize()), Condition});
    auto &Branch = B.Insns.at(0x190);
    Branch.IsBranch = Branch.IsCond = true;
    Branch.BranchTarget = 0x200;
    for (va_t Address : {va_t{0x191}, va_t{0x200}}) {
      Emit(Address, NdOp::RETURN, {}, {Lane});
      B.Insns.at(Address).IsRet = true;
    }
    Query Q;
    Q.Candidate = Lane;
    Q.UseAddr = 0x200;
    Q.UseSeq = 0;
    Q.Relation = Relation::UnsignedLessThan;
    Q.UnsignedUpperBound = 4;
    return Q;
  }

  // The first and recurrent values have separate guards. Neither comparison
  // alone names the complete table-index merge after the backedge is known.
  static Query seedJoinedGuard(CFGBuilder &B, const BinaryImage &Image,
                               unsigned Variant = 0) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x101, 0x200, 0x201, 0x300};
    if (Variant == 5)
      B.PersistentCFGRoots.insert(0x101);
    const uint16_t PointerSize = Image.getPointerSize();
    const NdVar Index = NdVar::reg(0, 4);
    const NdVar WideIndex = NdVar::reg(0, PointerSize);
    auto Emit = [&](va_t Address, NdOp Opcode, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 1;
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (NdVar Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
    };
    auto Guard = [&](va_t Address, uint64_t InputReg, bool Above) {
      const uint16_t InputWidth = Variant == 6 ? PointerSize : 4;
      Emit(Address, NdOp::COPY, NdVar::reg(0, InputWidth),
           {NdVar::reg(InputReg, InputWidth)});
      if (PointerSize > 4 && Variant != 6)
        Emit(Address, NdOp::INT_ZEXT, WideIndex, {Index});
      if (!Above && Variant == 1) {
        Emit(Address, NdOp::BRANCH, {}, {NdVar::cst(0x101, PointerSize)});
        auto &R = B.Insns.at(Address);
        R.IsBranch = true;
        R.BranchTarget = 0x101;
        return;
      }
      const NdVar Bound = NdVar::cst(!Above && Variant == 4 ? 5 : 2, 4);
      const NdVar Less = NdVar::tmp(0x100, 1);
      const NdVar Difference = NdVar::tmp(0x108, 4);
      const NdVar Equal = NdVar::tmp(0x110, 1);
      const NdVar NotLess = NdVar::tmp(0x118, 1);
      const NdVar NotEqual = NdVar::tmp(0x120, 1);
      const NdVar Condition = NdVar::tmp(0x128, 1);
      Emit(Address, NdOp::INT_LESS, Less, {Index, Bound});
      Emit(Address, NdOp::INT_SUB, Difference,
           {!Above && Variant == 3 ? NdVar::reg(24, 4) : Index, Bound});
      Emit(Address, NdOp::INT_EQUAL, Equal, {Difference, NdVar::cst(0, 4)});
      if (Above) {
        Emit(Address, NdOp::BOOL_NOT, NotLess, {Less});
        Emit(Address, NdOp::BOOL_NOT, NotEqual, {Equal});
        Emit(Address, NdOp::BOOL_AND, Condition, {NotLess, NotEqual});
      } else {
        Emit(Address, NdOp::BOOL_OR, Condition, {Less, Equal});
      }
      const va_t Target = Above ? 0x300 : 0x101;
      Emit(Address, NdOp::COND_BR, {},
           {NdVar::cst(Target, PointerSize), Condition});
      auto &R = B.Insns.at(Address);
      R.IsBranch = true;
      R.IsCond = true;
      R.BranchTarget = Target;
    };
    Guard(0x100, 8, true);
    Guard(0x200, 16, false);
    if (Variant == 2)
      Emit(0x101, NdOp::COPY, NdVar::reg(0, 1), {NdVar::cst(255, 1)});
    const int UseSeq = static_cast<int>(B.Insns[0x101].Ops.size());
    Emit(0x101, NdOp::INDIR_BR, {}, {WideIndex});
    auto &Dispatch = B.Insns.at(0x101);
    Dispatch.IsBranch = true;
    Dispatch.IsIndirect = true;
    Dispatch.JumpTableTargets = {0x200, 0x300};
    for (va_t Address : {va_t{0x201}, va_t{0x300}}) {
      Emit(Address, NdOp::RETURN, {}, {NdVar::cst(99, 4)});
      B.Insns.at(Address).IsRet = true;
    }
    if (Variant == 7 || Variant == 9 || Variant == 10) {
      Dispatch.JumpTableTargets = {0x300};
      B.Insns.erase(0x200);
      B.Insns.erase(0x201);
      B.BlockStarts.erase(0x200);
      B.BlockStarts.erase(0x201);
    }
    if (Variant == 9 || Variant == 10) {
      // An earlier test splits the same live-in into differently constrained
      // paths. They rejoin before the actual bound, unless one bypasses it.
      B.CurrentFuncEntry = 0x80;
      B.PersistentCFGRoots = {0x80};
      B.BlockStarts.insert(0x80);
      B.BlockStarts.insert(0x81);
      const NdVar Test = NdVar::tmp(0x100, 1);
      Emit(0x80, NdOp::INT_EQUAL, Test, {NdVar::reg(8, 4), NdVar::cst(9, 4)});
      Emit(0x80, NdOp::COND_BR, {}, {NdVar::cst(0x100, PointerSize), Test});
      B.Insns.at(0x80).IsBranch = B.Insns.at(0x80).IsCond = true;
      B.Insns.at(0x80).BranchTarget = 0x100;
      const va_t Target = Variant == 9 ? 0x100 : 0x101;
      Emit(0x81, NdOp::BRANCH, {}, {NdVar::cst(Target, PointerSize)});
      B.Insns.at(0x81).IsBranch = true;
      B.Insns.at(0x81).BranchTarget = Target;
    }
    if (Variant == 8) {
      // Two independent arms apply identical guards. Numerical deduplication
      // must preserve the actual predecessor join for finite-domain queries.
      B.CurrentFuncEntry = 0x80;
      B.PersistentCFGRoots = {0x80};
      B.BlockStarts.insert(0x80);
      B.BlockStarts.insert(0x81);
      Emit(0x80, NdOp::COND_BR, {},
           {NdVar::cst(0x200, PointerSize), NdVar::reg(24, 1)});
      B.Insns.at(0x80).IsBranch = B.Insns.at(0x80).IsCond = true;
      B.Insns.at(0x80).BranchTarget = 0x200;
      Emit(0x81, NdOp::BRANCH, {}, {NdVar::cst(0x100, PointerSize)});
      B.Insns.at(0x81).IsBranch = true;
      B.Insns.at(0x81).BranchTarget = 0x100;
      B.Insns.at(0x200) = B.Insns.at(0x100);
      B.Insns.at(0x200).Addr = 0x200;
      for (auto &Op : B.Insns.at(0x200).Ops)
        Op.Addr = 0x200;
      B.Insns.erase(0x201);
      Emit(0x201, NdOp::BRANCH, {}, {NdVar::cst(0x101, PointerSize)});
      B.Insns.at(0x201).IsBranch = true;
      B.Insns.at(0x201).BranchTarget = 0x101;
      Dispatch.JumpTableTargets = {0x300};
    }
    Query Q;
    Q.Candidate = WideIndex;
    Q.UseAddr = 0x101;
    Q.UseSeq = UseSeq;
    Q.Relation = Relation::JoinedUnsignedFeasibleSet;
    Q.UnsignedUpperBound = 4;
    return Q;
  }

  static Query seedJoinedLaneGuard(CFGBuilder &B, const BinaryImage &Image,
                                   unsigned Variant = 0) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x101, 0x200, 0x201, 0x300, 0x301, 0x400};
    if (Variant == 4)
      B.PersistentCFGRoots.insert(0x400);
    const uint16_t PointerSize = Image.getPointerSize();
    const NdVar Index = NdVar::reg(0, 4);
    const NdVar WideIndex = NdVar::reg(0, PointerSize);
    auto Emit = [&](va_t Address, NdOp Opcode, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 1;
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (NdVar Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
    };
    auto Branch = [&](va_t Address, va_t Target,
                      std::optional<NdVar> Condition = std::nullopt) {
      if (Condition)
        Emit(Address, NdOp::COND_BR, {},
             {NdVar::cst(Target, PointerSize), *Condition});
      else
        Emit(Address, NdOp::BRANCH, {}, {NdVar::cst(Target, PointerSize)});
      auto &R = B.Insns.at(Address);
      R.IsBranch = true;
      R.IsCond = Condition.has_value();
      R.BranchTarget = Target;
    };
    if (Variant == 1)
      Emit(0x100, NdOp::COPY, WideIndex, {NdVar::reg(8, PointerSize)});
    else {
      Emit(0x100, NdOp::COPY, Index, {NdVar::reg(8, 4)});
      if (PointerSize > 4)
        Emit(0x100, NdOp::INT_ZEXT, WideIndex, {Index});
    }
    Emit(0x100, NdOp::INT_EQUAL, NdVar::tmp(0x100, 1),
         {Index, NdVar::cst(1, 4)});
    Branch(0x100, 0x200, NdVar::tmp(0x100, 1));
    Branch(0x101, 0x300);
    Emit(0x200, NdOp::INT_EQUAL, NdVar::tmp(0x200, 1),
         {NdVar::reg(16, 4), NdVar::cst(0, 4)});
    Branch(0x200, 0x400, NdVar::tmp(0x200, 1));
    Emit(0x201, NdOp::COPY, WideIndex,
         {NdVar::cst(Variant == 2 ? uint64_t{1} << 32 : 0, PointerSize)});
    Branch(0x201, 0x300);
    Emit(0x300, Variant == 5 ? NdOp::INT_SLESSEQUAL : NdOp::INT_LESSEQUAL,
         NdVar::tmp(0x300, 1), {Index, NdVar::cst(2, 4)});
    Branch(0x300, 0x400, NdVar::tmp(0x300, 1));
    Emit(0x301, NdOp::RETURN, {}, {NdVar::cst(99, 4)});
    B.Insns.at(0x301).IsRet = true;
    if (Variant == 3)
      Emit(0x400, NdOp::COPY, NdVar::reg(0, 1), {NdVar::cst(255, 1)});
    const int UseSeq = static_cast<int>(B.Insns[0x400].Ops.size());
    Emit(0x400, NdOp::INDIR_BR, {}, {WideIndex});
    B.Insns.at(0x400).IsBranch = B.Insns.at(0x400).IsIndirect = true;
    Query Q;
    Q.Candidate = WideIndex;
    Q.UseAddr = 0x400;
    Q.UseSeq = UseSeq;
    Q.Relation = Relation::JoinedUnsignedFeasibleSet;
    Q.UnsignedUpperBound = 4;
    return Q;
  }

  static Query seedReadonlyLookup(CFGBuilder &B, const BinaryImage &Image,
                                  unsigned Variant = 0) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x200, 0x201, 0x300, 0x301, 0x400};
    const auto W = uint16_t(Image.getPointerSize());
    const NdVar Index = NdVar::reg(0, W), Address = NdVar::tmp(0x10000, W);
    const NdVar Byte = NdVar::tmp(0x10008, 1),
                Condition = NdVar::tmp(0x10010, 1);
    const NdVar Value = NdVar::reg(16, W);
    auto Emit = [&](va_t A, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[A];
      R.Addr = A;
      R.Size = 1;
      LowOp Op;
      Op.Addr = A;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (auto Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
    };
    auto Branch = [&](va_t A, va_t Target, bool Conditional = false) {
      if (Conditional)
        Emit(A, NdOp::COND_BR, {}, {NdVar::cst(Target, W), Condition});
      else
        Emit(A, NdOp::BRANCH, {}, {NdVar::cst(Target, W)});
      auto &R = B.Insns[A];
      R.IsBranch = true;
      R.IsCond = Conditional;
      R.BranchTarget = Target;
    };
    Emit(0x100, NdOp::COPY, Index,
         {Variant == 1 ? NdVar::reg(8, W) : NdVar::cst(0, W)});
    Branch(0x100, 0x200);
    Emit(0x200, NdOp::INT_ADD, Address,
         {Variant == 6 ? NdVar::scalar(0x4000, W) : NdVar::address(0x4000, W),
          Index});
    if (Variant == 7)
      Emit(0x200, NdOp::COPY, NdVar::tmp(Address.Offset, 1),
           {NdVar::cst(0, 1)});
    Emit(0x200, NdOp::LOAD, Byte, {Address});
    Emit(0x200, NdOp::INT_ZEXT, Value, {Byte});
    Emit(0x200, NdOp::COPY, Condition, {NdVar::reg(8, 1)});
    Branch(0x200, 0x400, true);
    Emit(0x201, NdOp::INT_ADD, Index, {Index, NdVar::cst(1, W)});
    Branch(0x201, 0x300);
    Emit(0x300, NdOp::INT_LESS, Condition,
         {Index, NdVar::cst(Variant == 2 ? 4 : 3, W)});
    Branch(0x300, 0x200, true);
    Branch(0x301, 0x400);
    if (Variant == 3 || Variant == 8) {
      Emit(0x400, Variant == 3 ? NdOp::CALL : NdOp::INDIR_CALL, {},
           {NdVar::address(0x9000, W)});
      B.Insns[0x400].IsCall = true;
    } else if (Variant == 4)
      Emit(0x400, NdOp::COPY, NdVar::reg(16, 1), {NdVar::reg(24, 1)});
    const int Seq = static_cast<int>(B.Insns[0x400].Ops.size());
    Emit(0x400, NdOp::RETURN, {}, {Value});
    B.Insns[0x400].IsRet = true;
    if (Variant == 5)
      B.PersistentCFGRoots.insert(0x400);
    Query Q;
    Q.Candidate = Value;
    Q.UseAddr = 0x400;
    Q.UseSeq = Seq;
    Q.Relation = Relation::ReadonlyUnsignedEnvelope;
    Q.UnsignedUpperBound = 64;
    return Q;
  }

  static Query seedFrameModeChain(CFGBuilder &B, const BinaryImage &Image,
                                  unsigned Length) {
    Query Q = seedPredecessorLane(B, Image, Length);
    Q.Candidate = NdVar::reg(getTargetRegInfo(Image.Arch).StackPointer,
                             Image.getPointerSize());
    Q.Alternatives = {{Q.Candidate, 0x100, 0, false}};
    Q.Relation = Relation::SameCanonicalFrameAddress;
    return Q;
  }

  static Query seedCallStackEpoch(CFGBuilder &B, const BinaryImage &Image,
                                  unsigned Variant, bool Scalar) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x120};
    const auto &TRI = getTargetRegInfo(Image.Arch);
    const auto Width = uint16_t(Image.getPointerSize());
    const auto SP = NdVar::reg(TRI.StackPointer, Width);
    const auto FP = NdVar::reg(TRI.FramePointer, Width);
    auto Emit = [&](va_t Address, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 0x10;
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = int(R.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
    };
    if (Scalar)
      Emit(0x100, NdOp::COPY, SP, {NdVar::scalar(0x10000, Width)});
    Emit(0x100, NdOp::COPY, FP, {SP});
    if (Variant) {
      Emit(0x110, Variant == 2 ? NdOp::INDIR_CALL : NdOp::CALL, {},
           {NdVar::address(0x400, Width)});
      B.Insns.at(0x110).IsCall = true;
    } else
      Emit(0x110, NdOp::COPY, NdVar::tmp(0x100, Width), {SP});
    if (Variant == 3)
      Emit(0x120, NdOp::COPY, SP, {FP});
    else if (Variant == 4)
      Emit(0x120, NdOp::COPY, NdVar::reg(TRI.StackPointer, Width / 2),
           {NdVar::scalar(7, Width / 2)});
    else
      Emit(0x120, NdOp::COPY, NdVar::tmp(0x120, Width), {SP});
    Emit(0x130, NdOp::RETURN, {}, {SP});
    B.Insns.at(0x130).IsRet = true;
    Query Q;
    Q.Candidate = SP;
    Q.UseAddr = 0x130;
    Q.UseSeq = 0;
    Q.Relation =
        Scalar ? Relation::MustEqual : Relation::SameCanonicalFrameAddress;
    Q.Alternatives = {
        {Scalar ? NdVar::scalar(0x10000, Width) : SP, 0x100, 0, false}};
    return Q;
  }

  static Query nativeCallStackEpoch(CFGBuilder &B, va_t Before, va_t After) {
    Query Q;
    const auto First = B.Insns.find(Before);
    const auto Last = B.Insns.find(After);
    if (!B.CurrentImg || First == B.Insns.end() || Last == B.Insns.end() ||
        First->second.Ops.empty() || Last->second.Ops.empty())
      return Q;
    B.JumpTableProofContextComplete = true;
    Q.Candidate = NdVar::reg(getTargetRegInfo(B.CurrentImg->Arch).StackPointer,
                             B.CurrentImg->getPointerSize());
    Q.UseAddr = After;
    Q.UseSeq = Last->second.Ops.front().Seq;
    Q.Relation = Relation::SameCanonicalFrameAddress;
    Q.Alternatives = {
        {Q.Candidate, Before, First->second.Ops.front().Seq, false}};
    return Q;
  }

  static void changeNativeStackCall(CFGBuilder &B, va_t Address,
                                    unsigned Mutation) {
    auto &Call = B.Insns.at(Address);
    switch (Mutation) {
    case 0:
      Call.Size = 4;
      break;
    case 1:
      Call.IsCall = false;
      break;
    case 2:
      Call.IsCond = true;
      break;
    case 3:
      Call.IsIndirect = true;
      break;
    case 4:
      Call.IsInstructionGuard = true;
      break;
    case 5:
      Call.IsNoReturnCall = true;
      break;
    case 6:
      Call.Ops.front().Output =
          NdVar::reg(getTargetRegInfo(B.CurrentImg->Arch).StackPointer, 4);
      break;
    case 7:
      Call.Ops.front().addInput(NdVar::scalar(0, 4));
      break;
    case 8:
      ++Call.Ops.front().Seq;
      break;
    case 9:
      Call.Ops.front().MemoryOrdering = NdMemoryOrdering::Acquire;
      break;
    case 10:
      Call.Ops.front().MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      break;
    case 11:
      Call.Immediate = *Call.Immediate + 1;
      break;
    }
  }

  static void rawIntegerProofMode(CFGBuilder &B, bool Enabled) {
    B.SkipX87StackFixup = Enabled;
  }

  static Query seedImportedCopyStackEpoch(CFGBuilder &B, BinaryImage &Image,
                                          bool Scalar, unsigned Variant) {
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    Image.IsRelocatable = true;
    const Query Q = seedCallStackEpoch(B, Image, Variant == 17 ? 4 : 1, Scalar);
    auto Next = B.Insns.extract(0x120);
    Next.key() = 0x115;
    Next.mapped().Addr = 0x115;
    Next.mapped().Size = 0x1b;
    for (auto &Op : Next.mapped().Ops)
      Op.Addr = 0x115;
    B.Insns.insert(std::move(Next));
    B.BlockStarts.erase(0x120);
    B.BlockStarts.insert(0x115);
    auto &Call = B.Insns.at(0x110);
    Call.Size = 5;
    Segment Text;
    Text.VA = Call.Addr;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data = {0xe8, 0, 0, 0, 0};
    writeLE<uint32_t>(Text.Data.data() + 1, 0x400 - 0x115);
    Text.Size = Text.FileSz = Text.Data.size();
    Image.Segments.push_back(Text);
    Import Copy;
    Copy.Name = Variant == 1 ? "memmove" : "memcpy";
    Copy.IATAddr = 0x400;
    Image.Imports.push_back(Copy);
    Image.ObjectExternFunctionEntries.insert(0x400);
    switch (Variant) {
    case 2: // A data import is not a callable extern identity.
      Image.ObjectExternFunctionEntries.clear();
      break;
    case 3: // An unknown import has no C memory-copy contract.
      Image.Imports.front().Name = "copy_with_callee_cleanup";
      break;
    case 4: // The native target disagrees with LowIR.
      ++Image.Segments.front().Data[1];
      break;
    case 5: // A jump at the same occurrence is not CALL.
      Image.Segments.front().Data[0] = 0xe9;
      break;
    case 6:
      Image.Segments.clear();
      break;
    case 7: // An indirect call may read a mutable slot.
      Call.Ops.front().Opcode = NdOp::INDIR_CALL;
      break;
    case 8: // Two import owners cannot grant one ABI receipt.
      Image.Imports.push_back(Copy);
      break;
    case 9:
      Call.IsInstructionGuard = true;
      break;
    case 10: {
      LowOp Extra = Call.Ops.front();
      ++Extra.Seq;
      Call.Ops.push_back(Extra);
      break;
    }
    case 11:
      Image.IsRelocatable = false;
      break;
    case 12:
      Image.Format = BinaryFormat::COFF;
      break;
    case 13:
      Image.Format = BinaryFormat::MachO;
      break;
    case 14: // Calling into an extern does not call its entry.
      ++Call.Ops.front().Inputs[0].Offset;
      ++Image.Segments.front().Data[1];
      break;
    case 15: { // A local function's name carries no cleanup guarantee.
      Image.Imports.clear();
      Image.ObjectExternFunctionEntries.clear();
      Symbol Local = Symbol::makeFunc(0x400);
      Local.Name = "memcpy";
      Image.Symbols.push_back(Local);
      break;
    }
    case 16:
      ++Call.Size;
      break;
    case 18: { // A later unproved call still destroys the stack identity.
      auto &Later = B.Insns.at(0x115);
      Later.Ops = Call.Ops;
      Later.Ops.front().Addr = Later.Addr;
      Later.Ops.front().Inputs[0].Offset = 0x500;
      Later.IsCall = true;
      break;
    }
    default:
      break;
    }
    return Q;
  }

  static void clobberFrameLane(CFGBuilder &B, const BinaryImage &Image,
                               va_t Address) {
    auto &Ops = B.Insns.at(Address).Ops;
    for (auto &Op : Ops)
      ++Op.Seq;
    LowOp Write;
    Write.Addr = Address;
    Write.Seq = 0;
    Write.Opcode = NdOp::COPY;
    Write.Output = NdVar::reg(getTargetRegInfo(Image.Arch).StackPointer,
                              Image.getPointerSize() / 2);
    Write.addInput(NdVar::cst(0, Write.Output.Size));
    Ops.insert(Ops.begin(), Write);
  }

  using RoleInfo = CFGBuilder::JumpTableInfo;
  static RoleInfo seedLocalLoadRole(CFGBuilder &B, const BinaryImage &Image,
                                    unsigned Noise, unsigned Variant = 0) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100};
    const NdVar Index = NdVar::reg(0, 8);
    auto Emit = [&](va_t Address, NdOp Opcode, const NdVar &Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      auto &Rec = B.Insns[Address];
      Rec.Addr = Address;
      Rec.Size = 1;
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = static_cast<int>(Rec.Ops.size());
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (const NdVar &Input : Inputs)
        Op.addInput(Input);
      Rec.Ops.push_back(Op);
      return Rec.Ops.back();
    };
    Emit(0x100, NdOp::COPY, Index, {NdVar::scalar(7, 8)});
    for (unsigned I = 0; I < Noise; ++I)
      Emit(0x101 + I, NdOp::INT_ADD, NdVar::tmp(0x1000 + I * 8, 8),
           {NdVar::reg(8, 8), Index});
    const va_t ProducerAddr = 0x101 + Noise;
    const NdVar Address = NdVar::tmp(0x4000, 8);
    const LowOp Producer = Emit(ProducerAddr, NdOp::INT_ADD, Address,
                                {NdVar::address(0x4000, 8), Index});
    va_t LoadAddr = ProducerAddr;
    NdVar LoadAddress = Address;
    if (Variant == 1 || Variant == 2) {
      // Cross-instruction aliases use the full discovery path. Variant 2
      // has a local ADD, but its operands cannot authenticate the table base.
      ++LoadAddr;
      LoadAddress = NdVar::tmp(0x5000, 8);
      if (Variant == 1)
        Emit(LoadAddr, NdOp::COPY, LoadAddress, {Address});
      else
        Emit(LoadAddr, NdOp::INT_ADD, LoadAddress,
             {Address, NdVar::scalar(0, 8)});
    } else if (Variant == 3) {
      Emit(LoadAddr, NdOp::COPY, Address, {NdVar::reg(8, 8)});
    }
    const LowOp Load =
        Emit(LoadAddr, NdOp::LOAD, NdVar::tmp(0x6000, 8), {LoadAddress});
    Emit(LoadAddr, NdOp::RETURN, {}, {Load.Output});
    B.Insns.at(LoadAddr).IsRet = true;
    RoleInfo Info;
    Info.setBaseAddr(0x4000);
    Info.EntrySize = 8;
    Info.TableLoadAddr = Load.Addr;
    Info.TableLoadSeq = Load.Seq;
    CFGBuilder::JumpTableLoadRole Role;
    Role.Load = {Load.Output, Load.Addr, Load.Seq, true};
    Role.LoadWidth = 8;
    Role.AllowedBases = {0x4000};
    Role.Indices = {{Index, Producer.Addr, Producer.Seq, false}};
    Role.AddressIndex = Role.Indices.front();
    Role.AddressScale = 1;
    Info.LoadRoles = {Role};
    return Info;
  }
  static bool proveLoadRole(CFGBuilder &B, RoleInfo &Info, size_t &Budget,
                            bool &Complete) {
    return B.tableLoadAddressesMatchRole(Info, &Budget, &Complete);
  }

  static Query seedCountLane(CFGBuilder &B, const BinaryImage &Image,
                             NdOp Opcode, uint16_t InputSize,
                             uint16_t OutputSize, unsigned SliceOffset = 0,
                             unsigned CountInputs = 1) {
    seed(B, Image, 1);
    auto &Ops = B.Insns.at(0x100).Ops;
    Ops.clear();
    LowOp Count;
    Count.Addr = 0x100;
    Count.Seq = 0;
    Count.Opcode = Opcode;
    Count.Output = NdVar::tmp(0, OutputSize);
    for (unsigned I = 0; I < CountInputs; ++I)
      Count.addInput(NdVar::reg(I * 32, InputSize));
    Ops.push_back(Count);
    LowOp Slice;
    Slice.Addr = 0x100;
    Slice.Seq = 1;
    Slice.Opcode = NdOp::SUBBYTES;
    Slice.Output = NdVar::tmp(32, 1);
    Slice.addInput(Count.Output);
    Slice.addInput(NdVar::cst(SliceOffset, 4));
    Ops.push_back(Slice);
    B.Insns.at(0x101).Ops.front().Inputs[0] = Count.Output;

    Query Q;
    Q.Candidate = Count.Output;
    Q.UseAddr = 0x101;
    Q.UseSeq = 0;
    Q.Alternatives = {{Slice.Output, 0x100, Slice.Seq, true}};
    Q.AllowZeroExtension = true;
    return Q;
  }

  enum class ClobberUse { Raw, Copy, Extend, Slice, Add, Partial };

  static Query seedClobberedDependency(CFGBuilder &B, const BinaryImage &Image,
                                       ClobberUse Use, bool KnownInput = false,
                                       bool KnownFirst = false) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    const auto &TRI = getTargetRegInfo(Image.Arch);
    const uint16_t Width = Image.getPointerSize();
    const auto Lane =
        NdVar::reg(TRI.integerParamRegs(Image.abiFormat())[1], Width);
    const auto Anchor = NdVar::tmp(0x7000, Width);
    auto Emit = [&](va_t Address, NdOp Opcode, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[Address];
      R.Addr = Address;
      R.Size = 1;
      B.BlockStarts.insert(Address);
      LowOp Op;
      Op.Addr = Address;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
    };
    Emit(0x100, NdOp::COPY, Anchor, {NdVar::address(0x2000, Width)});
    Emit(0x101, NdOp::CALL, NdVar::reg(TRI.IntReturnReg, Width),
         {NdVar::address(0x4000, Width)});
    NdVar Candidate = NdVar::tmp(0x7100, Width);
    switch (Use) {
    case ClobberUse::Raw:
      Candidate = Lane;
      break;
    case ClobberUse::Copy:
      Emit(0x102, NdOp::COPY, Candidate, {Lane});
      break;
    case ClobberUse::Extend:
      Candidate.Size = Width * 2;
      Emit(0x102, NdOp::INT_ZEXT, Candidate, {Lane});
      break;
    case ClobberUse::Slice:
      Candidate.Size = 1;
      Emit(0x102, NdOp::SUBBYTES, Candidate, {Lane, NdVar::scalar(0, 4)});
      break;
    case ClobberUse::Add: {
      const auto Other = KnownInput ? Anchor : NdVar::scalar(7, Width);
      Emit(0x102, NdOp::INT_ADD, Candidate,
           KnownFirst ? std::initializer_list<NdVar>{Other, Lane}
                      : std::initializer_list<NdVar>{Lane, Other});
      break;
    }
    case ClobberUse::Partial:
      Emit(0x102, NdOp::COPY, NdVar::reg(Lane.Offset, 1),
           {NdVar::scalar(7, 1)});
      Candidate = Lane;
      break;
    }
    // Keep the fallthrough contiguous even for the untransformed control.
    if (Use == ClobberUse::Raw)
      Emit(0x102, NdOp::COPY, NdVar::tmp(0x7200, Width),
           {NdVar::scalar(7, Width)});
    Emit(0x103, NdOp::RETURN, {}, {Candidate});
    B.Insns.at(0x103).IsRet = true;
    Query Q;
    Q.Candidate = Candidate;
    Q.UseAddr = 0x103;
    Q.UseSeq = 0;
    Q.Alternatives = {{Anchor, 0x100, 0, true}};
    Q.Relation = Relation::MayDepend;
    return Q;
  }

  static Answer query(CFGBuilder &B, size_t Budget = 1000000,
                      unsigned Length = 3, uint32_t Depth = 0,
                      const std::vector<va_t> *Targets = nullptr) {
    CFGBuilder::JumpTableValueQuery Q;
    Q.Candidate = NdVar::tmp((Length - 1) * 8, 8);
    Q.UseAddr = 0x100 + Length;
    Q.UseSeq = 0;
    Q.Alternatives.push_back({NdVar::cst(7, 8), Q.UseAddr, 0, false});
    Answer A;
    A.Remaining = Budget;
    A.Values = B.tableValuesMatchAtUses({Q}, &A.Complete, &A.QueryComplete,
                                        0x100, Targets, &A.Remaining, 0,
                                        nullptr, nullptr, Depth);
    return A;
  }

  static std::shared_ptr<const void> token(const CFGBuilder &B) {
    return B.CachedResolverGraph;
  }

  static void clear(CFGBuilder &B) { B.CachedResolverGraph.reset(); }

  static std::array<size_t, 3> stats(const CFGBuilder &B) {
    return B.resolverValueQueryCacheStatsForTesting();
  }

  static std::shared_ptr<const void> unmeteredToken(const CFGBuilder &B) {
    return B.CachedUnmeteredResolverGraph;
  }

  static void clearUnmetered(CFGBuilder &B) {
    B.CachedUnmeteredResolverGraph.reset();
  }

  static std::array<size_t, 3> unmeteredStats(const CFGBuilder &B) {
    return B.resolverValueQueryCacheStatsForTesting(/*Unmetered=*/true);
  }

  static Query valueQuery(unsigned Length = 3) {
    Query Q;
    Q.Candidate = NdVar::tmp((Length - 1) * 8, 8);
    Q.UseAddr = 0x100 + Length;
    Q.UseSeq = 0;
    Q.Alternatives.push_back({NdVar::cst(7, 8), Q.UseAddr, 0, false});
    return Q;
  }

  static Answer batch(CFGBuilder &B, const std::vector<Query> &Queries,
                      size_t Budget = 1000000, uint32_t Depth = 0,
                      size_t MatchLimit = 0, bool WantComplete = true,
                      bool WantQueryComplete = true, bool WantMasks = false) {
    Answer A;
    A.Remaining = Budget;
    std::vector<CFGBuilder::JumpTableFeasibleSet> Sets;
    A.Values = B.tableValuesMatchAtUses(
        Queries, WantComplete ? &A.Complete : nullptr,
        WantQueryComplete ? &A.QueryComplete : nullptr, InvalidVA, nullptr,
        &A.Remaining, MatchLimit, nullptr, WantMasks ? &Sets : nullptr, Depth);
    A.Masks = lowWords(Sets);
    return A;
  }

  static Answer unmeteredBatch(CFGBuilder &B,
                               const std::vector<Query> &Queries) {
    Answer A;
    std::vector<CFGBuilder::JumpTableFeasibleSet> Sets;
    A.Values = B.tableValuesMatchAtUses(Queries, &A.Complete, &A.QueryComplete,
                                        InvalidVA, nullptr, nullptr, 0, nullptr,
                                        &Sets);
    A.Masks = lowWords(Sets);
    return A;
  }

  static Answer
  scopedBatch(CFGBuilder &B, Scope *ReadOnlyScope,
              const std::vector<Query> &Queries, size_t Budget = 1000000,
              uint32_t Depth = 0, const std::vector<va_t> *Targets = nullptr,
              const std::set<va_t> *SharedBranches = nullptr,
              const std::map<va_t, std::vector<va_t>> *Edges = nullptr,
              va_t Branch = 0x100, bool Budgeted = true) {
    Answer A;
    A.Remaining = Budget;
    std::vector<CFGBuilder::JumpTableFeasibleSet> Sets;
    A.Values = B.tableValuesMatchAtUses(
        Queries, &A.Complete, &A.QueryComplete, Branch, Targets,
        Budgeted ? &A.Remaining : nullptr, 0, SharedBranches, &Sets, Depth,
        Edges, true, ReadOnlyScope);
    A.Masks = lowWords(Sets);
    return A;
  }

  static void seedOccurrences(CFGBuilder &B) {
    RelocatedInstructionAddressOccurrence Address;
    Address.InstructionAddr = 0x100;
    Address.OpSeq = 0;
    Address.ArithmeticProof.resize(1);
    B.RelocatedInstructionAddressOccurrences = {Address};
    RelocatedInstructionScalarModelOccurrence Scalar;
    Scalar.InstructionAddr = 0x100;
    Scalar.OpSeq = 0;
    B.RelocatedInstructionScalarModelOccurrences = {Scalar};
  }

  static void changeAddressOccurrence(CFGBuilder &B) {
    B.RelocatedInstructionAddressOccurrences.front().TargetOwnerVA = 0x200;
  }

  static void changeNestedAddressOccurrence(CFGBuilder &B) {
    B.RelocatedInstructionAddressOccurrences.front()
        .ArithmeticProof.front()
        .OpSeq = 1;
  }

  static void changeScalarOccurrence(CFGBuilder &B) {
    B.RelocatedInstructionScalarModelOccurrences.front().SeedOpSeq = 1;
  }

  static void changeEntry(CFGBuilder &B) { B.CurrentFuncEntry = 0x101; }

  static void changeConsumerAudit(CFGBuilder &B) {
    B.ActiveJumpTableConsumerAudit = true;
  }

  static void changeSymbolBudget(CFGBuilder &B) {
    B.FiniteSetSymbolEvidenceBudgetForTesting = 0;
  }

  static void changeImage(CFGBuilder &B, const BinaryImage &Image) {
    B.CurrentImg = &Image;
  }

  static void changeValue(CFGBuilder &B) {
    B.Insns.at(0x100).Ops.front().Inputs[0] = NdVar::cst(8, 8);
  }

  static void setUseSequences(CFGBuilder &B, va_t Address,
                              std::initializer_list<int> Sequences) {
    auto &Ops = B.Insns.at(Address).Ops;
    LowOp Use = Ops.front();
    Ops.clear();
    for (int Seq : Sequences) {
      Use.Seq = Seq;
      Ops.push_back(Use);
    }
  }

  static void changeUseSequence(CFGBuilder &B, va_t Address, int Sequence) {
    B.Insns.at(Address).Ops.front().Seq = Sequence;
  }

  static void malformedScalar(CFGBuilder &B, unsigned Variant) {
    auto &Op = B.Insns.at(0x100).Ops.front();
    if (Variant == 0) {
      Op.Opcode = NdOp::INT_ADD;
      // Missing second input must not become an independent scalar root.
    } else if (Variant == 1) {
      Op.Opcode = NdOp::SELECT;
      Op.addInput(NdVar::scalar(7, 8));
    } else if (Variant == 2)
      Op.NumInputs = std::size(Op.Inputs) + 1;
    else if (Variant == 3)
      Op.Inputs[0].Size = 0;
    else if (Variant == 4)
      Op.Output.Size = 0;
    else
      Op.Inputs[0].Space = VnodeSpace::RAM;
  }

  static std::vector<Query> seedEntryMemory(CFGBuilder &B,
                                            const BinaryImage &Image,
                                            bool Initialize, bool Loop) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x103};
    const auto &TRI = getTargetRegInfo(Image.Arch);
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    const auto SP = NdVar::reg(TRI.StackPointer, Width);
    const auto Address = NdVar::tmp(0x8000, Width);
    const auto Read = NdVar::reg(TRI.IntReturnReg, Width);
    auto Emit = [&](va_t Addr, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      auto &Rec = B.Insns[Addr];
      Rec.Addr = Addr;
      Rec.Size = 1;
      LowOp Op;
      Op.Addr = Addr;
      Op.Seq = static_cast<int>(Rec.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Rec.Ops.push_back(Op);
      return Rec.Ops.back();
    };
    auto SlotAddress = [&](va_t Addr) {
      Emit(Addr, NdOp::INT_ADD, Address,
           {SP, NdVar::scalar(uint64_t{0} - Width, Width)});
    };
    SlotAddress(0x100);
    if (Initialize)
      Emit(0x100, NdOp::STORE, {}, {Address, NdVar::scalar(7, Width)});
    const int LoadSeq = Emit(0x100, NdOp::LOAD, Read, {Address}).Seq;
    Emit(0x100, NdOp::INT_AND, Read, {Read, NdVar::scalar(3, Width)});
    const int UseSeq = Emit(0x100, NdOp::NOP, {}, {}).Seq;
    SlotAddress(0x101);
    const int StoreSeq =
        Emit(0x101, NdOp::STORE, {}, {Address, NdVar::scalar(7, Width)}).Seq;
    if (Loop) {
      Emit(0x102, NdOp::COND_BR, {},
           {NdVar::address(0x100, Width), NdVar::reg(TRI.FlagZF, 1)});
      B.Insns.at(0x102).IsBranch = B.Insns.at(0x102).IsCond = true;
      B.Insns.at(0x102).BranchTarget = 0x100;
    } else
      Emit(0x102, NdOp::NOP, {}, {});
    Emit(0x103, NdOp::RETURN, {}, {});
    B.Insns.at(0x103).IsRet = true;

    Query Memory;
    Memory.Candidate = SP;
    Memory.UseAddr = 0x100;
    Memory.UseSeq = LoadSeq;
    Memory.FrameByteAddend = -Width;
    Memory.FrameMemorySize = Width;
    Memory.Relation = Relation::FrameMemoryMatches;
    Memory.Alternatives = {{NdVar::scalar(7, Width), InvalidVA, -1, false}};
    Memory.AlternativeFrameValueOffsets = {0};
    Query Writer = Memory;
    Writer.Relation = Relation::AuthenticatedFrameMemory;
    Writer.Alternatives.clear();
    Writer.AlternativeFrameValueOffsets.clear();
    Writer.AuthenticatedFrameStoreWriters = {
        {NdVar::scalar(7, Width), 0x101, StoreSeq, false}};
    if (Initialize)
      Writer.AuthenticatedFrameStoreWriters.push_back(
          {NdVar::scalar(7, Width), 0x100, LoadSeq - 1, false});
    Query Numeric;
    Numeric.Candidate = Read;
    Numeric.UseAddr = 0x100;
    Numeric.UseSeq = UseSeq;
    Numeric.Relation = Relation::UnsignedLessThan;
    Numeric.UnsignedUpperBound = 4;
    return {Memory, Writer, Numeric};
  }

  static std::vector<Query> seedLongMemoryScan(CFGBuilder &B,
                                               const BinaryImage &Image) {
    auto Queries = seedEntryMemory(B, Image, true, false);
    auto &Ops = B.Insns.at(0x100).Ops;
    LowOp Copy;
    Copy.Addr = 0x100;
    Copy.Opcode = NdOp::COPY;
    Copy.Output = NdVar::tmp(0xb000, 4);
    Copy.addInput(NdVar::scalar(11, 4));
    Ops.insert(Ops.begin() + 2, 64, Copy);
    for (size_t I = 0; I < Ops.size(); ++I)
      Ops[I].Seq = static_cast<int>(I);
    for (auto &Q : Queries)
      Q.UseSeq += 64;
    Queries.resize(2);
    return Queries;
  }

  static void insertMemoryScanCall(CFGBuilder &B) {
    auto &Op = B.Insns.at(0x100).Ops[34];
    Op = {};
    Op.Addr = 0x100;
    Op.Seq = 34;
    Op.Opcode = NdOp::CALL;
    Op.addInput(NdVar::address(0x400, B.CurrentImg->getPointerSize()));
  }

  static void addBackedge(CFGBuilder &B) {
    auto &R = B.Insns.at(0x103);
    R.IsRet = false;
    R.IsBranch = true;
    R.BranchTarget = 0x100;
    R.Ops.front().Opcode = NdOp::BRANCH;
    R.Ops.front().Inputs[0] = NdVar::cst(0x100, 8);
  }

  static void changeRoot(CFGBuilder &B) {
    B.ActiveJumpTableProofRoots = std::set<va_t>{0x101};
  }

  static void resetRoot(CFGBuilder &B) { B.ActiveJumpTableProofRoots.reset(); }

  static void changeConditionalRoot(CFGBuilder &B) {
    B.DiscoveredCodeRefSources[0x102] = {0x100};
  }

  static void addOwner(CFGBuilder &B) {
    B.Insns.at(0x100).JumpTableTargets = {0x101};
    auto &Info = B.ResolvedTableInfo[0x100];
    Info.setBaseAddr(0x102);
    Info.EntrySize = 1;
    Info.MaxEntries = 1;
    B.DiscoveredCodeRefSources[0x102] = {0x100};
  }

  static void changeOwnerRange(CFGBuilder &B) {
    B.ResolvedTableInfo.at(0x100).BaseAddr = 0x103;
  }

  static void changeOwnerTargets(CFGBuilder &B) {
    B.Insns.at(0x100).JumpTableTargets.clear();
  }

  static void explicitOwnerRange(CFGBuilder &B) {
    B.ResolvedTableInfo.at(0x100).StorageRanges = {{0x102, 1, 1, 1}};
  }

  static void rollbackValue(CFGBuilder &B) {
    B.Insns.at(0x100).Ops.front().Inputs[0] = NdVar::cst(7, 8);
  }

  struct ConditionAnswer {
    std::vector<std::optional<bool>> Values;
    bool Complete = false;
    size_t Remaining = 0;
    bool operator==(const ConditionAnswer &) const = default;
  };

  static void seedCondition(CFGBuilder &B, const BinaryImage &Image) {
    seed(B, Image);
    auto &Guard = B.Insns.at(0x100);
    Guard.IsBranch = Guard.IsCond = true;
    Guard.BranchTarget = 0x102;
    Guard.Ops.clear();
    LowOp Branch;
    Branch.Addr = Guard.Addr;
    Branch.Opcode = NdOp::COND_BR;
    Branch.addInput(NdVar::cst(0x102, 8));
    Branch.addInput(NdVar::reg(0, 1));
    Guard.Ops.push_back(Branch);
    auto &Exit = B.Insns.at(0x101);
    Exit.IsRet = true;
    Exit.Ops.front().Opcode = NdOp::RETURN;
  }

  static Answer narrowIndex(CFGBuilder &B, const Query &Use, size_t Budget) {
    Answer A;
    A.Complete = true;
    A.Remaining = Budget;
    A.Values = {B.aarch64IndexIsZeroExtendedAtUse(
        Use.Candidate, Use.UseAddr, Use.UseSeq, &A.Remaining, A.Complete)};
    return A;
  }

  static void narrowProducer(CFGBuilder &B, unsigned Variant) {
    auto &Producer = B.Insns.at(0x100);
    Producer.Ops.front().Opcode = NdOp::INT_ZEXT;
    Producer.Ops.front().Inputs[0] = NdVar::reg(0, 4);
    if (Variant == 1)
      B.PersistentCFGRoots.insert(0x102);
    if (Variant == 2) {
      auto &Call = B.Insns.at(0x102);
      Call.IsBranch = false;
      Call.IsCall = true;
      Call.Ops.front().Opcode = NdOp::CALL;
    }
    if (Variant == 3) {
      auto Write = Producer.Ops.front();
      Write.Addr = 0x102;
      Write.Opcode = NdOp::COPY;
      Write.Inputs[0] = NdVar::reg(8, 8);
      B.Insns.at(0x102).Ops.insert(B.Insns.at(0x102).Ops.begin(), Write);
    }
    if (Variant == 4)
      Producer.IsInstructionGuard = true;
  }

  static Answer guardAfterUnrelatedBranches(CFGBuilder &B,
                                            const BinaryImage &Image,
                                            unsigned Count, size_t Budget) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    const va_t Guard = 0x101 + Count, Load = Guard + 1, Exit = Load + 1;
    auto Emit = [&](va_t Addr, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &R = B.Insns[Addr];
      R.Addr = Addr;
      R.Size = 1;
      B.BlockStarts.insert(Addr);
      LowOp Op;
      Op.Addr = Addr;
      Op.Seq = static_cast<int>(R.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      R.Ops.push_back(Op);
    };
    const NdVar Index = NdVar::reg(0, 8), Lane = NdVar::reg(0, 4);
    Emit(0x100, NdOp::INT_ZEXT, Index, {Lane});
    for (va_t Addr = 0x101; Addr < Guard; ++Addr) {
      Emit(Addr, NdOp::COND_BR, {},
           {NdVar::cst(Addr + 1, 8), NdVar::reg(16, 1)});
      auto &R = B.Insns.at(Addr);
      R.IsCond = R.IsBranch = true;
      R.BranchTarget = Addr + 1;
    }
    const NdVar Condition = NdVar::tmp(0x8000, 1);
    Emit(Guard, NdOp::INT_LESS, Condition, {NdVar::scalar(25, 4), Lane});
    Emit(Guard, NdOp::COND_BR, {}, {NdVar::cst(Exit, 8), Condition});
    B.Insns.at(Guard).IsCond = B.Insns.at(Guard).IsBranch = true;
    B.Insns.at(Guard).BranchTarget = Exit;
    Emit(Load, NdOp::INDIR_BR, {}, {Index});
    B.Insns.at(Load).IsBranch = B.Insns.at(Load).IsIndirect = true;
    Emit(Exit, NdOp::RETURN, {}, {});
    B.Insns.at(Exit).IsRet = true;
    CFGBuilder::JumpTableInfo Info;
    Info.IndexValueAtUse = Index;
    Info.IndexUseAddr = Info.TableLoadAddr = Load;
    Info.IndexUseSeq = Info.TableLoadSeq = 0;
    Answer A;
    A.Remaining = Budget;
    A.Values = {
        B.inferBoundsFromPreciseGuards(B.Insns.at(Load), Info, &A.Remaining)};
    A.Masks = {Info.MaxEntries};
    A.Complete = !Info.IncompleteGuardDomain;
    return A;
  }

  static ConditionAnswer conditions(
      CFGBuilder &B, size_t Budget = 1000000, va_t Load = 0x102,
      std::vector<va_t> Branches = {0x100},
      const std::map<va_t, std::vector<va_t>> *CertifiedEdges = nullptr) {
    ConditionAnswer A;
    A.Remaining = Budget;
    CFGBuilder::JumpTableInfo Info;
    Info.TableLoadAddr = Load;
    A.Values = B.tableLoadConditionValues(Branches, Info, &A.Complete,
                                          &A.Remaining, CertifiedEdges);
    return A;
  }

  static void reverseCondition(CFGBuilder &B) {
    auto &Guard = B.Insns.at(0x100);
    Guard.BranchTarget = 0x101;
    Guard.Ops.front().Inputs[0] = NdVar::cst(0x101, 8);
  }

  static va_t nodeAddress(size_t Node) { return 0x100 + 2 * Node; }

  struct RoleReplayFixture {
    RoleInfo Info;
    std::map<va_t, std::vector<va_t>> Hypothesis{{0x101, {0x103, 0x200}}};
    std::map<va_t, std::vector<va_t>> Restricted{{0x101, {0x103}}};
  };
  static RoleReplayFixture seedRoleReplay(CFGBuilder &B,
                                          const BinaryImage &Image) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.ActiveJumpTableProofRoots = B.PersistentCFGRoots;
    B.BlockStarts = {0x100, 0x101, 0x103, 0x200, 0x201};
    const auto Index = NdVar::reg(0, 8);
    const auto Address = NdVar::reg(0x40, 8);
    const auto Target = NdVar::reg(0x48, 8);
    auto Emit = [&](va_t Addr, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      auto &Rec = B.Insns[Addr];
      Rec.Addr = Addr;
      Rec.Size = 1;
      LowOp Op;
      Op.Addr = Addr;
      Op.Seq = static_cast<int>(Rec.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Rec.Ops.push_back(Op);
      return Rec.Ops.back();
    };
    Emit(0x100, NdOp::COPY, Index, {NdVar::scalar(7, 8)});
    Emit(0x100, NdOp::INT_ADD, Address, {NdVar::address(0x4000, 8), Index});
    Emit(0x101, NdOp::LOAD, Target, {Address});
    Emit(0x101, NdOp::INDIR_BR, {}, {NdVar::reg(0x50, 8)});
    B.Insns.at(0x101).IsBranch = B.Insns.at(0x101).IsIndirect = true;
    Emit(0x103, NdOp::INDIR_BR, {}, {Target});
    B.Insns.at(0x103).IsBranch = B.Insns.at(0x103).IsIndirect = true;
    // The extra H edge may clobber the LOAD address before another iteration
    // and may reach the final branch without the authenticated target value.
    Emit(0x200, NdOp::COPY, Address, {NdVar::scalar(0x5000, 8)});
    Emit(0x200, NdOp::COPY, Target, {NdVar::scalar(0, 8)});
    Emit(0x200, NdOp::COND_BR, {},
         {NdVar::address(0x101, 8),
          NdVar::reg(getTargetRegInfo(Image.Arch).FlagZF, 1)});
    Emit(0x201, NdOp::BRANCH, {}, {NdVar::address(0x103, 8)});
    B.Insns.at(0x201).IsBranch = true;
    B.Insns.at(0x201).BranchTarget = 0x103;
    B.Insns.at(0x200).IsBranch = B.Insns.at(0x200).IsCond = true;
    B.Insns.at(0x200).BranchTarget = 0x101;
    RoleReplayFixture Fixture;
    auto &Info = Fixture.Info;
    Info.setBaseAddr(0x4000);
    Info.EntrySize = 8;
    Info.RelocAbsolute = true;
    Info.IndexValueAtUse = Index;
    Info.IndexUseAddr = 0x100;
    Info.IndexUseSeq = 1;
    Info.TableLoadAddr = 0x101;
    Info.TableLoadSeq = 0;
    CFGBuilder::JumpTableLoadRole Role;
    Role.Load = {Target, 0x101, 0, true};
    Role.LoadWidth = 8;
    Role.AllowedBases = {0x4000};
    Role.Indices = {{Index, 0x100, 1, false}};
    Role.AddressScale = 1;
    Info.LoadRoles = {Role};
    Info.TargetLoads = {Role.Load};
    CFGBuilder::GuardedJumpTableGroupProofContext Context;
    Context.Roots = B.PersistentCFGRoots;
    Context.Edges = Fixture.Hypothesis;
    B.GuardedGroupProofContext = Context;
    return Fixture;
  }
  static Answer replayRoles(CFGBuilder &B, RoleInfo Info,
                            const std::map<va_t, std::vector<va_t>> &Edges,
                            bool UseGroupContext) {
    Answer Result;
    Result.Remaining = 1000000;
    bool AddressComplete = false;
    bool TargetComplete = false;
    const bool Address =
        B.tableLoadAddressesMatchRole(Info, &Result.Remaining, &AddressComplete,
                                      true, &Edges, nullptr, UseGroupContext);
    const bool Target = B.branchTargetDependsOnTableLoad(
        B.Insns.at(0x103), Info, &Result.Remaining, &TargetComplete, true,
        &Edges, UseGroupContext);
    Result.Values = {Address, Target};
    Result.QueryComplete = {AddressComplete, TargetComplete};
    Result.Complete = AddressComplete && TargetComplete;
    return Result;
  }

  enum class LocalTargetCase {
    Valid,
    WrongExtension,
    Clobbered,
    BypassLoad,
    Call
  };
  static RoleInfo seedLocalTarget(CFGBuilder &B, const BinaryImage &Image,
                                  LocalTargetCase Kind, bool LargePrefix) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x1000};
    auto Emit = [&](va_t Addr, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) {
      auto &Rec = B.Insns[Addr];
      Rec.Addr = Addr;
      Rec.Size = 1;
      LowOp Op;
      Op.Addr = Addr;
      Op.Seq = static_cast<int>(Rec.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Rec.Ops.push_back(Op);
    };
    const unsigned Count = LargePrefix ? 1024 : 1;
    for (unsigned I = 0; I < Count; ++I)
      Emit(0x100 + I, NdOp::COPY, NdVar::reg(0x60, 8), {NdVar::scalar(I, 8)});
    Emit(0x100 + Count, NdOp::BRANCH, {}, {NdVar::address(0x1000, 8)});
    B.Insns.at(0x100 + Count).IsBranch = true;
    B.Insns.at(0x100 + Count).BranchTarget = 0x1000;
    const auto Base = NdVar::reg(0x40, 8);
    const auto Offset = NdVar::reg(0x48, 4);
    const auto Extended = NdVar::reg(0x48, 8);
    const auto Target = NdVar::reg(0x50, 8);
    Emit(0x1000, NdOp::COPY, Base, {NdVar::address(0x4000, 8)});
    Emit(0x1001, NdOp::LOAD, Offset, {Base});
    Emit(0x1002,
         Kind == LocalTargetCase::WrongExtension ? NdOp::INT_ZEXT
                                                 : NdOp::INT_SEXT,
         Extended, {Offset});
    Emit(0x1003, NdOp::INT_ADD, Target, {Extended, NdVar::address(0x1000, 8)});
    if (Kind == LocalTargetCase::Clobbered)
      Emit(0x1003, NdOp::COPY, Target, {NdVar::reg(0x58, 8)});
    if (Kind == LocalTargetCase::Call) {
      Emit(0x1003, NdOp::CALL, {}, {NdVar::address(0x5000, 8)});
      B.Insns.at(0x1003).IsCall = true;
    }
    Emit(0x1004, NdOp::INDIR_BR, {}, {Target});
    B.Insns.at(0x1004).IsBranch = B.Insns.at(0x1004).IsIndirect = true;
    if (Kind == LocalTargetCase::BypassLoad) {
      B.BlockStarts.insert(0x1002);
      B.PersistentCFGRoots.insert(0x1002);
    }
    RoleInfo Info;
    Info.setBaseAddr(0x4000);
    Info.EntrySize = 4;
    Info.IsRelative = Info.IsSigned = Info.HasTargetBase = true;
    Info.TargetBase = 0x1000;
    Info.TargetLoads = {{Offset, 0x1001, 0, true}};
    return Info;
  }
  static Answer localOriginalAddress(CFGBuilder &B, bool UnknownBase,
                                     size_t Budget) {
    auto &BaseOp = B.Insns.at(0x1000).Ops.front();
    if (UnknownBase)
      BaseOp.Inputs[0] = NdVar::reg(0x68, 8);
    LowOp Extend;
    Extend.Opcode = NdOp::INT_ZEXT;
    Extend.Addr = 0x1000;
    Extend.Seq = 1;
    Extend.Output = NdVar::reg(0x70, 8);
    Extend.addInput(NdVar::reg(0x70, 4));
    B.Insns.at(0x1000).Ops.push_back(Extend);
    auto &Load = B.Insns.at(0x1001).Ops.front();
    Load.Opcode = NdOp::INTRINSIC;
    Load.NumInputs = 0;
    Load.addInput(
        NdVar::scalar(static_cast<uint64_t>(Intrinsic::A64_LoadRegisterOffset),
                      kAddressMemoryIdentifierBytes));
    Load.addInput(NdVar::reg(0x40, 8));
    Load.addInput(Extend.Output);
    // LDRSW X10, [X11, X8, LSL #2]: keep the original address operation.
    Load.addInput(NdVar::scalar(0xb8a8796a, kAddressMemoryWordBytes));
    CFGBuilder::JumpTableLoadRole Role;
    Role.Load = {Load.Output, Load.Addr, Load.Seq, true};
    Role.LoadWidth = 4;
    Role.AddressScale = 4;
    Role.AllowedBases = {0x4000};
    Role.Indices = {{Extend.Output, Load.Addr, Load.Seq, false}};
    Answer Result;
    Result.Remaining = Budget;
    Result.Values = {B.aarch64OriginalTableLoadMatches(
        Load, Role, 26, &Result.Remaining, Result.Complete)};
    return Result;
  }

  static Answer localTarget(CFGBuilder &B, const RoleInfo &Info,
                            size_t Budget) {
    Answer Result;
    Result.Remaining = Budget;
    Result.Values = {B.branchTargetDependsOnTableLoad(
        B.Insns.at(0x1004), Info, &Result.Remaining, &Result.Complete)};
    return Result;
  }

  struct FiniteControlFixture {
    std::map<va_t, std::vector<va_t>> Members{{0x163, {0x180, 0x190}},
                                              {0x173, {0x180, 0x190}}};
    std::set<va_t> Roots{0x100};
    std::vector<Query> Selectors;
  };

  static FiniteControlFixture seedFiniteControl(CFGBuilder &B,
                                                const BinaryImage &Image) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x120, 0x140, 0x160, 0x170, 0x180, 0x190};
    const auto EAX = NdVar::reg(0, 4);
    const auto ECX = NdVar::reg(8, 4);
    const auto EBX = NdVar::reg(24, 4);
    const auto ESP = NdVar::reg(32, 4);
    const auto EDI = NdVar::reg(56, 4);
    auto Emit = [&](va_t Addr, uint16_t Size, NdOp Code, NdVar Output,
                    std::initializer_list<NdVar> Inputs) -> LowOp & {
      auto &Rec = B.Insns[Addr];
      Rec.Addr = Addr;
      Rec.Size = Size;
      LowOp Op;
      Op.Addr = Addr;
      Op.Seq = static_cast<int>(Rec.Ops.size());
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Rec.Ops.push_back(Op);
      return Rec.Ops.back();
    };
    auto Direct = [&](va_t Addr, va_t Target) {
      Emit(Addr, 2, NdOp::BRANCH, {}, {NdVar::address(Target, 4)});
      B.Insns.at(Addr).IsBranch = true;
      B.Insns.at(Addr).BranchTarget = Target;
    };
    Emit(0x100, 3, NdOp::INT_SUB, ESP, {ESP, NdVar::scalar(4, 4)});
    Emit(0x103, 7, NdOp::STORE, {}, {ESP, NdVar::scalar(0, 4)});
    Emit(0x10a, 2, NdOp::INDIR_BR, {}, {ECX});
    B.Insns.at(0x10a).IsBranch = B.Insns.at(0x10a).IsIndirect = true;
    B.Insns.at(0x10a).JumpTableTargets = {0x120};
    Emit(0x120, 2, NdOp::COPY, EAX, {EDI});
    Emit(0x122, 3, NdOp::INT_AND, EAX, {EAX, NdVar::scalar(1, 4)});
    Emit(0x125, 3, NdOp::STORE, {}, {ESP, EAX});
    Direct(0x128, 0x160);
    Emit(0x140, 7, NdOp::STORE, {}, {ESP, NdVar::scalar(2, 4)});
    Direct(0x147, 0x160);
    FiniteControlFixture Fixture;
    for (va_t Load : {0x160, 0x170}) {
      Emit(Load, 3, NdOp::LOAD, EAX, {ESP});
      const va_t Branch = Load + 3;
      const auto Offset = NdVar::tmp(0x8000, 4);
      const auto Address = NdVar::tmp(0x8004, 4);
      const auto Target = NdVar::tmp(0x8008, 4);
      Emit(Branch, 7, NdOp::INT_MULT, Offset, {EAX, NdVar::scalar(4, 4)});
      Emit(Branch, 7, NdOp::INT_ADD, Address, {EBX, Offset});
      Emit(Branch, 7, NdOp::LOAD, Target, {Address});
      Emit(Branch, 7, NdOp::INDIR_BR, {}, {Target});
      B.Insns.at(Branch).IsBranch = B.Insns.at(Branch).IsIndirect = true;
      Query Q;
      Q.Candidate = EAX;
      Q.UseAddr = Branch;
      Q.UseSeq = 0;
      Q.Relation = Relation::UnsignedFeasibleSet;
      Q.UnsignedUpperBound = 2;
      Fixture.Selectors.push_back(Q);
    }
    Direct(0x180, 0x170);
    Emit(0x190, 3, NdOp::INT_ADD, ESP, {ESP, NdVar::scalar(4, 4)});
    Emit(0x193, 1, NdOp::RETURN, {}, {});
    B.Insns.at(0x193).IsBranch = B.Insns.at(0x193).IsIndirect = true;
    B.Insns.at(0x193).IsRet = true;
    return Fixture;
  }

  static void makeFiniteControlDirect(CFGBuilder &B) {
    auto &Rec = B.Insns.at(0x10a);
    Rec.IsIndirect = false;
    Rec.BranchTarget = 0x120;
    Rec.JumpTableTargets.clear();
    Rec.Ops.front().Opcode = NdOp::BRANCH;
    Rec.Ops.front().Inputs[0] = NdVar::address(0x120, 4);
  }

  static void exposeFiniteControlStore(CFGBuilder &B) {
    B.Insns.at(0x10a).JumpTableTargets = {0x120, 0x140};
  }
  static void modelFiniteControlInteriorRoot(CFGBuilder &B) {
    B.BlockStarts.insert(0x103);
  }
  static void omitFiniteControlConditionalRoot(CFGBuilder &B) {
    B.Insns.erase(0x140);
    B.Insns.erase(0x147);
    B.DiscoveredCodeRefSources[0x140] = {0x120};
  }
  static void hideFiniteControlBranchBeforeLast(CFGBuilder &B,
                                                FiniteControlFixture &Fixture) {
    auto &Rec = B.Insns.at(0x103);
    Rec.IsBranch = Rec.IsIndirect = true;
    Fixture.Members.emplace(0x103, std::vector<va_t>{0x120});
  }

  struct ControlAnswer {
    std::set<va_t> Reachable;
    bool Complete = false;
    bool Closed = false;
    size_t Remaining = 0;
    bool operator==(const ControlAnswer &) const = default;
  };
  static ControlAnswer finiteControl(CFGBuilder &B,
                                     const FiniteControlFixture &Fixture,
                                     bool Strict = true,
                                     size_t Budget = 1000000) {
    ControlAnswer A;
    A.Remaining = Budget;
    // Also exercise clearing stale positive outputs on resource refusal.
    A.Complete = A.Closed = true;
    A.Reachable = B.candidateReachableInstructions(
        B.Insns.at(0x163), Fixture.Members.at(0x163), Fixture.Roots, {},
        &A.Remaining, &A.Complete, &Fixture.Members, &A.Closed,
        /*UseGroupContext=*/false, Strict);
    return A;
  }
  static Answer finiteSelectors(CFGBuilder &B,
                                const FiniteControlFixture &Fixture) {
    B.ActiveJumpTableProofRoots = Fixture.Roots;
    return scopedBatch(B, nullptr, Fixture.Selectors, 1000000, 0,
                       &Fixture.Members.at(0x163), nullptr, &Fixture.Members,
                       0x163);
  }
  static void malformedFiniteControlRoot(CFGBuilder &B,
                                         FiniteControlFixture &Fixture,
                                         unsigned Variant) {
    if (Variant == 0)
      Fixture.Roots.insert(0x999);
    else if (Variant == 1)
      Fixture.Roots.insert(0x101); // An interior instruction byte.
    else if (Variant == 2)
      Fixture.Roots.insert(0x103); // Real instruction, missing block boundary.
    else {
      Fixture.Roots.insert(0x120);
      if (Variant == 3)
        B.Insns.at(0x120).IsInstructionGuard = true;
      else if (Variant == 4)
        B.Insns.at(0x120).Size = 0;
      else
        ++B.Insns.at(0x120).Addr;
    }
  }

  using JointProof = CFGBuilder::FiniteJumpTableJointProof;

  static JointProof seedFiniteJointReuse(CFGBuilder &B,
                                         const BinaryImage &Image,
                                         RoleInfo &Info) {
    Info = seedLocalLoadRole(B, Image, 0);
    Info.EntrySize = 4;
    Info.RelocAbsolute = true;
    Info.PhysicalCapacity = 5;
    auto &Role = Info.LoadRoles.front();
    Role.LoadWidth = 4;
    Role.AddressScale = 4;
    Role.AddressIndex = {};
    for (auto &[Addr, Rec] : B.Insns) {
      (void)Addr;
      for (auto &Op : Rec.Ops) {
        if (Op.Output.Size)
          Op.Output.Size = 4;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].Size)
            Op.Inputs[I].Size = 4;
      }
    }
    Role.Load.Value.Size = 4;
    Role.Indices.front().Value.Size = 4;
    Info.IndexValueAtUse = Role.Indices.front().Value;
    Info.IndexUseAddr = Role.Indices.front().Addr;
    Info.IndexUseSeq = Role.Indices.front().Seq;
    Info.TargetLoads = {Role.Load};
    const auto Target = Role.Load.Value;
    auto &First = B.Insns.at(Role.Load.Addr);
    First.IsRet = false;
    First.IsBranch = First.IsIndirect = true;
    First.Ops.back().Opcode = NdOp::INDIR_BR;
    CFGBuilder::GuardedJumpTableGroupKey Key;
    Key.OwnerBegin = 0x4000;
    Key.OwnerEnd = 0x4028;
    Key.MemberCount = 4;
    Key.Kind = CFGBuilder::GuardedJumpTableGroupKind::FiniteAdjacentGOTOFF;
    CFGBuilder::GuardedJumpTableGroupProofContext Context;
    Context.Roots = B.PersistentCFGRoots;
    JointProof Proof;
    Proof.Roots = Context.Roots;
    for (unsigned I = 0; I < 4; ++I) {
      const va_t Branch = I ? 0x200 + I : Role.Load.Addr;
      if (I) {
        auto &Rec = B.Insns[Branch];
        Rec.Addr = Branch;
        Rec.Size = 1;
        Rec.IsBranch = Rec.IsIndirect = true;
        LowOp Op;
        Op.Addr = Branch;
        Op.Opcode = NdOp::INDIR_BR;
        Op.addInput(Target);
        Rec.Ops.push_back(Op);
      }
      Key.Members[I] = Branch;
      const auto &Op = B.Insns.at(Branch).Ops.back();
      Proof.Indices.emplace(Branch, Role.Indices.front());
      Proof.LoadRoles.emplace(Branch, Role);
      Proof.TargetUses.emplace(Branch,
                               Occurrence{Target, Op.Addr, Op.Seq, false});
      Proof.Domains.emplace(Branch, std::vector<uint32_t>{1, 4});
      Proof.PhysicalTargets.emplace(
          Branch, std::vector<va_t>{0x300, 0x301, 0x302, 0x303, 0x304});
      Proof.RestrictedEdges.emplace(Branch, std::vector<va_t>{0x301, 0x304});
      Context.Edges.emplace(Branch, Proof.PhysicalTargets.at(Branch));
      Context.EmptyEdges.emplace(Branch, std::vector<va_t>{});
    }
    Proof.HypothesisEdges = Context.Edges;
    B.GuardedGroupIdentity = Key;
    B.GuardedGroupProofContext = Context;
    size_t Remaining = 1000000;
    bool Incomplete = false;
    Proof.Source = B.freezeFiniteJumpTableSource(Remaining, Incomplete);
    EXPECT_FALSE(Incomplete);
    EXPECT_TRUE(Proof.Source);
    return Proof;
  }

  static bool reuseFiniteJoint(const CFGBuilder &B, const JointProof &Proof,
                               const RoleInfo &Info, size_t &Remaining,
                               bool &Incomplete) {
    const va_t Branch = B.GuardedGroupIdentity->Members.front();
    return B.finiteJumpTableJointProofMatches(Proof, B.Insns.at(Branch), Info,
                                              Proof.PhysicalTargets.at(Branch),
                                              Remaining, Incomplete);
  }
  static void mutateFiniteJointSource(CFGBuilder &B, unsigned Variant) {
    const va_t Branch = B.GuardedGroupIdentity->Members.front();
    switch (Variant) {
    case 0:
      ++B.Insns.begin()->second.Ops.front().Inputs[0].Offset;
      break;
    case 1:
      B.Insns.at(Branch).Ops.front().MemoryAddressSpace =
          NdMemoryAddressSpace::X86FS;
      break;
    case 2:
      ++B.Insns.at(Branch).Ops.back().Inputs[0].Offset;
      break;
    case 3:
      ++B.Insns.at(Branch).Ops.front().Seq;
      break;
    case 4:
      B.BlockStarts.erase(0x100);
      B.BlockStarts.insert(0x101);
      break;
    case 5:
      B.CurrentFuncEntry = 0x101;
      break;
    case 6:
      B.RelocatedInstructionScalarModelOccurrences.push_back({});
      break;
    case 7:
      B.RelocationCFGRootSources[0x300] = {0x4000};
      break;
    case 8:
      ++B.GuardedGroupIdentity->OwnerBegin;
      break;
    case 9:
      ++B.GuardedGroupIdentity->OwnerEnd;
      break;
    case 10:
      ++B.GuardedGroupIdentity->Members[1];
      break;
    case 11:
      std::swap(B.GuardedGroupIdentity->Members[1],
                B.GuardedGroupIdentity->Members[2]);
      break;
    }
  }

  static void seedControlGraph(CFGBuilder &B, const BinaryImage &Image,
                               const std::vector<std::array<int, 2>> &Edges,
                               const std::vector<int> &Roots) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = nodeAddress(0);
    B.JumpTableProofContextComplete = true;
    for (int Root : Roots)
      B.PersistentCFGRoots.insert(nodeAddress(Root));
    for (size_t I = 0; I < Edges.size(); ++I) {
      CFGBuilder::InsnRecord R{};
      R.Addr = nodeAddress(I);
      R.Size = 2;
      LowOp Op;
      Op.Addr = R.Addr;
      if (I + 1 == Edges.size()) {
        R.IsRet = true;
        Op.Opcode = NdOp::RETURN;
        Op.addInput(NdVar::reg(0, 8));
        R.Ops.push_back(Op);
      } else {
        R.IsBranch = R.IsCond = true;
        R.BranchTarget = nodeAddress(Edges[I][0]);
        Op.Opcode = NdOp::COND_BR;
        Op.addInput(NdVar::cst(R.BranchTarget, 8));
        Op.addInput(NdVar::reg(0, 1));
        R.Ops.push_back(Op);
      }
      B.Insns.emplace(R.Addr, std::move(R));
      B.BlockStarts.insert(nodeAddress(I));
    }
  }

  static void seedPEBase(CFGBuilder &B, const BinaryImage &Image) {
    seed(B, Image);
    for (auto &[Address, Record] : B.Insns) {
      (void)Address;
      for (auto &Op : Record.Ops) {
        if (Op.Output.isTemp())
          Op.Output = NdVar::reg(0, 8);
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isTemp())
            Op.Inputs[I] = NdVar::reg(0, 8);
      }
    }
    B.Insns.at(0x100).Ops.front().Inputs[0] = NdVar::address(Image.Base, 8);
  }
  static Query seedAddressJoin(CFGBuilder &B, const BinaryImage &Image,
                               NdVar Left, NdVar Right) {
    B.CurrentImg = &Image;
    B.CurrentFuncEntry = 0x100;
    B.JumpTableProofContextComplete = true;
    B.PersistentCFGRoots = {0x100};
    B.BlockStarts = {0x100, 0x101, 0x102, 0x103};
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    const auto Lane = NdVar::reg(0, Width);
    for (unsigned I = 0; I < 4; ++I) {
      auto &R = B.Insns[0x100 + I];
      R.Addr = 0x100 + I;
      R.Size = 1;
      LowOp Op;
      Op.Addr = R.Addr;
      Op.Seq = 0;
      if (I == 0) {
        R.IsBranch = R.IsCond = true;
        R.BranchTarget = 0x102;
        Op.Opcode = NdOp::COND_BR;
        Op.addInput(NdVar::address(0x102, Width));
        Op.addInput(NdVar::reg(16, 1));
      } else if (I == 3) {
        R.IsRet = true;
        Op.Opcode = NdOp::RETURN;
        Op.addInput(Lane);
      } else {
        Op.Opcode = NdOp::COPY;
        Op.Output = Lane;
        Op.addInput(I == 1 ? Left : Right);
      }
      R.Ops.push_back(Op);
      if (I == 1) {
        R.IsBranch = true;
        R.BranchTarget = 0x103;
        Op = {};
        Op.Addr = R.Addr;
        Op.Seq = 1;
        Op.Opcode = NdOp::BRANCH;
        Op.addInput(NdVar::address(0x103, Width));
        R.Ops.push_back(Op);
      }
    }
    Query Q;
    Q.Candidate = Lane;
    Q.UseAddr = 0x103;
    Q.UseSeq = 0;
    Q.Relation = Relation::ConstantAddress;
    return Q;
  }
  static void useWideAddressContainers(CFGBuilder &B, unsigned SliceOffset) {
    for (va_t Address : {0x101, 0x102}) {
      auto &Ops = B.Insns.at(Address).Ops;
      const auto Destination = Ops.front().Output;
      LowOp Seed = Ops.front();
      Seed.Output = NdVar::tmp(1, 8);
      LowOp Slice;
      Slice.Addr = Address;
      Slice.Seq = 1;
      Slice.Opcode = NdOp::SUBBYTES;
      Slice.Output = NdVar::tmp(2, Destination.Size);
      Slice.addInput(Seed.Output);
      Slice.addInput(NdVar::scalar(SliceOffset, 1));
      LowOp Store = Ops.front();
      Store.Seq = 2;
      Store.Inputs[0] = Slice.Output;
      Ops.front() = Seed;
      Ops.insert(Ops.begin() + 1, {Slice, Store});
      if (Ops.size() > 3)
        Ops.back().Seq = 3;
    }
  }
  static void addAddressUseRoot(CFGBuilder &B) {
    B.PersistentCFGRoots.insert(0x103);
  }
  static void setAddressUseRoot(CFGBuilder &B) {
    B.ActiveJumpTableProofRoots = std::set<va_t>{0x103};
  }
  static std::vector<Query>
  seedAddressCycle(CFGBuilder &B, const BinaryImage &Image, bool Changes) {
    auto Queries = seedPendingCycle(B, Image, false);
    const auto Width = static_cast<uint16_t>(Image.getPointerSize());
    for (auto &[Address, Record] : B.Insns) {
      for (auto &Op : Record.Ops) {
        if (Op.Output.isReg() && Op.Output.Offset == 0)
          Op.Output.Size = Width;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isReg() && Op.Inputs[I].Offset == 0)
            Op.Inputs[I].Size = Width;
        if (Op.Opcode == NdOp::COPY)
          Op.Inputs[0] = NdVar::address(
              Address == 0x130 && Changes ? 0x4010 : 0x4000, Width);
      }
    }
    for (auto &Q : Queries) {
      Q.Candidate.Size = Width;
      Q.Relation = Relation::ConstantAddress;
    }
    return Queries;
  }
  static Answer addressBatch(CFGBuilder &B, const std::vector<Query> &Queries,
                             size_t Budget = 1000000, uint32_t Depth = 128,
                             size_t MatchLimit = 0, bool WantAddresses = true) {
    Answer A;
    A.Remaining = Budget;
    std::vector<CFGBuilder::JumpTableFeasibleSet> Sets;
    A.Values = B.tableValuesMatchAtUses(
        Queries, &A.Complete, &A.QueryComplete, InvalidVA, nullptr,
        &A.Remaining, MatchLimit, nullptr, &Sets, Depth, nullptr, true, nullptr,
        WantAddresses ? &A.Addresses : nullptr);
    A.Masks = lowWords(Sets);
    return A;
  }
  static std::optional<bool> peBase(CFGBuilder &B, const BinaryImage &Image,
                                    size_t &Remaining,
                                    Scope *ReadOnlyScope = nullptr) {
    return B.queryPEImageBaseAtUse(Image, {NdVar::reg(0, 8), 0x103, 0, false},
                                   &Remaining, ReadOnlyScope);
  }
  static Answer addressAtUse(CFGBuilder &B, const BinaryImage &Image,
                             const Query &Q, Scope *ReadOnlyScope,
                             size_t Budget = 1000000, bool Fold = false) {
    Answer A;
    A.Remaining = Budget;
    const Occurrence Use{Q.Candidate, Q.UseAddr, Q.UseSeq, false};
    A.Addresses.push_back(
        Fold ? B.foldTableAddressAtUse(
                   Image, B.Insns.at(Q.UseAddr), Use, Q.Candidate.Offset,
                   Q.UseAddr, &A.Remaining, A.Complete, false, ReadOnlyScope)
             : B.queryConstantAddressAtUse(Image, Use, &A.Remaining, A.Complete,
                                           ReadOnlyScope));
    return A;
  }
  static void changeAddressArm(CFGBuilder &B, NdVar Value) {
    B.Insns.at(0x102).Ops.front().Inputs[0] = Value;
  }
  static void setPEBaseContext(CFGBuilder &B, bool Complete) {
    B.JumpTableProofContextComplete = Complete;
  }
  static void changePEBase(CFGBuilder &B, NdVar Value) {
    B.Insns.at(0x100).Ops.front().Inputs[0] = Value;
  }
  static void addPEBaseRoot(CFGBuilder &B) {
    B.PersistentCFGRoots.insert(0x102);
  }

  static void rebuildDispatch(CFGBuilder &B, const BinaryImage &Image,
                              LowFunc &Func, bool TableOwnsSlot) {
    B.CurrentImg = &Image;
    Func.Entry = B.CurrentFuncEntry = 0x100;
    B.DurableCFGRoots = {0x100};
    B.OrdinaryCFGRoots = B.PersistentCFGRoots = {0x100, 0x200};
    B.RelocationCFGRootSources[0x200] = {0x4000};
    B.BlockStarts = {0x100, 0x180, 0x190, 0x200, 0x210, 0x220, 0x230};
    for (va_t Addr : B.BlockStarts) {
      auto &R = B.Insns[Addr];
      R.Addr = Addr;
      R.Size = 1;
      R.IsRet = Addr != 0x100;
    }
    // The dispatch is inside the first block. Its instruction address
    // supplies both a potential table owner and an independent code reference.
    auto &Jump = B.Insns[0x101];
    Jump.Addr = 0x101;
    Jump.Size = 2;
    Jump.IsBranch = Jump.IsIndirect = true;
    Jump.JumpTableTargets = {0x180, 0x190};
    B.DiscoveredCodeRefSources[0x210] = {0x101};
    B.DiscoveredCodeRefSources[0x220] = {0x210};
    B.DiscoveredCodeRefSources[0x230] = {0x200};

    B.ResolvedTableInfo.clear();
    if (TableOwnsSlot) {
      auto &Info = B.ResolvedTableInfo[Jump.Addr];
      Info.setBaseAddr(0x4000);
      Info.EntrySize = 8;
      Info.MaxEntries = 2;
      Info.SuppressibleRelocationSlots = {0x4000};
    }
    B.rebuildBlocks(Func);
  }
};

} // namespace neverd::detail

namespace {
#define RESOLVER_GUARDED_BOUND_VALUE(Type, Name, Value)                        \
  inline constexpr Type Name = Value;
#include "ResolverGuardedBoundFixtures.def"
using Access = detail::ResolverGraphCacheTestAccess;

BinaryImage image() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  return Image;
}

void expectColdAnswer(CFGBuilder &B, const Access::Answer &Warm) {
  Access::clear(B);
  EXPECT_EQ(Access::query(B), Warm);
}

TEST(ResolverGraphCache, RebuildRestoresRootsWhenTableOwnershipIsLost) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  CFGBuilder B;
  LowFunc Func;
  for (bool Owned : {false, true, false}) {
    SCOPED_TRACE(Owned);
    Access::rebuildDispatch(B, Image, Func, Owned);
    ASSERT_NE(Func.blockFor(0x101), nullptr);
    EXPECT_EQ(Func.blockFor(0x101), Func.blockFor(0x100));
    EXPECT_NE(Func.blockFor(0x180), nullptr);
    EXPECT_NE(Func.blockFor(0x190), nullptr);
    // The slot supplies 0x200, which alone references 0x230. The other
    // two code references are reachable by way of the dispatch itself.
    std::set<va_t> Roots = {0x100, 0x210, 0x220};
    if (!Owned)
      Roots.insert({0x200, 0x230});
    EXPECT_EQ(Func.ModuleAnalysisRoots, Roots);
    EXPECT_EQ(Func.OrdinaryModuleAnalysisRoots, Roots);
    EXPECT_EQ(Func.blockFor(0x200) == nullptr, Owned);
    EXPECT_EQ(Func.blockFor(0x230) == nullptr, Owned);
  }
}

TEST(ResolverPEImageBase, SharedBudgetAndIncompleteContextCannotGrantABase) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  auto Run = [&](size_t Budget, bool Complete) {
    CFGBuilder B;
    Access::seedPEBase(B, Image);
    Access::setPEBaseContext(B, Complete);
    const auto Result = Access::peBase(B, Image, Budget);
    return std::pair{Result, Budget};
  };
  const auto Full = Run(1u << 20, true);
  ASSERT_EQ(Full.first, std::optional<bool>(true));
  const size_t Used = (1u << 20) - Full.second;
  EXPECT_EQ(Run(Used, true).first, std::optional<bool>(true));
  EXPECT_EQ(Run(Used - 1, true).first, std::nullopt);
  EXPECT_EQ(Run(0, true).first, std::nullopt);
  EXPECT_EQ(Run(1u << 20, false).first, std::nullopt);
}

TEST(ResolverPEImageBase, ChangedDefinitionsAndRootsInvalidateACompletedQuery) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  CFGBuilder B;
  Access::seedPEBase(B, Image);
  auto Query = [&] {
    size_t Budget = 1u << 20;
    return Access::peBase(B, Image, Budget);
  };
  ASSERT_EQ(Query(), std::optional<bool>(true));
  Access::changePEBase(B, NdVar::scalar(Image.Base, 8));
  EXPECT_EQ(Query(), std::optional<bool>(false));
  Access::changePEBase(B, NdVar::address(Image.Base + 8, 8));
  EXPECT_EQ(Query(), std::optional<bool>(false));
  Access::changePEBase(B, NdVar::address(Image.Base, 8));
  ASSERT_EQ(Query(), std::optional<bool>(true));
  Access::addPEBaseRoot(B);
  EXPECT_NE(Query(), std::optional<bool>(true));
}

TEST(ResolverConstantAddress, EveryArchitectureAndFormatRequiresOneAddress) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Target == Arch::X86 || Target == Arch::ARM ? Bitness::Bits32
                                                              : Bitness::Bits64;
      const auto Width = static_cast<uint16_t>(Image.getPointerSize());
      const auto Expected = NdVar::address(0x4000, Width);
      for (NdVar Other :
           {Expected, NdVar::address(0x4010, Width),
            NdVar::scalar(0x4000, Width), NdVar::addressFragment(0x4000, Width),
            NdVar::cst(0x4000, Width), NdVar::reg(24, Width)}) {
        for (bool Reverse : {false, true}) {
          CFGBuilder B;
          const auto Q = Access::seedAddressJoin(
              B, Image, Reverse ? Other : Expected, Reverse ? Expected : Other);
          const auto Result = Access::addressBatch(B, {Q});
          ASSERT_TRUE(Result.Complete);
          const bool Same = Other == Expected;
          EXPECT_EQ(Result.Values, (std::vector<bool>{Same}));
          EXPECT_EQ(Result.Addresses,
                    (std::vector<std::optional<va_t>>{
                        Same ? std::optional<va_t>(0x4000) : std::nullopt}));
          EXPECT_EQ(Access::addressBatch(B, {Q}), Result);
        }
      }
    }
}

TEST(ResolverConstantAddress, WideContainersRetainOnlyTheCompleteGuestPointer) {
  for (Arch Target : {Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Bitness::Bits32;
      for (const NdVar Value :
           {NdVar::address(0x4000, 8), NdVar::address(0x100004000, 8),
            NdVar::scalar(0x4000, 8), NdVar::addressFragment(0x4000, 8),
            NdVar::cst(0x4000, 8), NdVar::reg(24, 8)})
        for (unsigned Offset : {0u, 1u}) {
          SCOPED_TRACE(::testing::Message()
                       << unsigned(Target) << ':' << unsigned(Format) << ':'
                       << unsigned(Value.Provenance) << ':' << Value.Offset
                       << ':' << Offset);
          CFGBuilder B;
          const auto Q = Access::seedAddressJoin(B, Image, Value, Value);
          Access::useWideAddressContainers(B, Offset);
          const auto Result = Access::addressBatch(B, {Q});
          ASSERT_TRUE(Result.Complete);
          const bool Exact = Value == NdVar::address(0x4000, 8) && Offset == 0;
          EXPECT_EQ(Result.Values, (std::vector<bool>{Exact}));
          EXPECT_EQ(Result.Addresses,
                    (std::vector<std::optional<va_t>>{
                        Exact ? std::optional<va_t>(0x4000) : std::nullopt}));
        }
    }
}

TEST(ResolverConstantAddress, ScopedDiscoveryPreservesEveryBudgetBoundary) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Target == Arch::X86 || Target == Arch::ARM ? Bitness::Bits32
                                                              : Bitness::Bits64;
      const auto Width = static_cast<uint16_t>(Image.getPointerSize());
      const auto Expected = NdVar::address(0x4000, Width);
      for (NdVar Other :
           {Expected, NdVar::scalar(0x4000, Width), NdVar::reg(24, Width)})
        for (bool Fold : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Target));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(static_cast<unsigned>(Other.Space));
          SCOPED_TRACE(static_cast<unsigned>(Other.Provenance));
          SCOPED_TRACE(Fold);
          CFGBuilder Warm;
          const auto Q = Access::seedAddressJoin(Warm, Image, Expected, Other);
          Access::Scope Scope(Warm);
          const auto Full =
              Access::addressAtUse(Warm, Image, Q, &Scope, 1000000, Fold);
          ASSERT_TRUE(Full.Complete);
          ASSERT_EQ(Full.Addresses,
                    (std::vector<std::optional<va_t>>{
                        Other == Expected ? std::optional<va_t>(0x4000)
                                          : std::nullopt}));
          const auto State = Scope.State;
          ASSERT_TRUE(State);
          const size_t Work = 1000000 - Full.Remaining;
          ASSERT_LT(Work, 50000u);
          for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
            SCOPED_TRACE(Budget);
            CFGBuilder Cold;
            Access::seedAddressJoin(Cold, Image, Expected, Other);
            EXPECT_EQ(
                Access::addressAtUse(Warm, Image, Q, &Scope, Budget, Fold),
                Access::addressAtUse(Cold, Image, Q, nullptr, Budget, Fold));
          }
          EXPECT_EQ(Scope.State, State);
        }
    }
}

TEST(ResolverConstantAddress, ScopedDiscoveryRechecksRootsAndNewInvocations) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  const auto Q = Access::seedAddressJoin(B, Image, NdVar::address(0x4000, 8),
                                         NdVar::address(0x4000, 8));
  {
    Access::Scope Scope(B);
    ASSERT_EQ(Access::addressAtUse(B, Image, Q, &Scope).Addresses,
              (std::vector<std::optional<va_t>>{0x4000}));
    Access::setAddressUseRoot(B);
    const auto Changed = Access::addressAtUse(B, Image, Q, &Scope);
    EXPECT_EQ(Changed.Addresses,
              (std::vector<std::optional<va_t>>{std::nullopt}));
    Access::clear(B);
    EXPECT_EQ(Changed, Access::addressAtUse(B, Image, Q, nullptr));
  }
  Access::resetRoot(B);
  // Every invocation must authenticate equal-sized instruction changes before
  // a local scope can reuse the graph, including restoring an earlier value.
  for (NdVar Value : {NdVar::address(0x4010, 8), NdVar::scalar(0x4000, 8),
                      NdVar::address(0x4000, 8)}) {
    Access::changeAddressArm(B, Value);
    Access::Scope Scope(B);
    const auto Result = Access::addressAtUse(B, Image, Q, &Scope);
    EXPECT_EQ(Result.Addresses, (std::vector<std::optional<va_t>>{
                                    Value == NdVar::address(0x4000, 8)
                                        ? std::optional<va_t>(0x4000)
                                        : std::nullopt}));
    Access::clear(B);
    EXPECT_EQ(Result, Access::addressAtUse(B, Image, Q, nullptr));
  }
}

TEST(ResolverPEImageBase, ScopedDiscoveryPreservesEveryBudgetBoundary) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  CFGBuilder Warm;
  Access::seedPEBase(Warm, Image);
  Access::Scope Scope(Warm);
  size_t Remaining = 1000000;
  ASSERT_EQ(Access::peBase(Warm, Image, Remaining, &Scope), true);
  const auto State = Scope.State;
  ASSERT_TRUE(State);
  const size_t Work = 1000000 - Remaining;
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seedPEBase(Cold, Image);
    size_t WarmBudget = Budget, ColdBudget = Budget;
    EXPECT_EQ(Access::peBase(Warm, Image, WarmBudget, &Scope),
              Access::peBase(Cold, Image, ColdBudget));
    EXPECT_EQ(WarmBudget, ColdBudget);
  }
  EXPECT_EQ(Scope.State, State);
}

TEST(ResolverConstantAddress, WarmAndColdBudgetsAndGraphChangesAgree) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder Warm;
  auto Seed = [&](CFGBuilder &B) {
    return Access::seedAddressJoin(B, Image, NdVar::address(0x4000, 8),
                                   NdVar::address(0x4000, 8));
  };
  const auto Q = Seed(Warm);
  const auto Full = Access::addressBatch(Warm, {Q});
  ASSERT_TRUE(Full.Complete);
  ASSERT_EQ(Full.Addresses, (std::vector<std::optional<va_t>>{0x4000}));
  const size_t Work = 1000000 - Full.Remaining;
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Seed(Cold);
    const auto Result = Access::addressBatch(Warm, {Q}, Budget);
    EXPECT_EQ(Result, Access::addressBatch(Cold, {Q}, Budget));
    if (Budget < Work)
      for (const auto &Address : Result.Addresses)
        EXPECT_FALSE(Address);
  }
  // Asking for a different output shape cannot reuse a batch with no address.
  EXPECT_TRUE(Access::addressBatch(Warm, {Q}, 1000000, 128, 0, false)
                  .Addresses.empty());
  EXPECT_EQ(Access::addressBatch(Warm, {Q}), Full);
  auto Missing = Q;
  Missing.Candidate = NdVar::address(0x4000, 8);
  Missing.UseAddr = 0x999;
  EXPECT_EQ(Access::addressBatch(Warm, {Missing}).Addresses,
            (std::vector<std::optional<va_t>>{std::nullopt}));
  Access::setPEBaseContext(Warm, false);
  const auto Incomplete = Access::addressBatch(Warm, {Q});
  EXPECT_FALSE(Incomplete.Complete);
  EXPECT_EQ(Incomplete.Addresses,
            (std::vector<std::optional<va_t>>{std::nullopt}));
  Access::setPEBaseContext(Warm, true);
  Access::addAddressUseRoot(Warm);
  const auto Changed = Access::addressBatch(Warm, {Q});
  EXPECT_EQ(Changed.Addresses,
            (std::vector<std::optional<va_t>>{std::nullopt}));
  Access::clear(Warm);
  EXPECT_EQ(Access::addressBatch(Warm, {Q}), Changed);
}

TEST(ResolverConstantAddress, SharedFailureClearsEarlierAddresses) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  auto Q = Access::seedAddressJoin(B, Image, NdVar::address(0x4000, 8),
                                   NdVar::address(0x4000, 8));
  auto Scalar = Q;
  Scalar.Candidate = NdVar::scalar(3, 8);
  Scalar.Relation = Access::Relation::UnsignedFeasibleSet;
  Scalar.UnsignedUpperBound = 4;
  const auto Full = Access::addressBatch(B, {Q, Scalar});
  ASSERT_TRUE(Full.Complete);
  ASSERT_EQ(Full.Values, (std::vector<bool>{true, true}));
  for (size_t Match : {size_t{1}, size_t{2}}) {
    auto Limited = Access::addressBatch(B, {Q, Scalar}, 1000000, 128, Match);
    EXPECT_FALSE(Limited.Complete);
    for (auto Value : Limited.Addresses)
      EXPECT_FALSE(Value);
  }
  const size_t Work = 1000000 - Full.Remaining;
  const auto Short = Access::addressBatch(B, {Q, Scalar}, Work - 1);
  EXPECT_FALSE(Short.Complete);
  for (auto Value : Short.Addresses)
    EXPECT_FALSE(Value);
  EXPECT_EQ(Access::addressBatch(B, {Q, Scalar}), Full);
}

TEST(ResolverConstantAddress, LateLoopDefinitionsReachEveryQuery) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (bool Changes : {false, true}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Bits = Target == Arch::X86 || Target == Arch::ARM ? Bitness::Bits32
                                                              : Bitness::Bits64;
      for (bool Reverse : {false, true}) {
        CFGBuilder B;
        auto Queries = Access::seedAddressCycle(B, Image, Changes);
        if (Reverse)
          std::reverse(Queries.begin(), Queries.end());
        const auto Full = Access::addressBatch(B, Queries);
        ASSERT_EQ(Full.Addresses.size(), 2u);
        for (const auto &Address : Full.Addresses)
          EXPECT_EQ(Address,
                    Changes ? std::nullopt : std::optional<va_t>(0x4000));
        EXPECT_EQ(Access::addressBatch(B, Queries), Full);
        Access::clear(B);
        EXPECT_EQ(Access::addressBatch(B, Queries), Full);
        const auto Shallow = Access::addressBatch(B, Queries, 1000000, 1);
        for (const auto &Address : Shallow.Addresses)
          EXPECT_FALSE(Address);
        EXPECT_EQ(Access::addressBatch(B, Queries), Full);
      }
    }
}

TEST(ResolverDependency, ImplicitCallClobberStaysIncompleteThroughTransports) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (auto Use : {Access::ClobberUse::Raw, Access::ClobberUse::Copy,
                       Access::ClobberUse::Extend, Access::ClobberUse::Slice,
                       Access::ClobberUse::Add, Access::ClobberUse::Partial})
        for (bool Occurrence : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << unsigned(Target) << " " << unsigned(Format) << " "
                       << unsigned(Use) << " " << Occurrence);
          auto Image = image();
          Image.Arch = Target;
          Image.Format = Format;
          Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                           ? Bitness::Bits64
                           : Bitness::Bits32;
          CFGBuilder B;
          auto Q = Access::seedClobberedDependency(B, Image, Use);
          Q.UseDefinedAlternativesAsOccurrenceRoots = Occurrence;
          const auto Answer = Access::batch(B, {Q});
          EXPECT_FALSE(Answer.Complete);
          EXPECT_EQ(Answer.QueryComplete, (std::vector<bool>{false}));
          EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
          EXPECT_GT(Answer.Remaining, 0u);
          EXPECT_EQ(Access::batch(B, {Q}), Answer);
          Access::clear(B);
          EXPECT_EQ(Access::batch(B, {Q}), Answer);
        }
}

TEST(ResolverDependency, KnownProducerStillMatchesBesideAnUnknownInput) {
  for (bool KnownFirst : {false, true})
    for (bool Occurrence : {false, true}) {
      SCOPED_TRACE(::testing::Message() << KnownFirst << " " << Occurrence);
      auto Image = image();
      Image.Bits = Bitness::Bits64;
      Image.Format = BinaryFormat::ELF;
      CFGBuilder B;
      auto Q = Access::seedClobberedDependency(
          B, Image, Access::ClobberUse::Add, true, KnownFirst);
      Q.UseDefinedAlternativesAsOccurrenceRoots = Occurrence;
      const auto Answer = Access::batch(B, {Q});
      EXPECT_TRUE(Answer.Complete);
      EXPECT_EQ(Answer.QueryComplete, (std::vector<bool>{true}));
      EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
    }
}

TEST(ResolverDependency, UnknownInputsDoNotEraseExactTransformIdentity) {
  for (auto Use : {Access::ClobberUse::Copy, Access::ClobberUse::Extend,
                   Access::ClobberUse::Slice, Access::ClobberUse::Add,
                   Access::ClobberUse::Partial}) {
    SCOPED_TRACE(unsigned(Use));
    auto Image = image();
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    CFGBuilder B;
    auto Q = Access::seedClobberedDependency(B, Image, Use);
    Q.Relation = Access::Relation::MustEqual;
    Q.Alternatives = {{Q.Candidate, Q.UseAddr, Q.UseSeq, false}};
    const auto Answer = Access::batch(B, {Q});
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
  }
}

TEST(ResolverDependency, UnresolvedAlternativeCannotCertifyIndependence) {
  for (auto Use : {Access::ClobberUse::Raw, Access::ClobberUse::Copy,
                   Access::ClobberUse::Add, Access::ClobberUse::Partial}) {
    SCOPED_TRACE(unsigned(Use));
    auto Image = image();
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    CFGBuilder B;
    auto Q = Access::seedClobberedDependency(B, Image, Use);
    Q.Alternatives = {{Q.Candidate, Q.UseAddr, Q.UseSeq, false}};
    Q.Candidate = NdVar::address(0x3000, 8);
    const auto Answer = Access::batch(B, {Q});
    EXPECT_FALSE(Answer.Complete);
    EXPECT_EQ(Answer.QueryComplete, (std::vector<bool>{false}));
    EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
  }
}

TEST(ResolverDependency, ClosedCyclesKeepTheirInputsWithoutInventingClobbers) {
  for (bool Clobbered : {false, true})
    for (bool Present : {false, true})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Clobbered << " " << Present << " " << Reverse);
        auto Image = image();
        Image.Bits = Bitness::Bits64;
        Image.Format = BinaryFormat::ELF;
        CFGBuilder B;
        auto Queries = Access::seedPendingCycle(B, Image, false, true);
        if (Clobbered)
          Access::clobberPendingCycle(B, Image);
        for (auto &Q : Queries) {
          Q.Relation = Access::Relation::MayDepend;
          Q.Alternatives = {
              {NdVar::scalar(Present ? 1 : 7, 4), InvalidVA, -1, false}};
        }
        if (Reverse)
          std::reverse(Queries.begin(), Queries.end());
        const auto Answer = Access::batch(B, Queries);
        EXPECT_EQ(Answer.Complete, Present || !Clobbered);
        EXPECT_EQ(Answer.QueryComplete,
                  std::vector<bool>(Queries.size(), Present || !Clobbered));
        EXPECT_EQ(Answer.Values, std::vector<bool>(Queries.size(), Present));
        EXPECT_GT(Answer.Remaining, 0u);
        EXPECT_EQ(Access::batch(B, Queries), Answer);
        Access::clear(B);
        EXPECT_EQ(Access::batch(B, Queries), Answer);
      }
}

TEST(ResolverLoadAddress, OpaqueLoadIdentityDoesNotRequireItsAddressValue) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (auto Kind :
           {Access::LoadCase::Single, Access::LoadCase::StoreBarrier,
            Access::LoadCase::CallBarrier, Access::LoadCase::Ordered,
            Access::LoadCase::Width}) {
        SCOPED_TRACE(static_cast<unsigned>(Target));
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(static_cast<unsigned>(Kind));
        auto Image = image();
        Image.Arch = Target;
        Image.Format = Format;
        Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                         ? Bitness::Bits64
                         : Bitness::Bits32;
        CFGBuilder B;
        const auto Q = Access::seedDemandedLoadAddress(B, Image, Kind);
        const auto Answer = Access::batch(B, {Q}, 1000000, 8);
        ASSERT_TRUE(Answer.Complete);
        EXPECT_EQ(Answer.QueryComplete, (std::vector<bool>{true}));
        EXPECT_EQ(Answer.Values,
                  (std::vector<bool>{Kind == Access::LoadCase::Single}));
        EXPECT_EQ(Access::batch(B, {Q}, 1000000, 8), Answer);
      }
}

TEST(ResolverLoadAddress, ReusedLoadStillRequiresCompleteAddressEquality) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    CFGBuilder B;
    const auto Q =
        Access::seedDemandedLoadAddress(B, Image, Access::LoadCase::Reload);
    const auto Full = Access::batch(B, {Q}, 1000000, 128);
    ASSERT_TRUE(Full.Complete);
    EXPECT_EQ(Full.Values, (std::vector<bool>{true}));
    const auto Shallow = Access::batch(B, {Q}, 1000000, 8);
    EXPECT_FALSE(Shallow.Complete);
    EXPECT_EQ(Shallow.Values, (std::vector<bool>{false}));
    EXPECT_EQ(Shallow.QueryComplete, (std::vector<bool>{false}));
  }
}

TEST(ResolverLoadAddress, ARMELFLiteralStillRequiresItsAddressValue) {
  auto Image = image();
  Image.Arch = Arch::ARM;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits32;
  CFGBuilder B;
  const auto Q =
      Access::seedDemandedLoadAddress(B, Image, Access::LoadCase::Single, 4);
  const auto Shallow = Access::batch(B, {Q}, 1000000, 8);
  EXPECT_FALSE(Shallow.Complete);
  EXPECT_EQ(Shallow.Values, (std::vector<bool>{false}));
  const auto Full = Access::batch(B, {Q}, 1000000, 128);
  ASSERT_TRUE(Full.Complete);
  EXPECT_EQ(Full.Values, (std::vector<bool>{true}));
}

TEST(ResolverGuardPredicates, ReloadCarriesEveryCrossedEdgePredicate) {
  using Kind = Access::ReloadGuardCase;
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                       ? Bitness::Bits64
                       : Bitness::Bits32;
      SCOPED_TRACE(static_cast<unsigned>(Target));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      for (Kind Case : {Kind::Unchanged, Kind::DirectEquality, Kind::Register,
                        Kind::TwoGuards}) {
        SCOPED_TRACE(static_cast<unsigned>(Case));
        CFGBuilder B;
        const auto Q = Access::seedGuardedReload(B, Image, Case);
        const auto Answer =
            Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
        ASSERT_TRUE(Answer.Complete);
        EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
        EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{
                                    Case == Kind::TwoGuards ? 0x78u : 0x40u}));
        EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true),
                  Answer);
        Access::clear(B);
        EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true),
                  Answer);
      }
    }
}

TEST(ResolverGuardPredicates, ReloadCannotBorrowUnrelatedOrStaleConditions) {
  using Kind = Access::ReloadGuardCase;
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    SCOPED_TRACE(static_cast<unsigned>(Target));
    for (Kind Case : {Kind::OtherAddress, Kind::Store, Kind::Call, Kind::Atomic,
                      Kind::OrderedRead, Kind::OrderedReload, Kind::Width,
                      Kind::IndependentRoot, Kind::Bypass, Kind::PointerChange,
                      Kind::Intrinsic, Kind::Opposite, Kind::Signed}) {
      SCOPED_TRACE(static_cast<unsigned>(Case));
      CFGBuilder B;
      const auto Q = Access::seedGuardedReload(B, Image, Case);
      const auto Answer =
          Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
      EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
      EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true), Answer);
    }
  }
}

TEST(ResolverGuardPredicates, StoredFrameValuesKeepEveryCrossedCondition) {
  using Kind = Access::ReloadGuardCase;
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                       ? Bitness::Bits64
                       : Bitness::Bits32;
      SCOPED_TRACE(static_cast<unsigned>(Target));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      for (Kind Case :
           {Kind::Unchanged, Kind::DirectEquality, Kind::TwoGuards}) {
        SCOPED_TRACE(static_cast<unsigned>(Case));
        CFGBuilder B;
        const auto Q = Access::seedGuardedFrameReload(B, Image, Case);
        const auto Answer =
            Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
        ASSERT_TRUE(Answer.Complete);
        EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
        EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{
                                    Case == Kind::TwoGuards ? 0x78u : 0x40u}));
      }
    }
}

TEST(ResolverGuardPredicates, ObservedFrameValuesSurviveDisjointStores) {
  using Kind = Access::ReloadGuardCase;
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool EarlierCall : {false, true})
        for (Kind Case :
             {Kind::Unchanged, Kind::DirectEquality, Kind::TwoGuards}) {
          auto Image = image();
          Image.Arch = Target;
          Image.Format = Format;
          Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                           ? Bitness::Bits64
                           : Bitness::Bits32;
          SCOPED_TRACE(::testing::Message()
                       << unsigned(Target) << ':' << unsigned(Format) << ':'
                       << EarlierCall << ':' << unsigned(Case));
          CFGBuilder B;
          const auto Q =
              Access::seedObservedFrameReload(B, Image, Case, EarlierCall);
          const auto Answer =
              Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
          ASSERT_TRUE(Answer.Complete);
          EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
          EXPECT_EQ(
              Answer.Masks,
              (std::vector<uint64_t>{Case == Kind::TwoGuards ? 0x78u : 0x40u}));
          EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true),
                    Answer);
        }
}

TEST(ResolverGuardPredicates, ObservedFrameValuesRetainEveryMemoryBarrier) {
  using Kind = Access::ReloadGuardCase;
  for (Kind Case : {Kind::OtherAddress, Kind::Store, Kind::Call, Kind::Atomic,
                    Kind::OrderedRead, Kind::OrderedReload, Kind::Width,
                    Kind::IndependentRoot, Kind::Bypass, Kind::PointerChange,
                    Kind::Intrinsic, Kind::Opposite, Kind::Signed}) {
    SCOPED_TRACE(unsigned(Case));
    auto Image = image();
    Image.Bits = Bitness::Bits64;
    CFGBuilder B;
    const auto Q = Access::seedObservedFrameReload(B, Image, Case);
    const auto Answer = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
    EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
    EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true), Answer);
  }
  for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Image = image();
    Image.Bits = Bitness::Bits64;
    CFGBuilder B;
    const auto Q =
        Access::seedObservedFrameReload(B, Image, Kind::DirectEquality);
    Access::changeObservation(B, Mutation);
    const auto Answer = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
    EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
  }
}

TEST(ResolverGuardPredicates, ObservedReadsCannotAuthenticateFrameWriters) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  auto Value = Access::seedObservedFrameReload(
      B, Image, Access::ReloadGuardCase::DirectEquality);
  // This relation shares equality-only predicate mode with writer queries.
  // A change of writer authority must still retire observation-based memos.
  Value.Relation = Access::Relation::UnsignedLessThan;
  Access::Query Auth;
  Auth.Candidate = NdVar::reg(8, Image.getPointerSize());
  Auth.UseAddr = 0x130;
  Auth.UseSeq = 0;
  Auth.Relation = Access::Relation::AuthenticatedFrameMemory;
  Auth.FrameMemorySize = 4;
  Auth.AuthenticatedFrameStoreWriters = {
      {NdVar::tmp(0x8000, 4), 0x100, 0, true}};
  auto StackArgument = Auth;
  StackArgument.Relation = Access::Relation::FrameMemoryMatches;
  StackArgument.Alternatives = {{NdVar::scalar(6, 4), 0x130, 0, false}};
  StackArgument.AlternativeFrameValueOffsets = {0};
  for (const auto &Queries :
       {std::vector<Access::Query>{Value, Auth, StackArgument, Value},
        std::vector<Access::Query>{Value, StackArgument, Auth, Value}}) {
    Access::clear(B);
    const auto Answer =
        Access::batch(B, Queries, 1000000, 0, 0, true, true, true);
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{true, false, false, true}));
    EXPECT_EQ(Access::batch(B, Queries, 1000000, 0, 0, true, true, true),
              Answer);
  }
}

TEST(ResolverGuardPredicates, ObservedLoopsRecheckBeforePublishingTheDomain) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (bool Writes : {false, true}) {
      SCOPED_TRACE(::testing::Message() << unsigned(Target) << ':' << Writes);
      auto Image = image();
      Image.Arch = Target;
      Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                       ? Bitness::Bits64
                       : Bitness::Bits32;
      CFGBuilder B;
      const auto Guarded = Access::seedObservedFrameLoop(B, Image, Writes);
      auto BeforeGuard = Guarded;
      BeforeGuard.Candidate = NdVar::tmp(0x8000, 4);
      BeforeGuard.UseAddr = 0x100;
      BeforeGuard.UseSeq = 1;
      for (const auto &Queries :
           {std::vector<Access::Query>{Guarded, BeforeGuard, Guarded},
            std::vector<Access::Query>{BeforeGuard, Guarded, BeforeGuard}}) {
        Access::clear(B);
        const auto Answer =
            Access::batch(B, Queries, 1000000, 0, 0, true, true, true);
        ASSERT_TRUE(Answer.Complete);
        const bool GuardFirst = Queries.front().UseAddr == Guarded.UseAddr;
        EXPECT_EQ(Answer.Values,
                  (std::vector<bool>{GuardFirst, !GuardFirst, GuardFirst}));
        EXPECT_EQ(Answer.Masks,
                  (std::vector<uint64_t>{GuardFirst ? 0x40u : 0u,
                                         GuardFirst ? 0u : 0x40u,
                                         GuardFirst ? 0x40u : 0u}));
        EXPECT_EQ(Access::batch(B, Queries, 1000000, 0, 0, true, true, true),
                  Answer);
      }
    }
}

TEST(ResolverGuardPredicates, ObservedFrameReadsChargeColdAndWarmWork) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder Warm;
  const auto Q = Access::seedObservedFrameReload(
      Warm, Image, Access::ReloadGuardCase::DirectEquality, true);
  const auto Full = Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Full.Complete);
  EXPECT_EQ(Full.Values, (std::vector<bool>{true}));
  const size_t Work = 1000000 - Full.Remaining;
  ASSERT_GT(Work, 0u);
  for (size_t Limit : {size_t{0}, size_t{1}, Work - 1, Work}) {
    SCOPED_TRACE(Limit);
    CFGBuilder Cold;
    Access::seedObservedFrameReload(
        Cold, Image, Access::ReloadGuardCase::DirectEquality, true);
    const auto Answer = Access::batch(Cold, {Q}, Limit, 0, 0, true, true, true);
    EXPECT_EQ(Access::batch(Warm, {Q}, Limit, 0, 0, true, true, true), Answer);
    EXPECT_EQ(Answer.Complete, Limit == Work);
    if (Limit == Work) {
      EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0x40}));
    } else {
      EXPECT_TRUE(std::none_of(Answer.Values.begin(), Answer.Values.end(),
                               [](bool Value) { return Value; }));
      EXPECT_TRUE(std::all_of(Answer.Masks.begin(), Answer.Masks.end(),
                              [](uint64_t Mask) { return Mask == 0; }));
    }
  }
}

TEST(ResolverGuardPredicates, StoredFrameConditionsNeedTheSameOrdinaryValue) {
  using Kind = Access::ReloadGuardCase;
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    SCOPED_TRACE(static_cast<unsigned>(Target));
    for (Kind Case : {Kind::OtherAddress, Kind::Store, Kind::Call, Kind::Atomic,
                      Kind::OrderedRead, Kind::OrderedReload, Kind::Width,
                      Kind::IndependentRoot, Kind::Bypass, Kind::PointerChange,
                      Kind::Intrinsic, Kind::Opposite, Kind::Signed}) {
      SCOPED_TRACE(static_cast<unsigned>(Case));
      CFGBuilder B;
      const auto Q = Access::seedGuardedFrameReload(B, Image, Case);
      const auto Answer =
          Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
      EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
      EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true), Answer);
    }
    for (bool Guard : {false, true})
      for (bool Atomic : {false, true}) {
        SCOPED_TRACE(Guard);
        SCOPED_TRACE(Atomic);
        CFGBuilder B;
        const auto Q =
            Access::seedGuardedFrameReload(B, Image, Kind::Unchanged);
        Access::changeGuardedFrameRead(B, Guard, Atomic);
        const auto Answer =
            Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
        EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
        EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
      }
  }
}

TEST(ResolverGuardPredicates, StoredFrameModesAndBudgetsAgreeColdAndWarm) {
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  CFGBuilder Warm;
  const auto Q = Access::seedGuardedFrameReload(
      Warm, Image, Access::ReloadGuardCase::Unchanged);
  auto Joined = Q;
  Joined.Relation = Access::Relation::JoinedUnsignedFeasibleSet;
  const auto Modes =
      Access::batch(Warm, {Q, Joined, Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Modes.Complete);
  EXPECT_EQ(Modes.Values, (std::vector<bool>{true, false, true}));
  EXPECT_EQ(Modes.Masks, (std::vector<uint64_t>{0x40, 0, 0x40}));
  const auto Full = Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Full.Complete);
  ASSERT_EQ(Full.Values, (std::vector<bool>{true}));
  const size_t Work = 1000000 - Full.Remaining;
  ASSERT_GT(Work, 0u);
  for (size_t Limit : {size_t{0}, size_t{1}, Work / 2, Work - 1, Work})
    for (uint32_t Depth : {1u, 2u, 4u, 64u}) {
      SCOPED_TRACE(Limit);
      SCOPED_TRACE(Depth);
      CFGBuilder Cold;
      Access::seedGuardedFrameReload(Cold, Image,
                                     Access::ReloadGuardCase::Unchanged);
      const auto Answer =
          Access::batch(Cold, {Q}, Limit, Depth, 0, true, true, true);
      EXPECT_EQ(Access::batch(Warm, {Q}, Limit, Depth, 0, true, true, true),
                Answer);
      if (Limit < Work || Depth < 4) {
        EXPECT_FALSE(Answer.Complete);
        EXPECT_TRUE(std::none_of(Answer.Values.begin(), Answer.Values.end(),
                                 [](bool Value) { return Value; }));
        EXPECT_TRUE(std::all_of(Answer.Masks.begin(), Answer.Masks.end(),
                                [](uint64_t Mask) { return Mask == 0; }));
      }
    }
}

TEST(ResolverGuardPredicates, SegmentedStoresCannotBorrowNumericDisjointness) {
  for (Arch Target : {Arch::X86, Arch::X64})
    for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Target == Arch::X64 ? Bitness::Bits64 : Bitness::Bits32;
      SCOPED_TRACE(static_cast<unsigned>(Target));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      CFGBuilder Warm;
      const auto Q = Access::seedGuardedFrameReload(
          Warm, Image, Access::ReloadGuardCase::Unchanged);
      for (auto Space :
           {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
            NdMemoryAddressSpace::X86GS, NdMemoryAddressSpace::Default}) {
        SCOPED_TRACE(static_cast<unsigned>(Space));
        Access::addDisjointFrameAccess(Warm, Image, Space);
        const auto Answer =
            Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
        ASSERT_TRUE(Answer.Complete);
        const bool Ordinary = Space == NdMemoryAddressSpace::Default;
        EXPECT_EQ(Answer.Values, (std::vector<bool>{Ordinary}));
        EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{Ordinary ? 0x40u : 0u}));
        CFGBuilder Cold;
        Access::seedGuardedFrameReload(Cold, Image,
                                       Access::ReloadGuardCase::Unchanged);
        Access::addDisjointFrameAccess(Cold, Image, Space);
        EXPECT_EQ(Access::batch(Cold, {Q}, 1000000, 0, 0, true, true, true),
                  Answer);
      }
    }
}

TEST(ResolverGuardPredicates, StoredFrameSynchronizationBreaksPriorConditions) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    SCOPED_TRACE(static_cast<unsigned>(Target));
    for (NdOp Opcode : {NdOp::LOAD, NdOp::STORE}) {
      SCOPED_TRACE(static_cast<unsigned>(Opcode));
      const auto Ordered = Opcode == NdOp::LOAD ? NdMemoryOrdering::Acquire
                                                : NdMemoryOrdering::Release;
      CFGBuilder Warm;
      const auto Q = Access::seedGuardedFrameReload(
          Warm, Image, Access::ReloadGuardCase::Unchanged);
      for (auto Ordering :
           {NdMemoryOrdering::None, Ordered, NdMemoryOrdering::None}) {
        SCOPED_TRACE(static_cast<unsigned>(Ordering));
        Access::addDisjointFrameAccess(
            Warm, Image, NdMemoryAddressSpace::Default, Opcode, Ordering);
        const auto Answer =
            Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
        ASSERT_TRUE(Answer.Complete);
        const bool Ordinary = Ordering == NdMemoryOrdering::None;
        EXPECT_EQ(Answer.Values, (std::vector<bool>{Ordinary}));
        EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{Ordinary ? 0x40u : 0u}));
        CFGBuilder Cold;
        Access::seedGuardedFrameReload(Cold, Image,
                                       Access::ReloadGuardCase::Unchanged);
        Access::addDisjointFrameAccess(
            Cold, Image, NdMemoryAddressSpace::Default, Opcode, Ordering);
        EXPECT_EQ(Access::batch(Cold, {Q}, 1000000, 0, 0, true, true, true),
                  Answer);
      }
    }
  }
}

TEST(ResolverGuardPredicates, ReloadConditionsRespectModesAndEvidence) {
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  CFGBuilder Warm;
  const auto Q = Access::seedGuardedReload(Warm, Image,
                                           Access::ReloadGuardCase::Unchanged);
  auto Joined = Q;
  Joined.Relation = Access::Relation::JoinedUnsignedFeasibleSet;
  const auto Modes =
      Access::batch(Warm, {Q, Joined, Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Modes.Complete);
  EXPECT_EQ(Modes.Values, (std::vector<bool>{true, false, true}));
  EXPECT_EQ(Modes.Masks, (std::vector<uint64_t>{0x40, 0, 0x40}));
  const auto Full = Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Full.Complete);
  ASSERT_EQ(Full.Values, (std::vector<bool>{true}));
  const size_t Work = 1000000 - Full.Remaining;
  ASSERT_GT(Work, 0u);
  for (size_t Limit : {size_t{0}, size_t{1}, Work / 2, Work - 1, Work}) {
    SCOPED_TRACE(Limit);
    CFGBuilder Cold;
    Access::seedGuardedReload(Cold, Image, Access::ReloadGuardCase::Unchanged);
    const auto Answer = Access::batch(Cold, {Q}, Limit, 0, 0, true, true, true);
    EXPECT_EQ(Access::batch(Warm, {Q}, Limit, 0, 0, true, true, true), Answer);
    EXPECT_EQ(Answer.Complete, Limit == Work);
    if (Limit == Work) {
      EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0x40}));
    } else {
      EXPECT_TRUE(std::none_of(Answer.Values.begin(), Answer.Values.end(),
                               [](bool Value) { return Value; }));
      EXPECT_TRUE(std::all_of(Answer.Masks.begin(), Answer.Masks.end(),
                              [](uint64_t Mask) { return Mask == 0; }));
    }
  }
}

BinaryImage readonlyLookupImage(Arch Target, BinaryFormat Format) {
  auto Image = image();
  Image.Arch = Target;
  Image.Format = Format;
  Image.Bits = Target == Arch::X64 || Target == Arch::AArch64 ? Bitness::Bits64
                                                              : Bitness::Bits32;
  Segment Data;
  Data.VA = 0x4000;
  Data.Size = Data.FileSz = 4;
  Data.Flags = SegmentFlags::Readable;
  Data.Data = {0, 2, 1, 255};
  Section Section;
  Section.VA = Data.VA;
  Section.Size = Section.FileSz = Data.Size;
  Section.Flags = Data.Flags;
  Image.Segments.push_back(Data);
  Image.Sections.push_back(Section);
  return Image;
}

TEST(ResolverReadonlyLookup, FiniteLoopClosesBeforePublishingTheEnvelope) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(::testing::Message()
                   << unsigned(Target) << ':' << unsigned(Format));
      auto Image = readonlyLookupImage(Target, Format);
      CFGBuilder B;
      const auto Q = Access::seedReadonlyLookup(B, Image);
      const auto Full = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
      ASSERT_TRUE(Full.Complete);
      EXPECT_EQ(Full.Values, (std::vector<bool>{true}));
      EXPECT_EQ(Full.Masks, (std::vector<uint64_t>{7}));
      EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true), Full);
      Access::clear(B);
      EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true), Full);
    }
}

TEST(ResolverReadonlyLookup,
     UnknownInputsPoisonRowsAndClobbersDoNotProveBounds) {
  for (unsigned Variant = 1; Variant != 9; ++Variant) {
    SCOPED_TRACE(Variant);
    auto Image = readonlyLookupImage(Arch::AArch64, BinaryFormat::ELF);
    CFGBuilder B;
    const auto Q = Access::seedReadonlyLookup(B, Image, Variant);
    const auto Answer = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
    EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
  }
}

TEST(ResolverReadonlyLookup, MutableRelocatedAndAmbiguousStorageStaysUnknown) {
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    auto Image = readonlyLookupImage(Arch::AArch64, BinaryFormat::ELF);
    if (Variant == 0)
      Image.Segments.front().Flags =
          SegmentFlags::Readable | SegmentFlags::Writable;
    else if (Variant == 1)
      Image.BaseRelocations.push_back({0x3fff, 10});
    else if (Variant == 2)
      Image.Sections.push_back(Image.Sections.front());
    else
      Image.Segments.front().FileSz = 2;
    CFGBuilder B;
    const auto Q = Access::seedReadonlyLookup(B, Image);
    EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{false}));
  }
}

TEST(ResolverReadonlyLookup, GraphCacheDoesNotRetainChangedImageBytes) {
  auto Image = readonlyLookupImage(Arch::AArch64, BinaryFormat::ELF);
  CFGBuilder B;
  const auto Q = Access::seedReadonlyLookup(B, Image);
  ASSERT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{true}));
  Image.Segments.front().Data[2] = 255;
  EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{false}));
  Image.Segments.front().Data[2] = 1;
  EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{true}));
}

TEST(ResolverReadonlyLookup, ColdAndWarmQueriesChargeIdenticalWork) {
  auto Image = readonlyLookupImage(Arch::AArch64, BinaryFormat::ELF);
  CFGBuilder Warm;
  const auto Q = Access::seedReadonlyLookup(Warm, Image);
  const auto Full = Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  ASSERT_EQ(Full.Values, (std::vector<bool>{true}));
  const size_t Used = 1000000 - Full.Remaining;
  for (size_t Budget : {size_t{0}, size_t{10}, Used / 2, Used - 1, Used}) {
    CFGBuilder Cold;
    Access::seedReadonlyLookup(Cold, Image);
    const auto Answer =
        Access::batch(Warm, {Q}, Budget, 0, 0, true, true, true);
    EXPECT_EQ(Access::batch(Cold, {Q}, Budget, 0, 0, true, true, true), Answer);
    if (Budget < Used)
      EXPECT_TRUE(Answer.Values.empty() || !Answer.Values.front());
    else
      EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
  }
}

TEST(ResolverGuardPredicates, CompoundGuardsPreserveEveryJoinedInput) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    CFGBuilder B;
    const auto Q = Access::seedJoinedGuard(B, Image);
    const auto Answer = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
    ASSERT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
    EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{7}));
    EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true), Answer);
    auto Ordinary = Q;
    Ordinary.Relation = Access::Relation::UnsignedFeasibleSet;
    const std::vector<Access::Query> Mixed{Ordinary, Q, Ordinary, Q};
    const auto Modes = Access::batch(B, Mixed, 1000000, 0, 0, true, true, true);
    ASSERT_TRUE(Modes.Complete);
    EXPECT_EQ(Modes.Values, (std::vector<bool>{false, true, false, true}));
    EXPECT_EQ(Modes.Masks, (std::vector<uint64_t>{0, 7, 0, 7}));
    EXPECT_EQ(Access::batch(B, Mixed, 1000000, 0, 0, true, true, true), Modes);
  }
}

TEST(ResolverGuardPredicates,
     NarrowJoinedGuardsRequireZeroHighBytesOnEveryArm) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Format = Format;
      Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                       ? Bitness::Bits64
                       : Bitness::Bits32;
      SCOPED_TRACE(static_cast<unsigned>(Target));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      for (unsigned Variant : {0u, 1u, 2u, 3u, 4u, 5u}) {
        if ((Variant == 1 || Variant == 2) && Image.getPointerSize() == 4)
          continue;
        SCOPED_TRACE(Variant);
        CFGBuilder B;
        const auto Q = Access::seedJoinedLaneGuard(B, Image, Variant);
        const auto Answer =
            Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
        EXPECT_EQ(Answer.Values, (std::vector<bool>{Variant == 0}));
        EXPECT_EQ(Answer.Masks,
                  (std::vector<uint64_t>{Variant == 0 ? 7u : 0u}));
        if (Variant == 0)
          EXPECT_TRUE(Answer.Complete);
        EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true),
                  Answer);
        Access::clear(B);
        EXPECT_EQ(Access::batch(B, {Q}, 1000000, 0, 0, true, true, true),
                  Answer);
      }
    }
}

TEST(ResolverGuardPredicates, JoinedLaneEvidenceAgreesColdAndWarm) {
  auto Image = image();
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  CFGBuilder Warm;
  const auto Q = Access::seedJoinedLaneGuard(Warm, Image);
  const auto Full = Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Full.Complete);
  ASSERT_EQ(Full.Values, (std::vector<bool>{true}));
  const size_t Work = 1000000 - Full.Remaining;
  ASSERT_GT(Work, 0u);
  for (size_t Limit : {size_t{0}, size_t{1}, Work / 2, Work - 1, Work}) {
    SCOPED_TRACE(Limit);
    CFGBuilder Cold;
    Access::seedJoinedLaneGuard(Cold, Image);
    const auto Answer = Access::batch(Cold, {Q}, Limit, 0, 0, true, true, true);
    EXPECT_EQ(Access::batch(Warm, {Q}, Limit, 0, 0, true, true, true), Answer);
    EXPECT_EQ(Answer.Complete, Limit == Work);
    if (Limit == Work) {
      EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{7}));
    } else {
      EXPECT_TRUE(std::none_of(Answer.Values.begin(), Answer.Values.end(),
                               [](bool Value) { return Value; }));
      EXPECT_TRUE(std::all_of(Answer.Masks.begin(), Answer.Masks.end(),
                              [](uint64_t Mask) { return Mask == 0; }));
    }
  }
}

TEST(ResolverGuardPredicates, LogicalUnionCannotClaimPredecessorOwnership) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    CFGBuilder B;
    const auto Q = Access::seedJoinedGuard(B, Image, 7);
    const auto Answer = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
    ASSERT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
    EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
  }
}

TEST(ResolverGuardPredicates, UnsafePathsCannotBorrowAJoinedRange) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    for (unsigned Variant : {1u, 2u, 3u, 4u, 5u, 6u}) {
      if (Variant == 6 && Image.getPointerSize() == 4)
        continue;
      SCOPED_TRACE(static_cast<unsigned>(Target));
      SCOPED_TRACE(Variant);
      CFGBuilder B;
      const auto Q = Access::seedJoinedGuard(B, Image, Variant);
      const auto Answer =
          Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
      EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
    }
  }
}

TEST(ResolverGuardPredicates, ResourceRefusalCannotPublishAPartialDomain) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder Warm;
  const auto Q = Access::seedJoinedGuard(Warm, Image);
  const auto Full = Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  ASSERT_TRUE(Full.Complete);
  ASSERT_EQ(Full.Values, (std::vector<bool>{true}));
  const size_t Work = 1000000 - Full.Remaining;
  ASSERT_GT(Work, 0u);
  for (size_t Limit : {size_t{0}, size_t{1}, Work / 2, Work - 1, Work}) {
    SCOPED_TRACE(Limit);
    CFGBuilder Cold;
    Access::seedJoinedGuard(Cold, Image);
    const auto Answer = Access::batch(Cold, {Q}, Limit, 0, 0, true, true, true);
    EXPECT_EQ(Access::batch(Warm, {Q}, Limit, 0, 0, true, true, true), Answer);
    EXPECT_EQ(Answer.Complete, Limit == Work);
    if (Limit == Work) {
      EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{7}));
    } else {
      EXPECT_TRUE(std::none_of(Answer.Values.begin(), Answer.Values.end(),
                               [](bool Value) { return Value; }));
      EXPECT_TRUE(std::all_of(Answer.Masks.begin(), Answer.Masks.end(),
                              [](uint64_t Mask) { return Mask == 0; }));
    }
  }
  Access::changeSymbolBudget(Warm);
  const auto Refused =
      Access::batch(Warm, {Q}, 1000000, 0, 0, true, true, true);
  EXPECT_FALSE(Refused.Complete);
  EXPECT_EQ(Refused.Values, (std::vector<bool>{false}));
  EXPECT_EQ(Refused.Masks, (std::vector<uint64_t>{0}));
}

TEST(ResolverFrameModes, CallsDoNotInventI386StackEpochs) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Scalar : {false, true})
        for (unsigned Variant = 0; Variant != 5; ++Variant) {
          SCOPED_TRACE(::testing::Message()
                       << unsigned(Target) << ':' << unsigned(Format) << ':'
                       << Scalar << ':' << Variant);
          auto Image = image();
          Image.Arch = Target;
          Image.Format = Format;
          Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                           ? Bitness::Bits64
                           : Bitness::Bits32;
          CFGBuilder B;
          const auto Q = Access::seedCallStackEpoch(B, Image, Variant, Scalar);
          const bool Expected =
              Variant != 4 && (!Variant || Variant == 3 || Target != Arch::X86);
          const auto Answer = Access::batch(B, {Q});
          ASSERT_TRUE(Answer.Complete);
          EXPECT_EQ(Answer.Values, (std::vector<bool>{Expected}));
          EXPECT_EQ(Access::batch(B, {Q}), Answer);
          Access::clear(B);
          EXPECT_EQ(Access::batch(B, {Q}), Answer);
        }
}

struct NativeStackCaller {
  BinaryImage Image;
  std::set<va_t> Entries;
  va_t Call = 0;
  va_t Use = 0;

  NativeStackCaller(const std::vector<uint8_t> &Callee, bool Restore = false,
                    bool ObserveMemory = false) {
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::COFF;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    Segment Text;
    Text.VA = Image.Entry;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data = {0x55, 0x89, 0xe5, 0x83, 0xec, 0x10};
    if (ObserveMemory)
      Text.Data.insert(Text.Data.end(), {0xc7, 0x04, 0x24, 6, 0, 0, 0});
    Call = Text.VA + Text.Data.size();
    Text.Data.insert(Text.Data.end(), {0xe8, 0, 0, 0, 0});
    writeLE<uint32_t>(Text.Data.data() + Call - Text.VA + 1,
                      uint32_t(Text.VA + 0x100 - (Call + 5)));
    if (Restore)
      Text.Data.insert(Text.Data.end(), {0x8d, 0x65, 0xf0});
    if (ObserveMemory)
      Text.Data.insert(Text.Data.end(), {0x8b, 0x04, 0x24});
    Use = Text.VA + Text.Data.size();
    Text.Data.insert(Text.Data.end(), {0x89, 0xe1, 0x89, 0xec, 0x5d, 0xc3});
    Text.Data.resize(0x100, 0xcc);
    Text.Data.insert(Text.Data.end(), Callee.begin(), Callee.end());
    Text.Size = Text.FileSz = Text.Data.size();
    Image.Segments.push_back(Text);
    Section Code;
    Code.VA = Text.VA;
    Code.Size = Code.FileSz = Text.Size;
    Code.Flags = Text.Flags;
    Code.Data = Text.Data;
    Image.Sections.push_back(Code);
    Entries = {Image.Entry, Image.Entry + 0x100};
    for (const auto Entry : Entries)
      Image.Symbols.push_back(Symbol::makeFunc(Entry));
  }

  LowFunc build(CFGBuilder &Builder) {
    Decoder Dec;
    EXPECT_TRUE(Dec.init(Image));
    Builder.setKnownFuncEntries(&Entries);
    return Builder.buildIntegerFrameProof(Image, Dec, Image.Entry, "caller");
  }
};

TEST(ResolverFrameModes, DisplayEquationDoesNotBecomeAStrictCachedAnswer) {
  // The opaque nested call prevents a native stack proof. Its observed
  // ordinary return still supplies a tentative four-byte display equation.
  NativeStackCaller F({0xff, 0xd0, 0xc2, 4, 0});
  CFGBuilder B;
  ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
  auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
  Q.FrameByteAddend = -4;
  EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{false}));
  B.setAnalysisRecoveryEnabled(true);
  EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{true}));
  B.setAnalysisRecoveryEnabled(false);
  EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{false}));
  B.setAnalysisRecoveryEnabled(true);
  const auto Proof = F.build(B);
  EXPECT_FALSE(Proof.AnalysisOnly);
  EXPECT_TRUE(Proof.hasCompleteLiftCoverage());
}

TEST(ResolverFrameModes, NativeReturnCleanupRequiresTheCurrentCalleeProof) {
  for (unsigned Pop : {0u, 4u, 12u, 65532u})
    for (bool Restore : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Pop << ':' << Restore);
      NativeStackCaller F({0xc2, uint8_t(Pop), uint8_t(Pop >> 8)}, Restore);
      CFGBuilder B;
      ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
      auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
      ASSERT_GE(Q.UseSeq, 0);
      const auto Answer = Access::batch(B, {Q});
      ASSERT_TRUE(Answer.Complete);
      // A nonzero pop changes ESP; explicit restoration supersedes it.
      EXPECT_EQ(Answer.Values, (std::vector<bool>{Restore || Pop == 0}));
      Q.FrameByteAddend = Restore ? 0 : -int64_t(Pop);
      const auto Adjusted = Access::batch(B, {Q});
      EXPECT_TRUE(Adjusted.Complete);
      EXPECT_EQ(Adjusted.Values, (std::vector<bool>{true}));
      EXPECT_EQ(Access::batch(B, {Q}), Adjusted);
      Access::clear(B);
      EXPECT_EQ(Access::batch(B, {Q}), Adjusted);
    }
}

TEST(ResolverFrameModes, IndependentStackProofRetainsCalleeRefusals) {
  const std::vector<std::vector<uint8_t>> Bodies = {
      {0x85, 0xc0, 0x74, 3, 0xc2, 0, 0, 0xc2, 4, 0},
      {0x83, 0xec, 4, 0xc3},
      {0xff, 0xd0, 0xc3},
      {0x89, 0x64, 0x24, 0xfc, 0x8b, 0x64, 0x24, 0xfc, 0xc3},
      {0x5c, 0xc3},
      {0xff, 0xe0},
      {0xcb},
      {0xe8, 0xfb, 0xff, 0xff, 0xff, 0xc3},
      {0x6a, 0, 0x6a, 0, 0x6a, 0, 0x6a, 0, 0xff, 0x15, 0, 0x20, 0x40, 0, 0xc3}};
  for (unsigned I = 0; I != Bodies.size(); ++I) {
    SCOPED_TRACE(I);
    NativeStackCaller F(Bodies[I]);
    if (I + 1 == Bodies.size()) {
      Segment Data;
      Data.VA = 0x402000;
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Data.Data.resize(4);
      Data.Size = Data.FileSz = 4;
      F.Image.Segments.push_back(Data);
      Section Storage;
      Storage.VA = Data.VA;
      Storage.Flags = Data.Flags;
      Storage.Size = Storage.FileSz = Data.Size;
      F.Image.Sections.push_back(Storage);
      Import Imported;
      Imported.Module = "KERNEL32.dll";
      Imported.Name = "RaiseException";
      Imported.IATAddr = Data.VA;
      F.Image.Imports.push_back(Imported);
      ASSERT_TRUE(F.Image.recordImportStorageSlot(
          Data.VA, Imported.Name, 0, ImportStorageEvidence::ImportDirectory));
      const auto Contract =
          RegistrationCallCalleeIndex(F.Image).stackContract(0x401100);
      ASSERT_TRUE(Contract);
      ASSERT_EQ(Contract->StackPopBytes, 0u);
      ASSERT_FALSE(Contract->RequiredImports.empty());
    }
    CFGBuilder B;
    ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
    const auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
    const auto Answer = Access::batch(B, {Q});
    EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
    EXPECT_EQ(Access::batch(B, {Q}), Answer);
  }
}

TEST(ResolverFrameModes, IndependentStackProofBindsTheActualCall) {
  for (unsigned Mutation = 0; Mutation != 12; ++Mutation) {
    SCOPED_TRACE(Mutation);
    NativeStackCaller F({0xc3});
    CFGBuilder B;
    ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
    const auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
    ASSERT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{true}));
    Access::changeNativeStackCall(B, F.Call, Mutation);
    const auto Answer = Access::batch(B, {Q});
    EXPECT_TRUE(std::none_of(Answer.Values.begin(), Answer.Values.end(),
                             [](bool Value) { return Value; }));
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}), Answer);
  }
}

TEST(ResolverFrameModes, IndependentStackProofReplaysCurrentImageAndBudget) {
  NativeStackCaller F({0xc2, 4, 0});
  CFGBuilder B;
  ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
  auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
  Q.FrameByteAddend = -4;
  constexpr size_t Budget = 1000000;
  const auto Answer = Access::batch(B, {Q}, Budget);
  ASSERT_TRUE(Answer.Complete);
  ASSERT_EQ(Answer.Values, (std::vector<bool>{true}));
  const size_t Work = Budget - Answer.Remaining;
  ASSERT_GT(Work, 1u);
  for (size_t Limit : {size_t{0}, size_t{1}, Work - 1, Work}) {
    const auto Warm = Access::batch(B, {Q}, Limit);
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}, Limit), Warm);
    EXPECT_EQ(Warm.Complete, Limit == Work);
    if (Limit == Work)
      EXPECT_EQ(Warm.Values, (std::vector<bool>{true}));
    else
      EXPECT_TRUE(std::none_of(Warm.Values.begin(), Warm.Values.end(),
                               [](bool Value) { return Value; }));
  }
  auto &Bytes = F.Image.Segments.front().Data;
  for (unsigned Pop : {8u, 4u, 8u, 4u}) {
    Bytes[0x101] = uint8_t(Pop);
    const auto Changed = Access::batch(B, {Q}, Budget);
    EXPECT_EQ(Changed.Values, (std::vector<bool>{Pop == 4}));
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}, Budget), Changed);
  }
  for (unsigned Mutation = 0; Mutation != 3; ++Mutation) {
    const auto Original = Bytes;
    if (Mutation == 0)
      Bytes[F.Call - F.Image.Entry] = 0xe9;
    if (Mutation == 1)
      ++Bytes[F.Call - F.Image.Entry + 1];
    if (Mutation == 2)
      F.Image.BaseRelocations.push_back({F.Call + 1, 3});
    const auto Changed = Access::batch(B, {Q}, Budget);
    EXPECT_EQ(Changed.Values, (std::vector<bool>{false}));
    Bytes = Original;
    F.Image.BaseRelocations.clear();
    EXPECT_EQ(Access::batch(B, {Q}, Budget).Values, (std::vector<bool>{true}));
  }
}

TEST(ResolverFrameModes, IndependentStackProofGrantsNoFrameMemoryPreservation) {
  // This callee restores ESP but changes the caller's first outgoing word.
  NativeStackCaller F({0xc7, 0x44, 0x24, 4, 9, 0, 0, 0, 0xc3}, false, true);
  CFGBuilder B;
  ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
  const auto Frame = Access::nativeCallStackEpoch(B, F.Call, F.Use);
  Access::Query Value;
  Value.Candidate = NdVar::reg(getTargetRegInfo(Arch::X86).IntReturnReg, 4);
  Value.UseAddr = F.Use;
  Value.UseSeq = 0;
  Value.Alternatives = {{NdVar::scalar(6, 4), F.Use, 0, false}};
  for (bool Reverse : {false, true}) {
    const auto Queries =
        Reverse ? std::vector{Value, Frame} : std::vector{Frame, Value};
    const auto Answer = Access::batch(B, Queries);
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, Reverse ? (std::vector<bool>{false, true})
                                     : (std::vector<bool>{true, false}));
    EXPECT_EQ(Access::batch(B, Queries), Answer);
  }
}

TEST(ResolverFrameModes, IndependentStackProofDoesNotReenterIntegerProofs) {
  NativeStackCaller F({0xc3});
  CFGBuilder B;
  ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
  const auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
  for (bool Raw : {true, false, true, false}) {
    Access::rawIntegerProofMode(B, Raw);
    const auto Answer = Access::batch(B, {Q});
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{!Raw}));
    EXPECT_EQ(Access::batch(B, {Q}), Answer);
  }
}

struct IndexedStackCaller : NativeStackCaller {
  va_t Dispatch = 0;
  va_t Selector = 0;
  va_t Table = 0;

  explicit IndexedStackCaller(std::vector<uint8_t> Input = {0xba, 0, 0, 0, 0},
                              bool ObserveMemory = false)
      : NativeStackCaller({0xff, 0x24, 0x95, 0x80, 0x11, 0x40, 0}, false,
                          ObserveMemory) {
    auto &Text = Image.Segments[0];
    Selector = Call;
    Text.Data.insert(Text.Data.begin() + Call - Text.VA, Input.begin(),
                     Input.end());
    Call += Input.size();
    Use += Input.size();
    Dispatch = Text.VA + 0x100 + Input.size();
    Table = Text.VA + 0x180;
    writeLE<uint32_t>(Text.Data.data() + Call - Text.VA + 1,
                      uint32_t(Dispatch - (Call + 5)));
    Text.Data.resize(0x190, 0xcc);
    Text.Data[0x160] = 0xc3;
    Text.Data[0x170] = 0xc2;
    Text.Data[0x171] = 4;
    Text.Data[0x172] = 0;
    writeLE<uint32_t>(Text.Data.data() + 0x180, uint32_t(Text.VA + 0x160));
    writeLE<uint32_t>(Text.Data.data() + 0x184, uint32_t(Text.VA + 0x170));
    Text.Size = Text.FileSz = Text.Data.size();
    Image.Sections[0].Size = Image.Sections[0].FileSz = Text.Size;
    Entries = {Image.Entry, Dispatch};
    Image.Symbols.clear();
    for (va_t Entry : Entries)
      Image.Symbols.push_back(Symbol::makeFunc(Entry));
    for (va_t Field : {Dispatch + 3, Table, Table + 4})
      Image.BaseRelocations.push_back(
          {Field, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
    Image.CodePtrRelocSlots = {Table, Table + 4};
  }

  LowBlock prefix(const LowFunc &Function) const {
    for (auto Block : Function.Blocks)
      for (size_t I = 0; I != Block.InstructionBoundaries.size(); ++I) {
        const auto Boundary = Block.InstructionBoundaries[I];
        if (Boundary.Address != Call)
          continue;
        Block.InstructionBoundaries.resize(I + 1);
        Block.Ops.resize(Boundary.FirstOp + Boundary.OpCount);
        Block.EndAddr = Call + Boundary.Size;
        return Block;
      }
    return {};
  }
};

TEST(ResolverFrameModes, IndexedTailStackCleanupBelongsToTheSourceCall) {
  for (unsigned Index : {0u, 1u}) {
    SCOPED_TRACE(Index);
    IndexedStackCaller F({0xba, uint8_t(Index), 0, 0, 0});
    CFGBuilder B;
    const auto Function = F.build(B);
    ASSERT_TRUE(Function.hasCompleteLiftCoverage());
    auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
    Q.FrameByteAddend = -int64_t(Index * 4);
    const auto Answer = Access::batch(B, {Q});
    ASSERT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
    EXPECT_EQ(Access::batch(B, {Q}), Answer);
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}), Answer);
    size_t Work = 0;
    EXPECT_FALSE(getCheckedX86IndependentCalleeStackPop(
        F.Image, F.Dispatch, Work, limits::kMaxRegistrationEHStateWork));
    Work = 0;
    EXPECT_EQ(getCheckedX86IndependentIndexedCallStackPop(
                  F.Image, F.prefix(Function), {}, Work,
                  limits::kMaxRegistrationEHStateWork),
              Index * 4);
  }
}

TEST(ResolverFrameModes, IndexedTailStackRequiresACompleteCurrentScalar) {
  const std::vector<std::vector<uint8_t>> Inputs = {
      {0x31, 0xd2},                    // XOR EDX,EDX
      {0x31, 0xd2, 0x8b, 0xc3},        // GOF-shaped register transport
      {0xba, 1, 0, 0, 0},              // MOV EDX,1
      {0x89, 0xc2},                    // Incoming EAX is unknown.
      {0xb2, 0},                       // Low byte does not define EDX.
      {0x6a, 0, 0x5a},                 // No saved-stack value authority.
      {0x31, 0xd2, 0x8b, 0x10},        // Unknown LOAD overwrites EDX.
      {0xba, 0xff, 0xff, 0xff, 0xff}}; // No wrapping table index.
  for (unsigned I = 0; I != Inputs.size(); ++I) {
    SCOPED_TRACE(I);
    IndexedStackCaller F(Inputs[I]);
    CFGBuilder B;
    const auto Function = F.build(B);
    ASSERT_TRUE(Function.hasCompleteLiftCoverage());
    auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
    Q.FrameByteAddend = I == 2 ? -4 : 0;
    const auto Answer = Access::batch(B, {Q});
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{I < 3}));
    size_t Work = 0;
    EXPECT_EQ(bool(getCheckedX86IndependentIndexedCallStackPop(
                  F.Image, F.prefix(Function), {}, Work,
                  limits::kMaxRegistrationEHStateWork)),
              I < 3);
  }
}

TEST(ResolverFrameModes, IndexedTailStackRechecksTheImageAndExactBudget) {
  IndexedStackCaller F;
  CFGBuilder B;
  const auto Function = F.build(B);
  ASSERT_TRUE(Function.hasCompleteLiftCoverage());
  const auto Prefix = F.prefix(Function);
  auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
  constexpr size_t Budget = 1000000;
  const auto Answer = Access::batch(B, {Q}, Budget);
  ASSERT_TRUE(Answer.Complete);
  ASSERT_EQ(Answer.Values, (std::vector<bool>{true}));
  const size_t Work = Budget - Answer.Remaining;
  for (size_t Limit : {size_t{0}, size_t{1}, Work - 1, Work}) {
    const auto Warm = Access::batch(B, {Q}, Limit);
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}, Limit), Warm);
    EXPECT_EQ(Warm.Complete, Limit == Work);
    if (Limit == Work)
      EXPECT_EQ(Warm.Values, (std::vector<bool>{true}));
    else
      EXPECT_TRUE(std::none_of(Warm.Values.begin(), Warm.Values.end(),
                               [](bool Value) { return Value; }));
  }
  size_t DirectWork = 0;
  ASSERT_EQ(getCheckedX86IndependentIndexedCallStackPop(F.Image, Prefix, {},
                                                        DirectWork, Budget),
            0u);
  for (size_t Limit : {DirectWork - 1, DirectWork}) {
    size_t Used = 0;
    EXPECT_EQ(bool(getCheckedX86IndependentIndexedCallStackPop(
                  F.Image, Prefix, {}, Used, Limit)),
              Limit == DirectWork);
    EXPECT_EQ(Used, Limit);
  }
  const auto Original = F.Image;
  for (unsigned Mutation = 0; Mutation != 12; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto &Bytes = F.Image.Segments[0].Data;
    if (Mutation == 0)
      Bytes[F.Selector - F.Image.Entry + 1] = 1; // Stale source LowIR.
    if (Mutation == 1)
      Bytes[F.Dispatch - F.Image.Entry + 1] = 0x14; // CALL, not tail JMP.
    if (Mutation == 2)
      Bytes[F.Dispatch - F.Image.Entry + 2] = 0xa5; // SIB has no index.
    if (Mutation == 3)
      Bytes[F.Dispatch - F.Image.Entry + 2] = 0xd5; // Wrong scale.
    if (Mutation == 4)
      F.Image.BaseRelocations.erase(F.Image.BaseRelocations.begin());
    if (Mutation == 5)
      F.Image.BaseRelocations.push_back({F.Selector + 1, 3});
    if (Mutation == 6)
      writeLE<uint32_t>(Bytes.data() + 0x180, uint32_t(F.Image.Entry + 0x170));
    if (Mutation == 7)
      F.Image.CodePtrRelocSlots.erase(F.Table);
    if (Mutation == 8)
      F.Image.BaseRelocations.push_back({F.Table + 1, 3});
    if (Mutation == 9)
      Bytes[0x160] = 0xcb; // Far return grants no ordinary cleanup.
    if (Mutation == 10)
      F.Image.Segments[0].Flags =
          F.Image.Segments[0].Flags | SegmentFlags::Writable;
    if (Mutation == 11)
      Bytes[F.Call - F.Image.Entry] = 0xe9;
    const auto Changed = Access::batch(B, {Q}, Budget);
    EXPECT_EQ(Changed.Values, (std::vector<bool>{false}));
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}, Budget), Changed);
    F.Image = Original;
    EXPECT_EQ(Access::batch(B, {Q}, Budget).Values, (std::vector<bool>{true}));
  }
  size_t Used = 0;
  EXPECT_FALSE(getCheckedX86IndependentIndexedCallStackPop(
      F.Image, Prefix, {F.Selector}, Used, Budget));
}

TEST(ResolverFrameModes, IndexedTailStackGrantsNoMemoryOrGlobalCalleeFact) {
  IndexedStackCaller F({0x31, 0xd2}, true);
  auto &Bytes = F.Image.Segments[0].Data;
  const std::vector<uint8_t> WritesCaller = {0xc7, 0x44, 0x24, 4,   9,
                                             0,    0,    0,    0xc3};
  std::copy(WritesCaller.begin(), WritesCaller.end(), Bytes.begin() + 0x160);
  CFGBuilder B;
  ASSERT_TRUE(F.build(B).hasCompleteLiftCoverage());
  const auto Frame = Access::nativeCallStackEpoch(B, F.Call, F.Use);
  Access::Query Value;
  Value.Candidate = NdVar::reg(getTargetRegInfo(Arch::X86).IntReturnReg, 4);
  Value.UseAddr = F.Use;
  Value.UseSeq = Frame.UseSeq;
  Value.Relation = Access::Relation::MustEqual;
  Value.Alternatives = {{NdVar::scalar(6, 4), 0, 0, false}};
  for (bool Reverse : {false, true}) {
    const auto Answer = Access::batch(B, Reverse ? std::vector{Value, Frame}
                                                 : std::vector{Frame, Value});
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (Reverse ? std::vector<bool>{false, true}
                                      : std::vector<bool>{true, false}));
  }
  size_t Work = 0;
  RegistrationCallCalleeIndex Index(F.Image, &Work);
  EXPECT_FALSE(Index.stackContract(F.Dispatch));
  for (bool Raw : {true, false, true, false}) {
    Access::rawIntegerProofMode(B, Raw);
    EXPECT_EQ(Access::batch(B, {Frame}).Values, (std::vector<bool>{!Raw}));
  }
}

TEST(ResolverFrameModes, IndexedTailStackRejectsChangedSourceOccurrences) {
  for (unsigned Mutation = 0; Mutation != 12; ++Mutation) {
    SCOPED_TRACE(Mutation);
    IndexedStackCaller F;
    CFGBuilder B;
    const auto Function = F.build(B);
    ASSERT_TRUE(Function.hasCompleteLiftCoverage());
    const auto Q = Access::nativeCallStackEpoch(B, F.Call, F.Use);
    Access::changeNativeStackCall(B, F.Call, Mutation);
    EXPECT_EQ(Access::batch(B, {Q}).Values, (std::vector<bool>{false}));
    auto Prefix = F.prefix(Function);
    if (Mutation == 0)
      Prefix.InstructionBoundaries.front().Size = 0;
    if (Mutation == 1)
      ++Prefix.InstructionBoundaries.front().OpCount;
    if (Mutation == 2)
      ++Prefix.InstructionBoundaries.back().FirstOp;
    if (Mutation == 3)
      Prefix.InstructionBoundaries.back().ControlFlags |=
          LowInstructionControlFlag::Conditional;
    if (Mutation == 4)
      Prefix.Ops.back().ConsumesX87Argument = true;
    if (Mutation == 5)
      Prefix.Ops.back().Seq = 1;
    if (Mutation == 6)
      ++Prefix.Ops.front().Output.Size;
    if (Mutation == 7)
      Prefix.Ops.back().Inputs[0].Offset += 1;
    if (Mutation == 8)
      ++Prefix.StartAddr;
    if (Mutation == 9)
      ++Prefix.EndAddr;
    if (Mutation == 10)
      Prefix.InstructionBoundaries.back().Immediate.reset();
    if (Mutation == 11)
      Prefix.InstructionBoundaries.back().TargetMode =
          LowInstructionTargetMode::ARM;
    size_t Work = 0;
    EXPECT_FALSE(getCheckedX86IndependentIndexedCallStackPop(
        F.Image, Prefix, {}, Work, limits::kMaxRegistrationEHStateWork));
  }
}

TEST(ResolverFrameModes, ImportedCopyStackReceiptRequiresExactNativeCall) {
  for (bool Scalar : {false, true})
    for (unsigned Variant = 0; Variant != 19; ++Variant) {
      SCOPED_TRACE(::testing::Message() << Scalar << ':' << Variant);
      auto Image = image();
      CFGBuilder B;
      const auto Q =
          Access::seedImportedCopyStackEpoch(B, Image, Scalar, Variant);
      const auto Answer = Access::batch(B, {Q});
      EXPECT_EQ(Answer.Values, (std::vector<bool>{Variant < 2}));
      if (Variant < 2)
        EXPECT_TRUE(Answer.Complete);
      EXPECT_EQ(Access::batch(B, {Q}), Answer);
      Access::clear(B);
      EXPECT_EQ(Access::batch(B, {Q}), Answer);
      if (Variant >= 2)
        continue;
      const size_t Work = 1000000 - Answer.Remaining;
      ASSERT_GT(Work, 1u);
      for (size_t Limit : {size_t{1}, Work - 1, Work}) {
        auto ColdImage = image();
        CFGBuilder Cold;
        const auto ColdQ = Access::seedImportedCopyStackEpoch(Cold, ColdImage,
                                                              Scalar, Variant);
        const auto Bounded = Access::batch(Cold, {ColdQ}, Limit);
        EXPECT_EQ(Access::batch(B, {Q}, Limit), Bounded);
        EXPECT_EQ(Bounded.Complete, Limit == Work);
        if (Limit == Work)
          EXPECT_EQ(Bounded.Values, (std::vector<bool>{true}));
        else
          EXPECT_TRUE(std::none_of(Bounded.Values.begin(), Bounded.Values.end(),
                                   [](bool Value) { return Value; }));
      }
    }
}

TEST(ResolverFrameModes, ValueModesDoNotRebuildIndependentFrameProofs) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  CFGBuilder B;
  const auto Q = Access::seedFrameModeChain(B, Image, 40);
  std::vector<Access::Query> Queries(16, Q);
  constexpr size_t Budget = 1000000;
  const auto Uniform = Access::batch(B, Queries, Budget);
  ASSERT_TRUE(Uniform.Complete);
  ASSERT_EQ(Uniform.Values, std::vector<bool>(Queries.size(), true));
  const size_t UniformWork = Budget - Uniform.Remaining;
  for (size_t I = 0; I < Queries.size(); ++I) {
    Queries[I].UseDefinedAlternativesAsOccurrenceRoots = I & 1;
    Queries[I].AllowPrivateFrameMemoryAcrossCalls = I & 2;
    Queries[I].FoldScalarConstantOps = I & 4;
  }
  const auto Mixed = Access::batch(B, Queries, Budget);
  ASSERT_TRUE(Mixed.Complete);
  EXPECT_EQ(Mixed.Values, Uniform.Values);
  EXPECT_LT(Budget - Mixed.Remaining, UniformWork * 2);
  Access::clear(B);
  const auto Bounded = Access::batch(B, Queries, UniformWork * 2);
  EXPECT_TRUE(Bounded.Complete);
  EXPECT_EQ(Bounded.Values, Uniform.Values);
}

TEST(ResolverFrameModes, IncompleteFrameProofIsRetiredBeforeNextQuery) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  const auto Deep = Access::seedFrameModeChain(B, Image, 80);
  auto Entry = Deep;
  Entry.UseAddr = 0x100;
  Entry.UseDefinedAlternativesAsOccurrenceRoots = true;
  Entry.AllowPrivateFrameMemoryAcrossCalls = true;
  Entry.FoldScalarConstantOps = true;
  const auto Answer = Access::batch(B, {Deep, Entry}, 1000000, 16);
  EXPECT_FALSE(Answer.Complete);
  EXPECT_EQ(Answer.Values, (std::vector<bool>{false, true}));
  EXPECT_EQ(Answer.QueryComplete, (std::vector<bool>{false, true}));
}

TEST(ResolverFrameModes, ChangedStackLaneCannotBorrowAnEarlierFrameIdentity) {
  for (Arch Target : {Arch::X86, Arch::X64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
    CFGBuilder B;
    const auto After = Access::seedFrameModeChain(B, Image, 40);
    Access::clobberFrameLane(B, Image, 0x114);
    auto Before = After;
    Before.UseAddr = 0x100;
    auto ChangedMode = After;
    ChangedMode.UseDefinedAlternativesAsOccurrenceRoots = true;
    ChangedMode.AllowPrivateFrameMemoryAcrossCalls = true;
    ChangedMode.FoldScalarConstantOps = true;
    const auto Answer = Access::batch(B, {Before, ChangedMode, Before});
    EXPECT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{true, false, true}));
  }
}

TEST(ResolverFrameModes, UnsignedValueQueriesKeepTheirMasksAndFrameIdentity) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  const auto Frame = Access::seedFrameModeChain(B, Image, 40);
  auto Numeric = Frame;
  Numeric.Candidate = NdVar::reg(0, 8);
  Numeric.Relation = Access::Relation::UnsignedFeasibleSet;
  Numeric.UnsignedUpperBound = 8;
  Numeric.Alternatives.clear();
  const auto Answer = Access::batch(B, {Frame, Numeric, Frame, Numeric},
                                    1000000, 0, 0, true, true, true);
  EXPECT_TRUE(Answer.Complete);
  EXPECT_EQ(Answer.Values, (std::vector<bool>{true, true, true, true}));
  EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0, 128, 0, 128}));
}

TEST(ResolverLocalAddress, UnrelatedArithmeticDoesNotMultiplyAddressQueries) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  auto Work = [&](unsigned Noise) {
    CFGBuilder B;
    auto Info = Access::seedLocalLoadRole(B, Image, Noise);
    constexpr size_t Limit = 100000000;
    size_t Budget = Limit;
    bool Complete = false;
    EXPECT_TRUE(Access::proveLoadRole(B, Info, Budget, Complete));
    EXPECT_TRUE(Complete);
    EXPECT_NE(Info.LoadRoles.front().AddressIndex.Value.Size, 0u);
    return Limit - Budget;
  };
  const size_t Small = Work(64);
  const size_t Large = Work(256);
  EXPECT_LT(Large, Small * 5);
}

TEST(ResolverLocalAddress, FullDiscoverySurvivesMissingOrFailedLocalProof) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  for (unsigned Variant : {1u, 2u}) {
    SCOPED_TRACE(Variant);
    CFGBuilder B;
    auto Info = Access::seedLocalLoadRole(B, Image, 4, Variant);
    size_t Budget = 1000000;
    bool Complete = false;
    EXPECT_TRUE(Access::proveLoadRole(B, Info, Budget, Complete));
    EXPECT_TRUE(Complete);
  }
}

TEST(ResolverLocalAddress, ClobberedProducerCannotAuthenticateTheLoad) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  auto Info = Access::seedLocalLoadRole(B, Image, 4, 3);
  const auto Original = Info.LoadRoles;
  size_t Budget = 1000000;
  bool Complete = false;
  EXPECT_FALSE(Access::proveLoadRole(B, Info, Budget, Complete));
  EXPECT_TRUE(Complete);
  EXPECT_EQ(Info.LoadRoles, Original);
}

TEST(ResolverLocalAddress, EveryBudgetBoundaryKeepsPublicationTransactional) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  auto Info = Access::seedLocalLoadRole(B, Image, 2);
  const auto OriginalInfo = Info;
  const auto Original = Info.LoadRoles;
  size_t Budget = 1000000;
  bool Complete = false;
  ASSERT_TRUE(Access::proveLoadRole(B, Info, Budget, Complete));
  ASSERT_TRUE(Complete);
  const size_t Work = 1000000 - Budget;
  ASSERT_LT(Work, 50000u);
  for (size_t Limit = 0; Limit <= Work; ++Limit) {
    CFGBuilder Cold;
    auto Candidate = Access::seedLocalLoadRole(Cold, Image, 2);
    size_t Remaining = Limit;
    bool Done = false;
    const bool Valid = Access::proveLoadRole(Cold, Candidate, Remaining, Done);
    auto WarmCandidate = OriginalInfo;
    size_t WarmRemaining = Limit;
    bool WarmDone = false;
    EXPECT_EQ(Access::proveLoadRole(B, WarmCandidate, WarmRemaining, WarmDone),
              Valid);
    EXPECT_EQ(WarmRemaining, Remaining);
    EXPECT_EQ(WarmDone, Done);
    EXPECT_EQ(WarmCandidate.LoadRoles, Candidate.LoadRoles);
    if (Limit == Work) {
      EXPECT_TRUE(Valid);
      EXPECT_TRUE(Done);
    } else {
      EXPECT_FALSE(Valid);
      EXPECT_FALSE(Done);
      EXPECT_EQ(Candidate.LoadRoles, Original);
    }
  }
}

TEST(ResolverGuardPredicates, NarrowIndexRequiresAnUninterruptedProducer) {
  auto Image = image();
  Image.Arch = Arch::AArch64;
  for (unsigned Variant = 0; Variant != 5; ++Variant) {
    SCOPED_TRACE(Variant);
    CFGBuilder B;
    const auto Use = Access::seedPredecessorLane(B, Image, 4);
    Access::narrowProducer(B, Variant);
    const auto Result = Access::narrowIndex(B, Use, 100000);
    ASSERT_TRUE(Result.Complete);
    EXPECT_EQ(Result.Values, (std::vector<bool>{Variant == 0}));
    EXPECT_EQ(Access::narrowIndex(B, Use, 100000), Result);
    const auto Exhausted = Access::narrowIndex(B, Use, 1);
    EXPECT_FALSE(Exhausted.Complete);
    EXPECT_EQ(Exhausted.Values, (std::vector<bool>{false}));
  }
}

TEST(ResolverGuardPredicates, UnrelatedBranchesDoNotConsumeGuardSyntaxBudget) {
  auto Image = image();
  Image.Arch = Arch::AArch64;
  for (unsigned Count : {2u, 5000u}) {
    SCOPED_TRACE(Count);
    CFGBuilder B;
    const auto Result =
        Access::guardAfterUnrelatedBranches(B, Image, Count, 20000000);
    EXPECT_TRUE(Result.Complete);
    EXPECT_EQ(Result.Values, (std::vector<bool>{true}));
    EXPECT_EQ(Result.Masks, (std::vector<uint64_t>{26}));
  }
}

TEST(ResolverConditionQueryCache, ReusesGraphAndPaysEveryColdBudgetBoundary) {
  const auto Image = image();
  CFGBuilder Warm;
  Access::seedCondition(Warm, Image);
  const auto First = Access::conditions(Warm);
  ASSERT_TRUE(First.Complete);
  ASSERT_EQ(First.Values, (std::vector<std::optional<bool>>{true}));
  const auto Token = Access::token(Warm);
  ASSERT_TRUE(Token);
  EXPECT_EQ(Access::conditions(Warm), First);
  EXPECT_EQ(Access::token(Warm), Token);

  const size_t Work = 1000000 - First.Remaining;
  ASSERT_LT(Work, 50000u);
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seedCondition(Cold, Image);
    EXPECT_EQ(Access::conditions(Warm, Budget),
              Access::conditions(Cold, Budget));
  }
}

TEST(ResolverConditionQueryCache, BindsLoadAndOrderedQueries) {
  const auto Image = image();
  CFGBuilder B;
  Access::seedCondition(B, Image);
  const std::vector<va_t> Branches{0x100, InvalidVA, 0x102, 0x100};
  for (va_t Load : {va_t{0x102}, va_t{0x101}, va_t{0x100}, InvalidVA}) {
    const auto First = Access::conditions(B, 1000000, Load, Branches);
    EXPECT_EQ(First.Complete, Load != InvalidVA);
    EXPECT_EQ(Access::conditions(B, 1000000, Load, Branches), First);
    CFGBuilder Cold;
    Access::seedCondition(Cold, Image);
    EXPECT_EQ(Access::conditions(Cold, 1000000, Load, Branches), First);
    if (Load == 0x101 || Load == 0x102)
      EXPECT_EQ(First.Values,
                (std::vector<std::optional<bool>>{
                    Load == 0x102, std::nullopt, std::nullopt, Load == 0x102}));
    else
      EXPECT_EQ(First.Values,
                std::vector<std::optional<bool>>(Branches.size()));
  }
  const std::vector<va_t> Reversed{0x102, 0x100};
  EXPECT_EQ(Access::conditions(B, 1000000, 0x102, Reversed).Values,
            (std::vector<std::optional<bool>>{std::nullopt, true}));
}

TEST(ResolverConditionQueryCache, RevalidatesRootsBackedgesAndBranchOperands) {
  const auto Image = image();
  for (auto Mutate :
       {Access::addBackedge, Access::changeRoot, Access::changeConditionalRoot,
        Access::reverseCondition}) {
    CFGBuilder B;
    Access::seedCondition(B, Image);
    ASSERT_TRUE(Access::conditions(B).Complete);
    const auto Before = Access::token(B);
    Mutate(B);
    const auto Warm = Access::conditions(B);
    EXPECT_NE(Access::token(B), Before);
    Access::clear(B);
    EXPECT_EQ(Access::conditions(B), Warm);
    EXPECT_TRUE(Warm.Complete);
  }
}

TEST(ResolverConditionQueryCache, OwnsCertifiedEdgesAndRevalidatesStorage) {
  const auto Image = image();
  CFGBuilder B;
  Access::seedCondition(B, Image);
  std::map<va_t, std::vector<va_t>> Edges{{0x100, {0x102}}};
  const auto First = Access::conditions(B, 1000000, 0x102, {0x100}, &Edges);
  ASSERT_TRUE(First.Complete);
  const auto Original = Access::token(B);
  ASSERT_TRUE(Original);
  Edges.at(0x100).front() = 0x103;
  const auto Changed = Access::conditions(B, 1000000, 0x102, {0x100}, &Edges);
  EXPECT_NE(Access::token(B), Original);
  Access::clear(B);
  EXPECT_EQ(Access::conditions(B, 1000000, 0x102, {0x100}, &Edges), Changed);
  Edges.at(0x100).front() = 0x102;
  EXPECT_EQ(Access::conditions(B, 1000000, 0x102, {0x100}, &Edges), First);
  Edges.clear();
  for (auto Mutate : {Access::changeOwnerRange, Access::changeOwnerTargets,
                      Access::explicitOwnerRange}) {
    CFGBuilder Owner;
    Access::seedCondition(Owner, Image);
    Access::addOwner(Owner);
    ASSERT_TRUE(Access::conditions(Owner).Complete);
    const auto Before = Access::token(Owner);
    Mutate(Owner);
    const auto Warm = Access::conditions(Owner);
    EXPECT_NE(Access::token(Owner), Before);
    Access::clear(Owner);
    EXPECT_EQ(Access::conditions(Owner), Warm);
  }
}

TEST(ResolverConditionQueryCache, SharesExactGraphWithValueQueries) {
  const auto Image = image();
  CFGBuilder B;
  Access::seedCondition(B, Image);
  const auto Condition = Access::conditions(B);
  ASSERT_TRUE(Condition.Complete);
  const auto Graph = Access::token(B);
  ASSERT_TRUE(Graph);
  const auto Value = Access::query(B);
  EXPECT_EQ(Access::token(B), Graph);
  EXPECT_EQ(Access::conditions(B), Condition);
  EXPECT_EQ(Access::query(B), Value);
  Access::clear(B);
  EXPECT_EQ(Access::query(B), Value);
  EXPECT_EQ(Access::conditions(B), Condition);
}

TEST(ResolverConditionQueryCache,
     MatchesIndependentWalkOnCyclicMultiEntryGraphs) {
  const auto Image = image();
  // This oracle works on integer edges, independently of the production
  // snapshot/graph owner and cache. Include loops, irreducible regions,
  // disconnected nodes and exits outside the graph.
  uint32_t State = 0x918fa32b;
  for (unsigned Case = 0; Case < 128; ++Case) {
    SCOPED_TRACE(Case);
    std::vector<std::array<int, 2>> Edges(6);
    for (auto &Edge : Edges)
      for (int &Target : Edge) {
        State = State * 1664525u + 1013904223u;
        Target = (State >> 16) % 7;
      }
    // A decoded conditional branch's other edge is the next instruction.
    for (size_t I = 0; I < Edges.size(); ++I)
      Edges[I][1] = I + 1;
    std::vector<int> Roots{0};
    if (Case % 3 == 0)
      Roots.push_back(3);
    auto Reaches = [&](std::vector<int> Work, int Target, int Excluded) {
      std::set<int> Seen;
      while (!Work.empty()) {
        const int Node = Work.back();
        Work.pop_back();
        if (Node == Excluded || Node < 0 || Node >= int(Edges.size()) ||
            !Seen.insert(Node).second)
          continue;
        if (Node == Target)
          return true;
        if (Node + 1 != int(Edges.size()))
          Work.insert(Work.end(), Edges[Node].begin(), Edges[Node].end());
      }
      return false;
    };
    CFGBuilder B;
    Access::seedControlGraph(B, Image, Edges, Roots);
    std::vector<va_t> Branches;
    for (size_t I = 0; I < Edges.size(); ++I)
      Branches.push_back(Access::nodeAddress(I));
    for (int Load = 0; Load < int(Edges.size()); ++Load) {
      SCOPED_TRACE(Load);
      std::vector<std::optional<bool>> Expected(Edges.size());
      for (int Guard = 0; Guard + 1 < int(Edges.size()); ++Guard) {
        if (!Reaches(Roots, Load, -1) || Guard == Load ||
            Reaches(Roots, Load, Guard))
          continue;
        const bool True = Reaches({Edges[Guard][0]}, Load, Guard);
        const bool False = Reaches({Edges[Guard][1]}, Load, Guard);
        if (True != False)
          Expected[Guard] = True;
      }
      const auto Answer =
          Access::conditions(B, 1000000, Access::nodeAddress(Load), Branches);
      ASSERT_TRUE(Answer.Complete);
      EXPECT_EQ(Answer.Values, Expected);
      EXPECT_EQ(
          Access::conditions(B, 1000000, Access::nodeAddress(Load), Branches),
          Answer);
    }
  }
}

TEST(ResolverConditionQueryCache, ManyControllingBranchesShareGraphAnalysis) {
  const auto Image = image();
  constexpr int Count = 2048;
  std::vector<std::array<int, 2>> Edges(Count);
  std::vector<va_t> Branches;
  for (int I = 0; I < Count; ++I) {
    Edges[I] = {Count, I + 1};
    Branches.push_back(Access::nodeAddress(I));
  }
  for (const std::vector<int> Roots :
       {std::vector<int>{0}, std::vector<int>{0, Count / 2}}) {
    CFGBuilder B;
    Access::seedControlGraph(B, Image, Edges, Roots);
    const auto Result = Access::conditions(
        B, 10000000, Access::nodeAddress(Count - 1), Branches);
    ASSERT_TRUE(Result.Complete);
    ASSERT_EQ(Result.Values.size(), Count);
    for (int I = 0; I < Count; ++I) {
      const std::optional<bool> Expected = I >= Roots.back() && I + 1 < Count
                                               ? std::optional<bool>{false}
                                               : std::nullopt;
      EXPECT_EQ(Result.Values[I], Expected) << I;
    }
    EXPECT_EQ(Access::conditions(B, 10000000, Access::nodeAddress(Count - 1),
                                 Branches),
              Result);
  }
}

TEST(ResolverGraphCache, ReusesFrozenGraphAndPaysEveryColdBudgetBoundary) {
  const auto Image = image();
  CFGBuilder Warm;
  Access::seed(Warm, Image);
  const auto First = Access::query(Warm);
  ASSERT_EQ(First.Values, (std::vector<bool>{true}));
  ASSERT_TRUE(First.Complete);
  const auto Token = Access::token(Warm);
  ASSERT_TRUE(Token);
  EXPECT_EQ(Access::query(Warm), First);
  EXPECT_EQ(Access::token(Warm), Token);

  const size_t Work = 1000000 - First.Remaining;
  ASSERT_LT(Work, 50000u);
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seed(Cold, Image);
    EXPECT_EQ(Access::query(Warm, Budget), Access::query(Cold, Budget));
  }
}

TEST(ResolverGraphCache, EqualCountsDoNotHideBackedgesRootsOrChangedOps) {
  const auto Image = image();
  for (auto Mutate : {Access::changeValue, Access::addBackedge,
                      Access::changeRoot, Access::changeConditionalRoot}) {
    CFGBuilder B;
    Access::seed(B, Image);
    ASSERT_TRUE(Access::query(B).Complete);
    const auto Before = Access::token(B);
    Mutate(B);
    const auto After = Access::query(B);
    EXPECT_NE(Access::token(B), Before);
    expectColdAnswer(B, After);
  }
}

TEST(ResolverGraphCache, DisorderedAndRepeatedPointsKeepOnlyUniqueUses) {
  auto Image = image();
  CFGBuilder B;
  auto Q = Access::seedPredecessorLane(B, Image, 80);
  std::vector<Access::Query> Queries;
  for (int Seq : {0, 1, 2, 3}) {
    Q.UseSeq = Seq;
    Queries.push_back(Q);
  }
  auto Check = [&](std::initializer_list<int> Sequences,
                   std::vector<bool> Expected) {
    Access::setUseSequences(B, Q.UseAddr, Sequences);
    const auto A = Access::batch(B, Queries, 1000000, 128);
    EXPECT_EQ(A.Values, Expected);
    EXPECT_EQ(Access::batch(B, Queries, 1000000, 128), A);
  };
  Check({0, 1, 2}, {true, true, true, false});
  Check({2, 0, 1}, {true, true, true, false});
  Check({2, 0, 2, 1, 2}, {true, true, false, false});
  Check({0, 0, 1, 1, 2}, {false, false, true, false});
  Check({0, 1, 2}, {true, true, true, false});
}

TEST(ResolverGraphCache, RepeatedPointQueriesRetireChangedSequences) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    auto Image = image();
    Image.Bits = Bitness::Bits64;
    Image.Format = Format;
    constexpr unsigned Length = 80;
    constexpr size_t Budget = 1000000;
    CFGBuilder Warm;
    const auto Q = Access::seedPredecessorLane(Warm, Image, Length);
    std::vector<Access::Query> Queries;
    for (unsigned I = 0; I < 144; ++I) {
      auto Current = Q;
      Current.UseSeq = I < 128 ? 0 : 1;
      Current.Alternatives.front().Value = NdVar::cst(I % 5 ? 7 : 8, 8);
      Queries.push_back(Current);
    }
    for (int Sequence : {0, 1}) {
      Access::changeUseSequence(Warm, Q.UseAddr, Sequence);
      const auto Full = Access::batch(Warm, Queries, Budget, 128);
      ASSERT_TRUE(Full.Complete);
      ASSERT_EQ(Full.Values.size(), Queries.size());
      for (size_t I = 0; I < Queries.size(); ++I)
        EXPECT_EQ(Full.Values[I], Queries[I].UseSeq == Sequence && I % 5 != 0);
      const size_t Work = Budget - Full.Remaining;
      ASSERT_GT(Work, 0u);
      for (size_t Limit : {size_t{0}, Work - 1, Work, Work + 1, Budget}) {
        CFGBuilder Cold;
        Access::seedPredecessorLane(Cold, Image, Length);
        Access::changeUseSequence(Cold, Q.UseAddr, Sequence);
        EXPECT_EQ(Access::batch(Warm, Queries, Limit, 128),
                  Access::batch(Cold, Queries, Limit, 128));
      }
    }
  }
}

TEST(ResolverGraphCache, MemoryScansKeepExactWritersBarriersAndBudgets) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Target;
      Image.Bits = Target == Arch::X86 || Target == Arch::ARM ? Bitness::Bits32
                                                              : Bitness::Bits64;
      Image.Format = Format;
      SCOPED_TRACE(::testing::Message() << static_cast<unsigned>(Target) << ':'
                                        << static_cast<unsigned>(Format));
      constexpr size_t Budget = 1000000;
      CFGBuilder Warm;
      auto Queries = Access::seedLongMemoryScan(Warm, Image);
      const auto First = Access::batch(Warm, Queries, Budget, 128);
      ASSERT_TRUE(First.Complete);
      ASSERT_EQ(First.Values, (std::vector<bool>{true, true}));
      // A claimed memcpy at a pure COPY is malformed. It must still be
      // visited after the ordinary memory scan has already been cached.
      Queries[1].AuthenticatedFrameMemcpyWriters = {
          {NdVar::scalar(11, 4), 0x100, 34, false}};
      const auto Malformed = Access::batch(Warm, Queries, Budget, 128);
      ASSERT_TRUE(Malformed.Complete);
      ASSERT_EQ(Malformed.Values, (std::vector<bool>{true, false}));
      const size_t Work = Budget - Malformed.Remaining;
      ASSERT_GT(Work, 0u);
      for (size_t Limit : {size_t{0}, Work - 1, Work, Work + 1, Budget}) {
        CFGBuilder Cold;
        Access::seedLongMemoryScan(Cold, Image);
        EXPECT_EQ(Access::batch(Warm, Queries, Limit, 128),
                  Access::batch(Cold, Queries, Limit, 128));
      }
      Queries[1].AuthenticatedFrameMemcpyWriters.clear();
      Access::insertMemoryScanCall(Warm);
      const auto Changed = Access::batch(Warm, Queries, Budget, 128);
      ASSERT_TRUE(Changed.Complete);
      EXPECT_EQ(Changed.Values, (std::vector<bool>{false, false}));
      Access::clear(Warm);
      EXPECT_EQ(Access::batch(Warm, Queries, Budget, 128), Changed);
    }
}

TEST(ResolverGraphCache, StorageOwnershipAndCallbackChargesRemainCurrent) {
  const auto Image = image();
  for (auto Mutate : {Access::changeOwnerRange, Access::changeOwnerTargets,
                      Access::explicitOwnerRange}) {
    CFGBuilder B;
    Access::seed(B, Image);
    Access::addOwner(B);
    const auto First = Access::query(B);
    ASSERT_TRUE(First.Complete);
    const auto Before = Access::token(B);
    ASSERT_TRUE(Before);
    Mutate(B);
    const auto After = Access::query(B);
    EXPECT_NE(Access::token(B), Before);
    expectColdAnswer(B, After);
  }
}

TEST(ResolverGraphCache, OverridePayloadAndRolledBackPayloadAreOwned) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  std::vector<va_t> Targets{0x101};
  const auto First = Access::query(B, 1000000, 3, 0, &Targets);
  const auto FirstToken = Access::token(B);
  Targets.front() = 0x102;
  const auto Changed = Access::query(B, 1000000, 3, 0, &Targets);
  EXPECT_NE(Access::token(B), FirstToken);
  Access::clear(B);
  EXPECT_EQ(Access::query(B, 1000000, 3, 0, &Targets), Changed);
  Targets.front() = 0x101;
  EXPECT_EQ(Access::query(B, 1000000, 3, 0, &Targets), First);

  Access::clear(B);
  const auto BeforeMutation = Access::query(B);
  const auto Frozen = Access::token(B);
  Access::changeValue(B);
  EXPECT_NE(Access::query(B).Values, BeforeMutation.Values);
  EXPECT_NE(Access::token(B), Frozen);
  Access::rollbackValue(B);
  EXPECT_EQ(Access::query(B), BeforeMutation);
}

// Mask and guard proofs alternate between a candidate's own targets and a
// trial target set.  The builder keeps the two most recently used graphs:
// returning to either reuses it, with its retained results, at the cold charge;
// a scope's validated graph becomes the most recent one; a third target set
// evicts the least recently used graph; a changed instruction invalidates both.
TEST(ResolverGraphCache, KeepsTheTwoMostRecentlyUsedGraphs) {
  static_assert(limits::ir::kJumpTableResolverSliceRetainedGraphs == 2);
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  const std::vector<va_t> Own{0x101};
  const std::vector<va_t> Trial{0x102};
  const std::vector<va_t> Third{0x103};
  const auto Run = [](CFGBuilder &Builder, const std::vector<va_t> &Targets,
                      size_t Budget = 1000000) {
    return Access::query(Builder, Budget, 3, 0, &Targets);
  };
  const auto Cold = [&](const std::vector<va_t> &Targets,
                        size_t Budget = 1000000) {
    CFGBuilder Fresh;
    Access::seed(Fresh, Image);
    return Run(Fresh, Targets, Budget);
  };

  const auto OwnAnswer = Run(B, Own);
  ASSERT_TRUE(OwnAnswer.Complete);
  const auto OwnGraph = Access::token(B);
  const auto TrialAnswer = Run(B, Trial);
  const auto TrialGraph = Access::token(B);
  ASSERT_NE(TrialGraph, OwnGraph);
  EXPECT_EQ(OwnAnswer, Cold(Own));
  EXPECT_EQ(TrialAnswer, Cold(Trial));
  for (int Round = 0; Round < 2; ++Round) {
    EXPECT_EQ(Run(B, Own), OwnAnswer);
    EXPECT_EQ(Access::token(B), OwnGraph);
    EXPECT_EQ(Run(B, Trial), TrialAnswer);
    EXPECT_EQ(Access::token(B), TrialGraph);
  }

  // The older graph replays every budget boundary as a cold builder does.
  const size_t Work = 1000000 - OwnAnswer.Remaining;
  ASSERT_LT(Work, 50000u);
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    ASSERT_EQ(Run(B, Trial), TrialAnswer);
    EXPECT_EQ(Run(B, Own, Budget), Cold(Own, Budget));
  }

  {
    Access::Scope Scope(B);
    const std::vector<Access::Query> Queries{Access::valueQuery()};
    const auto Scoped =
        Access::scopedBatch(B, &Scope, Queries, 1000000, 0, &Trial);
    ASSERT_TRUE(Scoped.Complete);
    EXPECT_EQ(Access::token(B), TrialGraph);
    ASSERT_EQ(Run(B, Own), OwnAnswer);
    EXPECT_EQ(Access::scopedBatch(B, &Scope, Queries, 1000000, 0, &Trial),
              Scoped);
    EXPECT_EQ(Access::token(B), TrialGraph);
    EXPECT_EQ(Run(B, Own), OwnAnswer);
    EXPECT_EQ(Access::token(B), OwnGraph);
  }

  ASSERT_EQ(Run(B, Trial), TrialAnswer);
  EXPECT_EQ(Run(B, Third), Cold(Third));
  EXPECT_EQ(Run(B, Trial), TrialAnswer);
  EXPECT_EQ(Access::token(B), TrialGraph);
  EXPECT_EQ(Run(B, Own), OwnAnswer);
  EXPECT_NE(Access::token(B), OwnGraph);

  CFGBuilder Changed;
  Access::seed(Changed, Image);
  Access::changeValue(Changed);
  Access::changeValue(B);
  EXPECT_EQ(Run(B, Trial), Run(Changed, Trial));
  EXPECT_NE(Access::token(B), TrialGraph);
  EXPECT_NE(Run(B, Own).Values, OwnAnswer.Values);
  EXPECT_EQ(Run(B, Own), Run(Changed, Own));
  Access::rollbackValue(B);
  EXPECT_EQ(Run(B, Trial), TrialAnswer);
  EXPECT_EQ(Run(B, Own), OwnAnswer);
}

TEST(ResolverGraphCache, ResourceFailureAndAnalysisIncompleteAreDistinct) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image, 16);
  const auto Exhausted = Access::query(B, 1, 16);
  EXPECT_FALSE(Exhausted.Complete);
  EXPECT_EQ(Exhausted.Remaining, 0u);
  EXPECT_FALSE(Access::token(B));

  const auto Incomplete = Access::query(B, 1000000, 16, 1);
  EXPECT_FALSE(Incomplete.Complete);
  EXPECT_GT(Incomplete.Remaining, 0u);
  const auto Graph = Access::token(B);
  ASSERT_TRUE(Graph);
  EXPECT_EQ(Access::query(B, 1000000, 16, 1), Incomplete);
  const auto Complete = Access::query(B, 1000000, 16);
  EXPECT_TRUE(Complete.Complete);
  EXPECT_EQ(Complete.Values, (std::vector<bool>{true}));
  EXPECT_EQ(Access::token(B), Graph);
}

TEST(ResolverQueryScope, ReusesValidationAndPreservesEveryBudgetBoundary) {
  const auto Image = image();
  CFGBuilder Warm;
  Access::seed(Warm, Image);
  Access::Scope Scope(Warm);
  const auto Good = Access::valueQuery();
  auto Bad = Good;
  Bad.Alternatives.front().Value = NdVar::cst(8, 8);
  const std::vector<Access::Query> Queries{Good, Bad};
  const auto First = Access::scopedBatch(Warm, &Scope, Queries);
  ASSERT_EQ(First.Values, (std::vector<bool>{true, false}));
  ASSERT_TRUE(First.Complete);
  const auto State = Scope.State;
  ASSERT_TRUE(State);
  EXPECT_EQ(Access::scopedBatch(Warm, &Scope, Queries), First);
  EXPECT_EQ(Scope.State, State);

  const size_t Work = 1000000 - First.Remaining;
  ASSERT_LT(Work, 50000u);
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seed(Cold, Image);
    EXPECT_EQ(Access::scopedBatch(Warm, &Scope, Queries, Budget),
              Access::scopedBatch(Cold, nullptr, Queries, Budget));
  }
  EXPECT_EQ(Scope.State, State);
}

TEST(ResolverQueryScope, OwnsTemporaryOverridesAndRechecksTheirContents) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  Access::Scope Scope(B);
  const std::vector<Access::Query> Queries{Access::valueQuery()};
  std::vector<va_t> Targets{0x101};
  std::set<va_t> Shared{0x100};
  std::map<va_t, std::vector<va_t>> Edges{{0x101, {0x102}}};
  const auto Check = [&](const std::vector<va_t> *T, const std::set<va_t> *S,
                         const std::map<va_t, std::vector<va_t>> *E,
                         va_t Branch = 0x100) {
    const auto Result =
        Access::scopedBatch(B, &Scope, Queries, 1000000, 0, T, S, E, Branch);
    Access::clear(B);
    EXPECT_EQ(Result, Access::scopedBatch(B, nullptr, Queries, 1000000, 0, T, S,
                                          E, Branch));
    const auto State = Scope.State;
    EXPECT_TRUE(State);
    EXPECT_EQ(Result, Access::scopedBatch(B, &Scope, Queries, 1000000, 0, T, S,
                                          E, Branch));
    EXPECT_EQ(Scope.State, State);
    return State;
  };
  auto Previous = Check(&Targets, &Shared, &Edges);
  Targets.front() = 0x102;
  EXPECT_NE(Check(&Targets, &Shared, &Edges), Previous);
  Previous = Scope.State;
  Targets.front() = 0x101;
  EXPECT_NE(Check(&Targets, &Shared, &Edges), Previous);
  Previous = Scope.State;
  Shared = {0x101};
  EXPECT_NE(Check(&Targets, &Shared, &Edges), Previous);
  Previous = Scope.State;
  Edges.begin()->second.front() = 0x103;
  EXPECT_NE(Check(&Targets, &Shared, &Edges), Previous);
  Previous = Scope.State;
  EXPECT_NE(Check(&Targets, &Shared, &Edges, 0x102), Previous);
  Previous = Scope.State;
  Edges.clear();
  EXPECT_NE(Check(&Targets, &Shared, &Edges), Previous);
  Previous = Scope.State;
  EXPECT_NE(Check(&Targets, &Shared, nullptr), Previous);

  {
    const std::vector<va_t> Temporary{0x101};
    Check(&Temporary, nullptr, nullptr);
  }
  const auto Owned = Scope.State;
  const std::vector<va_t> Equal{0x101};
  EXPECT_EQ(Check(&Equal, nullptr, nullptr), Owned);
}

TEST(ResolverQueryScope, RootsOwnersAndNewInvocationsCannotBorrowValidation) {
  const auto Image = image();
  CFGBuilder B;
  CFGBuilder Other;
  Access::seed(B, Image);
  Access::seed(Other, Image);
  Access::changeValue(Other);
  const std::vector<Access::Query> Queries{Access::valueQuery()};
  {
    Access::Scope Scope(B);
    ASSERT_TRUE(Access::scopedBatch(B, &Scope, Queries).Values.front());
    const auto Saved = Scope.State;
    const auto OtherResult = Access::scopedBatch(Other, &Scope, Queries);
    EXPECT_EQ(OtherResult.Values, (std::vector<bool>{false}));
    EXPECT_EQ(OtherResult, Access::scopedBatch(Other, nullptr, Queries));
    EXPECT_EQ(Scope.State, Saved);
    Access::changeRoot(B);
    const auto WithRoot = Access::scopedBatch(B, &Scope, Queries);
    EXPECT_NE(Scope.State, Saved);
    Access::clear(B);
    EXPECT_EQ(WithRoot, Access::scopedBatch(B, nullptr, Queries));
  }
  // Equal-sized instruction and storage mutations happen only between const
  // invocations; a new invocation must validate the builder's cached graph.
  Access::resetRoot(B);
  for (auto Mutate : {Access::changeValue, Access::rollbackValue,
                      Access::addBackedge, Access::changeConditionalRoot,
                      Access::addOwner, Access::changeOwnerRange,
                      Access::changeOwnerTargets, Access::explicitOwnerRange}) {
    Mutate(B);
    Access::Scope Scope(B);
    const auto Result = Access::scopedBatch(B, &Scope, Queries);
    Access::clear(B);
    EXPECT_EQ(Result, Access::scopedBatch(B, nullptr, Queries));
  }
}

TEST(ResolverQueryScope, NestedQueriesKeepTheirOwnGraphAlive) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  const std::vector<Access::Query> Queries{Access::valueQuery()};
  Access::Scope Outer(B);
  const auto Original = Access::scopedBatch(B, &Outer, Queries);
  const auto Graph = Access::token(B);
  const auto State = Outer.State;
  {
    Access::Scope Inner(B);
    const std::vector<va_t> Targets{0x102};
    const auto Nested =
        Access::scopedBatch(B, &Inner, Queries, 1000000, 0, &Targets);
    EXPECT_NE(Access::token(B), Graph);
    EXPECT_EQ(Nested,
              Access::scopedBatch(B, nullptr, Queries, 1000000, 0, &Targets));
  }
  Access::clear(B);
  EXPECT_EQ(Access::scopedBatch(B, &Outer, Queries), Original);
  EXPECT_EQ(Outer.State, State);
  EXPECT_EQ(Access::token(B), Graph);
}

TEST(ResolverQueryScope, RefusalsAndOversizedKeysKeepTheOrdinaryPath) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image, 16);
  const std::vector<Access::Query> Queries{Access::valueQuery(16)};
  Access::Scope Scope(B);
  const auto Exhausted = Access::scopedBatch(B, &Scope, Queries, 1);
  EXPECT_FALSE(Exhausted.Complete);
  EXPECT_FALSE(Scope.State);
  const auto Refusal = Access::scopedBatch(B, &Scope, Queries, 1000000, 1);
  EXPECT_FALSE(Refusal.Complete);
  EXPECT_GT(Refusal.Remaining, 0u);
  const auto State = Scope.State;
  ASSERT_TRUE(State);
  EXPECT_EQ(Refusal, Access::scopedBatch(B, &Scope, Queries, 1000000, 1));
  const auto Complete = Access::scopedBatch(B, &Scope, Queries);
  EXPECT_TRUE(Complete.Complete);
  EXPECT_EQ(Scope.State, State);

  // An override for an absent instruction has no graph payload, but its key
  // still exceeds the scope's independent retention allowance.
  std::map<va_t, std::vector<va_t>> Large{{0xffff, std::vector<va_t>(9000)}};
  const auto Oversized = Access::scopedBatch(B, &Scope, Queries, 1000000, 0,
                                             nullptr, nullptr, &Large);
  EXPECT_FALSE(Scope.State);
  EXPECT_EQ(Oversized, Access::scopedBatch(B, nullptr, Queries, 1000000, 0,
                                           nullptr, nullptr, &Large));
  EXPECT_EQ(Access::scopedBatch(B, &Scope, Queries, 1000000, 0, nullptr,
                                nullptr, nullptr, 0x100, false),
            Access::scopedBatch(B, nullptr, Queries, 1000000, 0, nullptr,
                                nullptr, nullptr, 0x100, false));
  EXPECT_FALSE(Scope.State);
}

TEST(ResolverValueQueryCache, ExpandedValueDepthKeepsTheDefaultGuardCap) {
  const auto Image = image();
  // A block that moves the value costs two levels: the move and the edge.
  for (unsigned Length : {40u, 80u}) {
    SCOPED_TRACE(Length);
    CFGBuilder Builder;
    const auto Query = Access::seedPredecessorLane(Builder, Image, Length,
                                                   /*EachMovesIt=*/true);
    const auto Default = Access::batch(Builder, {Query});
    EXPECT_FALSE(Default.Complete);
    EXPECT_EQ(Default.QueryComplete, (std::vector<bool>{false}));
    EXPECT_EQ(Default.Values, (std::vector<bool>{false}));
    EXPECT_GT(Default.Remaining, 0u); // Depth, not aggregate work exhaustion.
    const auto Expanded = Access::batch(
        Builder, {Query}, 1000000, limits::kMaxJumpTableExpandedResolverDepth);
    EXPECT_EQ(Expanded.Complete, Length == 40);
    EXPECT_EQ(Expanded.QueryComplete, (std::vector<bool>{Length == 40}));
    EXPECT_EQ(Expanded.Values, (std::vector<bool>{Length == 40}));
    EXPECT_GT(Expanded.Remaining, 0u);
    if (Length == 40) {
      const auto Hits = Access::stats(Builder)[0];
      EXPECT_EQ(Access::batch(Builder, {Query}, 1000000,
                              limits::kMaxJumpTableExpandedResolverDepth),
                Expanded);
      EXPECT_EQ(Access::stats(Builder)[0], Hits + 1);
    }
    // A successful expanded query cannot turn a later default-depth request
    // into evidence, including when both requests use the same graph cache.
    EXPECT_EQ(Access::batch(Builder, {Query}), Default);
  }
}

TEST(ResolverValueQueryCache, BlocksThatLeaveTheRegisterAloneCostNoDepth) {
  // The depth cap bounds how far a value is taken apart. A value that a large
  // function only carries to its use is as near there as in the next block.
  const auto Image = image();
  for (unsigned Length : {80u, 160u, 1000u}) {
    SCOPED_TRACE(Length);
    CFGBuilder Builder;
    const auto Query = Access::seedPredecessorLane(Builder, Image, Length);
    const auto Result = Access::batch(Builder, {Query});
    EXPECT_TRUE(Result.Complete);
    EXPECT_EQ(Result.QueryComplete, (std::vector<bool>{true}));
    EXPECT_EQ(Result.Values, (std::vector<bool>{true}));
    auto Other = Query;
    Other.Alternatives.front().Value = NdVar::cst(8, 8);
    const auto Mismatch = Access::batch(Builder, {Other});
    EXPECT_TRUE(Mismatch.Complete);
    EXPECT_EQ(Mismatch.Values, (std::vector<bool>{false}));
    // Nothing but the depth ends a walk that no account pays for.
    const auto Unmetered = Access::unmeteredBatch(Builder, {Query});
    EXPECT_FALSE(Unmetered.Complete);
    EXPECT_EQ(Unmetered.Values, (std::vector<bool>{false}));
  }
}

TEST(ResolverCountLane, ScalarCountsEqualTheirZeroExtendedLowByte) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Architecture;
    for (auto Opcode : {NdOp::POPCOUNT, NdOp::LZCOUNT}) {
      for (uint16_t InputSize : {1, 2, 4, 8}) {
        for (uint16_t OutputSize : {2, 4, 8}) {
          SCOPED_TRACE(static_cast<unsigned>(Architecture));
          SCOPED_TRACE(static_cast<unsigned>(Opcode));
          SCOPED_TRACE(InputSize);
          SCOPED_TRACE(OutputSize);
          CFGBuilder Builder;
          const auto Query = Access::seedCountLane(Builder, Image, Opcode,
                                                   InputSize, OutputSize);
          const auto Result = Access::batch(Builder, {Query});
          EXPECT_TRUE(Result.Complete);
          EXPECT_EQ(Result.QueryComplete, (std::vector<bool>{true}));
          EXPECT_EQ(Result.Values, (std::vector<bool>{true}));
        }
      }
    }
  }
}

TEST(ResolverCountLane, OtherWidthsLanesAndOperationsGrantNoProof) {
  const auto Image = image();
  for (auto Opcode : {NdOp::POPCOUNT, NdOp::LZCOUNT, NdOp::INT_NOT}) {
    for (const auto Shape : {std::array<unsigned, 4>{0, 4, 0, 1},
                             {16, 4, 0, 1},
                             {4, 16, 0, 1},
                             {4, 4, 1, 1},
                             {4, 4, 0, 0},
                             {4, 4, 0, 2}}) {
      SCOPED_TRACE(static_cast<unsigned>(Opcode));
      SCOPED_TRACE(::testing::PrintToString(Shape));
      CFGBuilder Builder;
      const auto Query = Access::seedCountLane(Builder, Image, Opcode, Shape[0],
                                               Shape[1], Shape[2], Shape[3]);
      EXPECT_EQ(Access::batch(Builder, {Query}).Values,
                (std::vector<bool>{false}));
    }
  }
  CFGBuilder Other;
  const auto Query = Access::seedCountLane(Other, Image, NdOp::INT_NOT, 4, 4);
  EXPECT_EQ(Access::batch(Other, {Query}).Values, (std::vector<bool>{false}));
}

TEST(ResolverCountLane, ExtensionsAndCachedProofsKeepTheirWorkContract) {
  const auto Image = image();
  CFGBuilder Warm;
  auto Query = Access::seedCountLane(Warm, Image, NdOp::POPCOUNT, 8, 8);
  const auto First = Access::batch(Warm, {Query});
  ASSERT_TRUE(First.Complete);
  ASSERT_EQ(First.Values, (std::vector<bool>{true}));
  const auto Hits = Access::stats(Warm)[0];
  EXPECT_EQ(Access::batch(Warm, {Query}), First);
  EXPECT_GT(Access::stats(Warm)[0], Hits);
  const size_t Work = 1000000 - First.Remaining;
  ASSERT_GT(Work, 1u);
  for (size_t Budget :
       {size_t{0}, size_t{1}, Work / 2, Work - 1, Work, Work + 1}) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seedCountLane(Cold, Image, NdOp::POPCOUNT, 8, 8);
    EXPECT_EQ(Access::batch(Warm, {Query}, Budget),
              Access::batch(Cold, {Query}, Budget));
  }
  EXPECT_FALSE(Access::batch(Warm, {Query}, 0).Complete);
  EXPECT_TRUE(Access::batch(Warm, {Query}, 0).Values.empty());
  Query.AllowZeroExtension = false;
  const auto NoExtension = Access::batch(Warm, {Query});
  EXPECT_TRUE(NoExtension.Complete);
  EXPECT_EQ(NoExtension.Values, (std::vector<bool>{false}));
}

TEST(ResolverValueQueryCache, ReplaysOrderedResultsAndEveryBudgetBoundary) {
  const auto Image = image();
  CFGBuilder Warm;
  Access::seed(Warm, Image);
  auto True = Access::valueQuery();
  auto False = True;
  False.Alternatives.front().Value = NdVar::cst(8, 8);
  auto Missing = True;
  Missing.UseAddr = 0x9999;
  auto Feasible = True;
  Feasible.Relation = Access::Relation::UnsignedFeasibleSet;
  Feasible.UnsignedUpperBound = 8;
  Feasible.Alternatives.clear();
  const std::vector<Access::Query> Queries{True, False, Missing, Feasible};
  auto Run = [&](CFGBuilder &B, size_t Budget) {
    return Access::batch(B, Queries, Budget, 0, 0, true, true, true);
  };
  const auto First = Run(Warm, 1000000);
  ASSERT_TRUE(First.Complete);
  ASSERT_EQ(First.Values, (std::vector<bool>{true, false, false, true}));
  ASSERT_EQ(First.QueryComplete, (std::vector<bool>{true, true, true, true}));
  ASSERT_EQ(First.Masks, (std::vector<uint64_t>{0, 0, 0, 128}));
  ASSERT_GT(Access::stats(Warm)[1], 0u);
  const size_t Hits = Access::stats(Warm)[0];
  EXPECT_EQ(Run(Warm, 1000000), First);
  ASSERT_EQ(Access::stats(Warm)[0], Hits + 1);

  const size_t Work = 1000000 - First.Remaining;
  ASSERT_LT(Work, 50000u);
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seed(Cold, Image);
    const size_t BeforeHits = Access::stats(Warm)[0];
    EXPECT_EQ(Run(Warm, Budget), Run(Cold, Budget));
    if (Budget < Work)
      EXPECT_EQ(Access::stats(Warm)[0], BeforeHits);
  }

  auto Reordered = Queries;
  std::swap(Reordered[0], Reordered[1]);
  const auto Changed =
      Access::batch(Warm, Reordered, 1000000, 0, 0, true, true, true);
  EXPECT_EQ(Changed.Values, (std::vector<bool>{false, true, false, true}));
  Access::clear(Warm);
  EXPECT_EQ(Access::batch(Warm, Reordered, 1000000, 0, 0, true, true, true),
            Changed);
}

TEST(ResolverValueQueryCache, EqualSizedQueryMutationsCannotReuseOldProofs) {
  using Query = Access::Query;
  using Mutation = std::pair<const char *, std::function<void(Query &)>>;
  const std::vector<Mutation> Mutations{
      {"candidate space",
       [](Query &Q) { Q.Candidate.Space = VnodeSpace::REG; }},
      {"candidate offset", [](Query &Q) { Q.Candidate.Offset = 8; }},
      {"candidate width", [](Query &Q) { Q.Candidate.Size = 4; }},
      {"candidate provenance",
       [](Query &Q) {
         Q.Candidate.Provenance = ConstantAddressProvenance::Scalar;
       }},
      {"candidate owner", [](Query &Q) { Q.Candidate.AddressOwnerVA = 0x200; }},
      {"use address", [](Query &Q) { Q.UseAddr = 0x102; }},
      {"use sequence", [](Query &Q) { Q.UseSeq = 1; }},
      {"alternative space",
       [](Query &Q) { Q.Alternatives.front().Value.Space = VnodeSpace::TEMP; }},
      {"alternative value",
       [](Query &Q) { Q.Alternatives.front().Value.Offset = 9; }},
      {"alternative width",
       [](Query &Q) { Q.Alternatives.front().Value.Size = 4; }},
      {"alternative provenance",
       [](Query &Q) {
         Q.Alternatives.front().Value.Provenance =
             ConstantAddressProvenance::DataAddress;
       }},
      {"alternative owner",
       [](Query &Q) { Q.Alternatives.front().Value.AddressOwnerVA = 0x200; }},
      {"alternative address",
       [](Query &Q) { Q.Alternatives.front().Addr = 0x101; }},
      {"alternative sequence",
       [](Query &Q) { Q.Alternatives.front().Seq = 1; }},
      {"alternative definition",
       [](Query &Q) { Q.Alternatives.front().DefinedAtPoint = true; }},
      {"alternative order",
       [](Query &Q) { std::swap(Q.Alternatives[0], Q.Alternatives[1]); }},
      {"zero extension", [](Query &Q) { Q.AllowZeroExtension = true; }},
      {"sign extension", [](Query &Q) { Q.AllowSignExtension = true; }},
      {"occurrence roots",
       [](Query &Q) { Q.UseDefinedAlternativesAsOccurrenceRoots = true; }},
      {"private frame calls",
       [](Query &Q) { Q.AllowPrivateFrameMemoryAcrossCalls = true; }},
      {"relation", [](Query &Q) { Q.Relation = Access::Relation::MayDepend; }},
      {"unsigned bound", [](Query &Q) { Q.UnsignedUpperBound = 8; }},
      {"exact owner", [](Query &Q) { Q.RequireExactAddressOwner = true; }},
      {"frame addend", [](Query &Q) { Q.FrameByteAddend = 1; }},
      {"alternative frame addend",
       [](Query &Q) { Q.AlternativeFrameByteAddend = 1; }},
      {"frame address", [](Query &Q) { Q.FrameAddressUseAddr = 0x101; }},
      {"frame sequence", [](Query &Q) { Q.FrameAddressUseSeq = 1; }},
      {"frame width", [](Query &Q) { Q.FrameMemorySize = 4; }},
      {"frame value offsets",
       [](Query &Q) { Q.AlternativeFrameValueOffsets.front() = 1; }},
      {"authenticated store",
       [](Query &Q) { Q.AuthenticatedFrameStoreWriters.front().Seq = 1; }},
      {"authenticated memcpy",
       [](Query &Q) { Q.AuthenticatedFrameMemcpyWriters.front().Seq = 1; }},
      {"scalar folding", [](Query &Q) { Q.FoldScalarConstantOps = true; }},
  };
  const auto Image = image();
  for (const auto &[Name, Mutate] : Mutations) {
    SCOPED_TRACE(Name);
    CFGBuilder B;
    Access::seed(B, Image);
    auto Q = Access::valueQuery();
    auto Other = Q.Alternatives.front();
    Other.Value = NdVar::cst(8, 8);
    Q.Alternatives.push_back(Other);
    Q.AlternativeFrameValueOffsets = {0, 0};
    Q.AuthenticatedFrameStoreWriters = {Q.Alternatives.front()};
    Q.AuthenticatedFrameMemcpyWriters = {Q.Alternatives.front()};
    ASSERT_TRUE(Access::batch(B, {Q}).Complete);
    ASSERT_GT(Access::stats(B)[1], 0u);
    const auto Graph = Access::token(B);
    const size_t Hits = Access::stats(B)[0];
    Mutate(Q);
    const auto Changed = Access::batch(B, {Q});
    EXPECT_EQ(Access::token(B), Graph);
    EXPECT_EQ(Access::stats(B)[0], Hits);
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}), Changed);
  }
}

TEST(ResolverValueQueryCache,
     ModesLimitsAndOptionalOutputsFollowColdExecution) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image, 16);
  auto Q = Access::valueQuery(16);
  Q.Relation = Access::Relation::UnsignedFeasibleSet;
  Q.UnsignedUpperBound = 8;
  Q.Alternatives.clear();
  for (bool WantComplete : {false, true})
    for (bool WantQueryComplete : {false, true})
      for (bool WantMasks : {false, true}) {
        SCOPED_TRACE(WantComplete);
        SCOPED_TRACE(WantQueryComplete);
        SCOPED_TRACE(WantMasks);
        const auto Warm = Access::batch(B, {Q}, 1000000, 0, 0, WantComplete,
                                        WantQueryComplete, WantMasks);
        CFGBuilder Cold;
        Access::seed(Cold, Image, 16);
        EXPECT_EQ(Warm, Access::batch(Cold, {Q}, 1000000, 0, 0, WantComplete,
                                      WantQueryComplete, WantMasks));
        EXPECT_EQ(Warm, Access::batch(B, {Q}, 1000000, 0, 0, WantComplete,
                                      WantQueryComplete, WantMasks));
        if (WantMasks)
          EXPECT_EQ(Warm.Masks, (std::vector<uint64_t>{128}));
      }
  for (uint32_t Depth : {1u, 2u, 16u, 64u}) {
    SCOPED_TRACE(Depth);
    const auto Warm = Access::batch(B, {Q}, 1000000, Depth);
    CFGBuilder Cold;
    Access::seed(Cold, Image, 16);
    EXPECT_EQ(Warm, Access::batch(Cold, {Q}, 1000000, Depth));
  }
  Q = Access::valueQuery(16);
  for (size_t Limit : {1u, 2u, 4u, 16u, 64u, 128u}) {
    SCOPED_TRACE(Limit);
    const auto Warm = Access::batch(B, {Q}, 1000000, 0, Limit);
    CFGBuilder Cold;
    Access::seed(Cold, Image, 16);
    EXPECT_EQ(Warm, Access::batch(Cold, {Q}, 1000000, 0, Limit));
  }
}

TEST(ResolverValueQueryCache, GraphIdentityDoesNotReplaceProofContextIdentity) {
  const auto Image = image();
  for (auto Mutate :
       {Access::changeAddressOccurrence, Access::changeNestedAddressOccurrence,
        Access::changeScalarOccurrence, Access::changeEntry,
        Access::changeConsumerAudit, Access::changeSymbolBudget}) {
    CFGBuilder B;
    Access::seed(B, Image);
    Access::seedOccurrences(B);
    const auto Q = Access::valueQuery();
    const auto First = Access::batch(B, {Q});
    ASSERT_TRUE(First.Complete);
    EXPECT_EQ(Access::batch(B, {Q}), First);
    ASSERT_GT(Access::stats(B)[0], 0u);
    const auto Graph = Access::token(B);
    const size_t Hits = Access::stats(B)[0];
    Mutate(B);
    const auto Changed = Access::batch(B, {Q});
    EXPECT_EQ(Access::token(B), Graph);
    EXPECT_EQ(Access::stats(B)[0], Hits);
    Access::clear(B);
    EXPECT_EQ(Access::batch(B, {Q}), Changed);
  }

  CFGBuilder B;
  Access::seed(B, Image);
  const auto Q = Access::valueQuery();
  ASSERT_TRUE(Access::batch(B, {Q}).Complete);
  const auto Graph = Access::token(B);
  const auto OtherImage = image();
  Access::changeImage(B, OtherImage);
  const size_t Hits = Access::stats(B)[0];
  const auto Changed = Access::batch(B, {Q});
  EXPECT_EQ(Access::token(B), Graph);
  EXPECT_EQ(Access::stats(B)[0], Hits);
  Access::clear(B);
  EXPECT_EQ(Access::batch(B, {Q}), Changed);
}

TEST(ResolverValueQueryCache, UnmeteredQueriesKeepTheirOwnGraphAndBatches) {
  const auto Image = image();
  auto True = Access::valueQuery();
  auto False = True;
  False.Alternatives.front().Value = NdVar::cst(8, 8);
  const std::vector<Access::Query> Queries{True, False};
  CFGBuilder B;
  Access::seed(B, Image);
  const auto First = Access::unmeteredBatch(B, Queries);
  ASSERT_TRUE(First.Complete);
  ASSERT_EQ(First.Values, (std::vector<bool>{true, false}));
  EXPECT_FALSE(Access::token(B));
  const auto Graph = Access::unmeteredToken(B);
  ASSERT_TRUE(Graph);
  ASSERT_GT(Access::unmeteredStats(B)[1], 0u);
  const size_t Hits = Access::unmeteredStats(B)[0];
  EXPECT_EQ(Access::unmeteredBatch(B, Queries), First);
  EXPECT_EQ(Access::unmeteredToken(B), Graph);
  EXPECT_EQ(Access::unmeteredStats(B)[0], Hits + 1);
  EXPECT_FALSE(Access::token(B));

  // A metered query keeps its own graph beside the unmetered one, and the
  // unmetered query keeps answering from its own.
  ASSERT_TRUE(Access::batch(B, Queries).Complete);
  const auto Metered = Access::token(B);
  ASSERT_TRUE(Metered);
  EXPECT_NE(Metered, Graph);
  EXPECT_EQ(Access::unmeteredBatch(B, Queries), First);
  EXPECT_EQ(Access::token(B), Metered);
  EXPECT_EQ(Access::unmeteredToken(B), Graph);
  EXPECT_EQ(Access::unmeteredStats(B)[0], Hits + 2);

  // After unmetered queries, a metered one still pays its whole cold charge
  // at every budget boundary.
  CFGBuilder Probe;
  Access::seed(Probe, Image);
  const size_t Work = 1000000 - Access::batch(Probe, Queries).Remaining;
  ASSERT_LT(Work, 50000u);
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Warm, Cold;
    Access::seed(Warm, Image);
    Access::seed(Cold, Image);
    ASSERT_EQ(Access::unmeteredBatch(Warm, Queries), First);
    ASSERT_EQ(Access::unmeteredBatch(Warm, Queries), First);
    EXPECT_EQ(Access::batch(Warm, Queries, Budget),
              Access::batch(Cold, Queries, Budget));
  }
}

TEST(ResolverValueQueryCache, UnmeteredReuseFollowsContextAndGraphChanges) {
  const auto Image = image();
  const auto Q = Access::valueQuery();
  for (auto Mutate :
       {Access::changeAddressOccurrence, Access::changeNestedAddressOccurrence,
        Access::changeScalarOccurrence, Access::changeEntry,
        Access::changeConsumerAudit, Access::changeSymbolBudget,
        Access::changeValue, Access::addBackedge, Access::changeRoot,
        Access::changeConditionalRoot}) {
    CFGBuilder B;
    Access::seed(B, Image);
    Access::seedOccurrences(B);
    const auto First = Access::unmeteredBatch(B, {Q});
    ASSERT_TRUE(First.Complete);
    ASSERT_EQ(Access::unmeteredBatch(B, {Q}), First);
    ASSERT_GT(Access::unmeteredStats(B)[0], 0u);
    Mutate(B);
    const auto Changed = Access::unmeteredBatch(B, {Q});
    Access::clearUnmetered(B);
    EXPECT_EQ(Access::unmeteredBatch(B, {Q}), Changed);
  }
}

TEST(ResolverValueQueryCache, DepthRefusalRemainsIncompleteAndRetriesNewLimit) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image, 16);
  const auto Q = Access::valueQuery(16);
  const auto Incomplete = Access::batch(B, {Q}, 1000000, 1);
  ASSERT_FALSE(Incomplete.Complete);
  ASSERT_GT(Incomplete.Remaining, 0u);
  ASSERT_TRUE(Access::token(B));
  EXPECT_EQ(Access::stats(B)[0], 0u);
  EXPECT_EQ(Access::stats(B)[1], 1u);
  EXPECT_EQ(Access::batch(B, {Q}, 1000000, 1), Incomplete);
  EXPECT_EQ(Access::stats(B)[0], 1u);
  EXPECT_EQ(Access::stats(B)[1], 1u);
  const auto Complete = Access::batch(B, {Q});
  ASSERT_TRUE(Complete.Complete);
  ASSERT_GT(Access::stats(B)[1], 0u);
  EXPECT_EQ(Access::batch(B, {Q}, 1000000, 1), Incomplete);
  EXPECT_EQ(Access::stats(B)[0], 2u);
  EXPECT_EQ(Access::batch(B, {Q}), Complete);
  EXPECT_EQ(Access::stats(B)[0], 3u);
}

TEST(ResolverValueQueryCache, DepthRefusalPreservesIndependentQueryOutputs) {
  const auto Image = image();
  const auto Deep = Access::valueQuery(16);
  auto Direct = Deep;
  Direct.Candidate = NdVar::cst(7, 8);
  auto Different = Direct;
  Different.Alternatives.front().Value = NdVar::cst(8, 8);
  auto Range = Direct;
  Range.Relation = Access::Relation::UnsignedFeasibleSet;
  Range.UnsignedUpperBound = 16;
  Range.Alternatives.clear();
  for (bool WantComplete : {false, true}) {
    for (bool WantQueryComplete : {false, true}) {
      for (bool WantMasks : {false, true}) {
        SCOPED_TRACE(std::to_string(WantComplete) + ":" +
                     std::to_string(WantQueryComplete) + ":" +
                     std::to_string(WantMasks));
        CFGBuilder B;
        Access::seed(B, Image, 16);
        auto Run = [&](const std::vector<Access::Query> &Queries) {
          return Access::batch(B, Queries, 1000000, 1, 0, WantComplete,
                               WantQueryComplete, WantMasks);
        };
        const std::vector<Access::Query> Queries{Range, Deep, Direct,
                                                 Different};
        const auto First = Run(Queries);
        EXPECT_FALSE(First.Complete);
        EXPECT_EQ(First.Values, (std::vector<bool>{true, false, true, false}));
        if (WantQueryComplete)
          EXPECT_EQ(First.QueryComplete,
                    (std::vector<bool>{true, false, true, true}));
        if (WantMasks)
          EXPECT_EQ(First.Masks, (std::vector<uint64_t>{128, 0, 0, 0}));
        EXPECT_EQ(Run(Queries), First);
        EXPECT_EQ(Access::stats(B)[0], 1u);
        const std::vector<Access::Query> Reordered{Deep, Range, Different,
                                                   Direct};
        const auto Changed = Run(Reordered);
        EXPECT_EQ(Access::stats(B)[0], 1u);
        Access::clear(B);
        EXPECT_EQ(Run(Reordered), Changed);
      }
    }
  }
}

TEST(ResolverValueQueryCache, DepthRefusalPaysColdWorkAndTracksContext) {
  const auto Image = image();
  const auto Deep = Access::valueQuery(16);
  auto Direct = Deep;
  Direct.Candidate = NdVar::cst(7, 8);
  CFGBuilder Warm;
  Access::seed(Warm, Image, 16);
  auto Run = [&](CFGBuilder &B, size_t Budget) {
    return Access::batch(B, {Deep, Direct}, Budget, 1, 0, true, true, true);
  };
  const auto First = Run(Warm, 1000000);
  ASSERT_FALSE(First.Complete);
  ASSERT_EQ(First.QueryComplete, (std::vector<bool>{false, true}));
  ASSERT_EQ(Access::stats(Warm)[1], 1u);
  const size_t Work = 1000000 - First.Remaining;
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seed(Cold, Image, 16);
    EXPECT_EQ(Run(Warm, Budget), Run(Cold, Budget));
  }
  for (auto Mutate :
       {Access::changeValue, Access::changeEntry,
        Access::changeAddressOccurrence, Access::changeNestedAddressOccurrence,
        Access::changeScalarOccurrence}) {
    CFGBuilder B;
    Access::seed(B, Image, 16);
    Access::seedOccurrences(B);
    const auto Original = Run(B, 1000000);
    ASSERT_EQ(Run(B, 1000000), Original);
    const auto Graph = Access::token(B);
    const auto Hits = Access::stats(B)[0];
    Mutate(B);
    const auto Changed = Run(B, 1000000);
    EXPECT_EQ(Access::stats(B)[0], Access::token(B) == Graph ? Hits : 0u);
    Access::clear(B);
    EXPECT_EQ(Run(B, 1000000), Changed);
  }
}

TEST(ResolverValueQueryCache, SharedMatchFailureClearsEveryOutput) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  auto Range = Access::valueQuery();
  Range.Relation = Access::Relation::UnsignedFeasibleSet;
  Range.UnsignedUpperBound = 16;
  Range.Alternatives.clear();
  const auto Match = Access::valueQuery();
  const auto Result =
      Access::batch(B, {Range, Match, Range}, 1000000, 0, 1, true, true, true);
  EXPECT_FALSE(Result.Complete);
  EXPECT_EQ(Result.Values, (std::vector<bool>{false, false, false}));
  EXPECT_EQ(Result.QueryComplete, (std::vector<bool>{false, false, false}));
  EXPECT_EQ(Result.Masks, (std::vector<uint64_t>{0, 0, 0}))
      << "a failed transaction must not expose a prefix or suffix mask";
}

TEST(ResolverValueQueryCache, MatchRefusalReplaysWithoutBecomingAProof) {
  const auto Image = image();
  const auto Q = Access::valueQuery();
  for (bool WantComplete : {false, true}) {
    for (bool WantQueryComplete : {false, true}) {
      for (bool WantMasks : {false, true}) {
        SCOPED_TRACE(std::to_string(WantComplete) + ":" +
                     std::to_string(WantQueryComplete) + ":" +
                     std::to_string(WantMasks));
        CFGBuilder B;
        Access::seed(B, Image);
        auto Run = [&](size_t MatchLimit) {
          return Access::batch(B, {Q}, 1000000, 0, MatchLimit, WantComplete,
                               WantQueryComplete, WantMasks);
        };
        const auto Refusal = Run(1);
        ASSERT_FALSE(Refusal.Complete);
        ASSERT_EQ(Refusal.Values, (std::vector<bool>{false}));
        ASSERT_GT(Refusal.Remaining, 0u);
        ASSERT_EQ(Access::stats(B)[1], 1u);
        EXPECT_EQ(Run(1), Refusal);
        EXPECT_EQ(Access::stats(B)[0], 1u);
        const auto Retried = Run(0);
        EXPECT_EQ(Retried.Complete, WantComplete);
        EXPECT_EQ(Retried.Values, (std::vector<bool>{true}));
        EXPECT_EQ(Access::stats(B)[0], 1u)
            << "a larger match allowance must reanalyze the query";
        EXPECT_EQ(Run(1), Refusal);
        EXPECT_EQ(Access::stats(B)[0], 2u);
      }
    }
  }
}

TEST(ResolverValueQueryCache, MatchRefusalPaysColdWorkAndTracksGraphChanges) {
  const auto Image = image();
  const auto Q = Access::valueQuery();
  CFGBuilder Warm;
  Access::seed(Warm, Image);
  auto Run = [&](CFGBuilder &B, size_t Budget) {
    return Access::batch(B, {Q}, Budget, 0, 1, true, true, true);
  };
  const auto Refusal = Run(Warm, 1000000);
  ASSERT_FALSE(Refusal.Complete);
  ASSERT_EQ(Access::stats(Warm)[1], 1u);
  const size_t Work = 1000000 - Refusal.Remaining;
  for (size_t Budget = 0; Budget <= Work + 1; ++Budget) {
    SCOPED_TRACE(Budget);
    CFGBuilder Cold;
    Access::seed(Cold, Image);
    EXPECT_EQ(Run(Warm, Budget), Run(Cold, Budget));
  }
  const auto OriginalGraph = Access::token(Warm);
  Access::changeValue(Warm);
  const auto Changed = Run(Warm, 1000000);
  EXPECT_NE(Access::token(Warm), OriginalGraph);
  EXPECT_EQ(Access::stats(Warm)[0], 0u);
  Access::clear(Warm);
  EXPECT_EQ(Run(Warm, 1000000), Changed);
  const auto Complete = Access::batch(Warm, {Q});
  EXPECT_TRUE(Complete.Complete);
  EXPECT_EQ(Complete.Values, (std::vector<bool>{false}));
}

TEST(ResolverValueQueryCache, EarlierUnknownPreventsMatchRefusalRetention) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image, 16);
  auto Unknown = Access::valueQuery(16);
  Unknown.Candidate = NdVar::cst(7, 8);
  Unknown.Relation = Access::Relation::UnsignedFeasibleSet;
  Unknown.UnsignedUpperBound = 0;
  auto Direct = Access::valueQuery(16);
  Direct.Candidate = NdVar::cst(7, 8);
  const auto First = Access::batch(B, {Unknown, Direct}, 1000000, 1, 1);
  ASSERT_FALSE(First.Complete);
  ASSERT_EQ(First.Values, (std::vector<bool>{false, false}));
  EXPECT_EQ(Access::stats(B)[1], 0u);
  EXPECT_EQ(Access::batch(B, {Unknown, Direct}, 1000000, 1, 1), First);
  EXPECT_EQ(Access::stats(B)[0], 0u);
  EXPECT_EQ(Access::stats(B)[1], 0u);
  Unknown.UnsignedUpperBound = 16;
  const auto Complete = Access::batch(B, {Unknown, Direct});
  EXPECT_TRUE(Complete.Complete);
  EXPECT_EQ(Complete.Values, (std::vector<bool>{true, true}));
}

TEST(ResolverValueQueryCache, RetainedCompletedBatchesAreBounded) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  auto Q = Access::valueQuery();
  Q.Candidate = NdVar::cst(7, 8);
  for (unsigned I = 0; I != 66; ++I) {
    // Exact identities differ, while every query proves the same constant.
    Q.UseAddr = 0x1000 + I;
    const auto Answer = Access::batch(B, {Q});
    ASSERT_TRUE(Answer.Complete);
    ASSERT_EQ(Answer.Values, (std::vector<bool>{true}));
    EXPECT_LE(Access::stats(B)[1], 64u);
    EXPECT_LE(Access::stats(B)[2], 8u * 1024 * 1024);
  }
  EXPECT_GT(Access::stats(B)[1], 0u);
}

TEST(ResolverValueQueryCache, OversizedCompletedInputRunsWithoutRetention) {
  const auto Image = image();
  CFGBuilder B;
  Access::seed(B, Image);
  auto Q = Access::valueQuery();
  Q.Candidate = NdVar::cst(7, 8);
  constexpr size_t Capacity = 8 * 1024 * 1024;
  const auto Alternative = Q.Alternatives.front();
  Q.Alternatives.assign(Capacity / sizeof(Access::Occurrence) + 1, Alternative);
  const auto Answer = Access::batch(B, {Q}, 100000000);
  ASSERT_TRUE(Answer.Complete);
  EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
  EXPECT_EQ(Access::stats(B)[0], 0u);
  EXPECT_EQ(Access::stats(B)[1], 0u);
  EXPECT_LE(Access::stats(B)[2], Capacity);

  Q.Alternatives = {Alternative};
  const auto Small = Access::batch(B, {Q});
  ASSERT_TRUE(Small.Complete);
  ASSERT_GT(Access::stats(B)[1], 0u);
  EXPECT_EQ(Access::batch(B, {Q}), Small);
  EXPECT_EQ(Access::stats(B)[0], 1u);
}

TEST(ResolverValueQueryCache, MalformedScalarRecordsCannotPublishProofs) {
  for (const auto Architecture :
       {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Architecture;
      Image.Bits = Architecture == Arch::X86 || Architecture == Arch::ARM
                       ? Bitness::Bits32
                       : Bitness::Bits64;
      Image.Format = Format;
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      for (unsigned Variant = 0; Variant != 6; ++Variant) {
        SCOPED_TRACE(Variant);
        CFGBuilder B;
        Access::seed(B, Image);
        const auto Valid = Access::batch(B, {Access::valueQuery()});
        ASSERT_TRUE(Valid.Complete);
        ASSERT_EQ(Valid.Values, (std::vector<bool>{true}));
        Access::malformedScalar(B, Variant);
        const auto Refused = Access::batch(B, {Access::valueQuery()});
        EXPECT_FALSE(Refused.Complete);
        EXPECT_EQ(Refused.Values, (std::vector<bool>{false}));
        EXPECT_EQ(Refused.QueryComplete, (std::vector<bool>{false}));
        EXPECT_EQ(Access::batch(B, {Access::valueQuery()}), Refused);
        Access::clear(B);
        EXPECT_EQ(Access::batch(B, {Access::valueQuery()}), Refused);
      }
    }
}

TEST(ResolverValueQueryCache,
     EntryMemoryCannotBorrowAStoreFromALaterIteration) {
  for (const auto Architecture :
       {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (const auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      auto Image = image();
      Image.Arch = Architecture;
      Image.Bits = Architecture == Arch::X86 || Architecture == Arch::ARM
                       ? Bitness::Bits32
                       : Bitness::Bits64;
      Image.Format = Format;
      for (bool Initialize : {false, true})
        for (bool Loop : {false, true})
          for (bool Reverse : {false, true}) {
            SCOPED_TRACE(static_cast<unsigned>(Architecture));
            SCOPED_TRACE(static_cast<unsigned>(Format));
            SCOPED_TRACE(Initialize);
            SCOPED_TRACE(Loop);
            SCOPED_TRACE(Reverse);
            CFGBuilder B;
            auto Queries = Access::seedEntryMemory(B, Image, Initialize, Loop);
            if (Reverse)
              std::reverse(Queries.begin(), Queries.end());
            const auto Answer = Access::batch(B, Queries);
            EXPECT_TRUE(Answer.Complete);
            EXPECT_EQ(Answer.Values,
                      Reverse
                          ? (std::vector<bool>{true, Initialize, Initialize})
                          : (std::vector<bool>{Initialize, Initialize, true}));
            EXPECT_EQ(Access::batch(B, Queries), Answer);
            Access::clear(B);
            EXPECT_EQ(Access::batch(B, Queries), Answer);
            const size_t Work = 1000000 - Answer.Remaining;
            const auto Exact = Access::batch(B, Queries, Work);
            EXPECT_TRUE(Exact.Complete);
            EXPECT_EQ(Exact.Values, Answer.Values);
            const auto Short = Access::batch(B, Queries, Work - 1);
            EXPECT_FALSE(Short.Complete);
            EXPECT_EQ(Short.Values, (std::vector<bool>{false, false, false}));
            EXPECT_EQ(Short.QueryComplete,
                      (std::vector<bool>{false, false, false}));
            Access::clear(B);
            EXPECT_EQ(Access::batch(B, Queries, Work - 1), Short);
          }
    }
}

TEST(ResolverValueQueryCache, FiniteJointReuseRequiresCurrentSourceAndRoles) {
  // The fixture supplies a previously completed numerical result directly;
  // this exercises its production reuse gate, not construction of the theorem.
  // Real four/six-consumer GOTOFF fixtures exercise that construction
  // separately.
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  for (unsigned Variant = 0; Variant < 23; ++Variant) {
    SCOPED_TRACE(Variant);
    CFGBuilder B;
    Access::RoleInfo Info;
    std::set<va_t> Protected{0x4000};
    std::set<va_t> Known{0x800};
    B.setProtectedJumpTableRelocationSlots(&Protected);
    B.setKnownFuncEntries(&Known);
    const auto Proof = Access::seedFiniteJointReuse(B, Image, Info);
    size_t Remaining = 1000000;
    bool Incomplete = false;
    ASSERT_TRUE(
        Access::reuseFiniteJoint(B, Proof, Info, Remaining, Incomplete));
    ASSERT_FALSE(Incomplete);
    const size_t Work = 1000000 - Remaining;
    Remaining = Work;
    EXPECT_TRUE(
        Access::reuseFiniteJoint(B, Proof, Info, Remaining, Incomplete));
    EXPECT_EQ(Remaining, 0u);
    Remaining = Work - 1;
    EXPECT_FALSE(
        Access::reuseFiniteJoint(B, Proof, Info, Remaining, Incomplete));
    EXPECT_TRUE(Incomplete);
    Incomplete = false;
    if (Variant < 8 || Variant >= 19)
      Access::mutateFiniteJointSource(B, Variant < 8 ? Variant : Variant - 11);
    else if (Variant == 8)
      ++Info.IndexUseSeq;
    else if (Variant == 9)
      Info.IndexValueDefinedAtUse = true;
    else if (Variant == 10)
      ++Info.TargetLoads.front().Seq;
    else if (Variant == 11)
      ++Info.LoadRoles.front().AddressIndex.Seq;
    else if (Variant == 12)
      ++Info.LoadRoles.front().AddressScale;
    else if (Variant == 13)
      ++Info.TableLoadSeq;
    else if (Variant == 14)
      ++Info.BaseAddr;
    else if (Variant == 15)
      Info.IndexValueAlternatives = {{Info.IndexValueAtUse, Info.IndexUseAddr,
                                      Info.IndexUseSeq + 1, false}};
    else if (Variant == 16)
      Protected = {0x4004};
    else if (Variant == 17)
      Known = {0x900};
    else
      ++Info.PhysicalCapacity;
    for (unsigned Repeat = 0; Repeat < 2; ++Repeat) {
      Remaining = 1000000;
      EXPECT_FALSE(
          Access::reuseFiniteJoint(B, Proof, Info, Remaining, Incomplete));
      EXPECT_FALSE(Incomplete);
    }
  }
}

TEST(ResolverLoadRoles, LocalTargetDoesNotRebuildUnrelatedFunctionState) {
  for (Arch Target : {Arch::X64, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Bitness::Bits64;
    CFGBuilder B;
    const auto Info =
        Access::seedLocalTarget(B, Image, Access::LocalTargetCase::Valid, true);
    const auto Cold = Access::localTarget(B, Info, 10000);
    ASSERT_TRUE(Cold.Complete);
    EXPECT_EQ(Cold.Values, std::vector<bool>({true}));
    EXPECT_EQ(Access::localTarget(B, Info, 10000), Cold);
    const auto Exhausted = Access::localTarget(B, Info, 1);
    EXPECT_FALSE(Exhausted.Complete);
    EXPECT_EQ(Exhausted.Values, std::vector<bool>({false}));
  }
}

TEST(ResolverLoadRoles, OriginalAddressUsesAClosedLocalBase) {
  for (bool UnknownBase : {false, true}) {
    auto Image = image();
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    CFGBuilder B;
    Access::seedLocalTarget(B, Image, Access::LocalTargetCase::Valid, true);
    const auto Result = Access::localOriginalAddress(B, UnknownBase, 10000);
    if (!UnknownBase)
      EXPECT_TRUE(Result.Complete);
    EXPECT_EQ(Result.Values, std::vector<bool>({!UnknownBase}));
  }
}

TEST(ResolverLoadRoles, LocalTargetStillRequiresEveryPathAndExactTransform) {
  for (Arch Target : {Arch::X64, Arch::AArch64})
    for (auto Kind :
         {Access::LocalTargetCase::WrongExtension,
          Access::LocalTargetCase::Clobbered,
          Access::LocalTargetCase::BypassLoad, Access::LocalTargetCase::Call}) {
      SCOPED_TRACE(static_cast<int>(Kind));
      auto Image = image();
      Image.Arch = Target;
      Image.Bits = Bitness::Bits64;
      CFGBuilder B;
      const auto Info = Access::seedLocalTarget(B, Image, Kind, false);
      const auto Result = Access::localTarget(B, Info, 1000000);
      EXPECT_EQ(Result.Values, std::vector<bool>({false}));
    }
}

TEST(ResolverLoadRoles, RestrictedReplayDoesNotBorrowTheGroupHypothesis) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  CFGBuilder B;
  const auto Fixture = Access::seedRoleReplay(B, Image);
  const auto Hypothesis =
      Access::replayRoles(B, Fixture.Info, Fixture.Hypothesis, false);
  ASSERT_TRUE(Hypothesis.Complete);
  EXPECT_EQ(Hypothesis.Values, (std::vector<bool>{false, false}));
  const auto Restricted =
      Access::replayRoles(B, Fixture.Info, Fixture.Restricted, false);
  ASSERT_TRUE(Restricted.Complete);
  EXPECT_EQ(Restricted.Values, (std::vector<bool>{true, true}));
  EXPECT_EQ(Access::replayRoles(B, Fixture.Info, Fixture.Restricted, false),
            Restricted);
  // Ordinary group queries retain their preceding-phase H. A supplied map
  // does not silently opt them out of the enclosing group's proof context.
  const auto Group =
      Access::replayRoles(B, Fixture.Info, Fixture.Restricted, true);
  EXPECT_TRUE(Group.Complete);
  EXPECT_EQ(Group.Values, Hypothesis.Values);
  Access::clear(B);
  EXPECT_EQ(Access::replayRoles(B, Fixture.Info, Fixture.Restricted, false),
            Restricted);
}

TEST(ResolverFiniteControl, ProvisionalNonmemberCannotHideOutOfRangeStore) {
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  CFGBuilder B;
  const auto Fixture = Access::seedFiniteControl(B, Image);
  const auto Apparent = Access::finiteSelectors(B, Fixture);
  ASSERT_TRUE(Apparent.Complete);
  EXPECT_EQ(Apparent.Values, (std::vector<bool>{true, true}));
  EXPECT_EQ(Apparent.Masks, (std::vector<uint64_t>{3, 3}));
  const auto Legacy = Access::finiteControl(B, Fixture, false);
  ASSERT_TRUE(Legacy.Complete);
  EXPECT_TRUE(Legacy.Closed);
  EXPECT_FALSE(Legacy.Reachable.count(0x140));
  const auto Strict = Access::finiteControl(B, Fixture);
  EXPECT_TRUE(Strict.Complete);
  EXPECT_FALSE(Strict.Closed);
  EXPECT_EQ(Strict.Reachable, Legacy.Reachable);
  EXPECT_EQ(Access::finiteControl(B, Fixture), Strict);
  Access::clear(B);
  EXPECT_EQ(Access::finiteControl(B, Fixture), Strict);
  // A second real target reaches STORE 2. Merely listing some targets cannot
  // provide completeness; exposing the omitted STORE also breaks the domain.
  Access::exposeFiniteControlStore(B);
  const auto Exposed = Access::finiteSelectors(B, Fixture);
  ASSERT_TRUE(Exposed.Complete);
  EXPECT_EQ(Exposed.Values, (std::vector<bool>{false, false}));
  EXPECT_EQ(Exposed.Masks, (std::vector<uint64_t>{0, 0}));
  const auto WithStore = Access::finiteControl(B, Fixture);
  EXPECT_TRUE(WithStore.Complete);
  EXPECT_FALSE(WithStore.Closed);
  EXPECT_TRUE(WithStore.Reachable.count(0x140));
  Access::clear(B);
  EXPECT_EQ(Access::finiteSelectors(B, Fixture), Exposed);
}

TEST(ResolverFiniteControl, CompleteDirectControlPreservesMembersAndBudgets) {
  for (auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    auto Image = image();
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    Image.Format = Format;
    CFGBuilder B;
    const auto Fixture = Access::seedFiniteControl(B, Image);
    Access::makeFiniteControlDirect(B);
    const auto Numeric = Access::finiteSelectors(B, Fixture);
    ASSERT_TRUE(Numeric.Complete);
    ASSERT_EQ(Numeric.Values, (std::vector<bool>{true, true}));
    const auto Whole = Access::finiteControl(B, Fixture);
    ASSERT_TRUE(Whole.Complete);
    ASSERT_TRUE(Whole.Closed);
    ASSERT_TRUE(Whole.Reachable.count(0x193)); // Indirect RET remains an exit.
    ASSERT_FALSE(Whole.Reachable.count(0x140));
    const size_t Work = 1000000 - Whole.Remaining;
    ASSERT_GT(Work, 0u);
    const auto Exact = Access::finiteControl(B, Fixture, true, Work);
    EXPECT_TRUE(Exact.Complete);
    EXPECT_TRUE(Exact.Closed);
    EXPECT_EQ(Exact.Reachable, Whole.Reachable);
    EXPECT_EQ(Exact.Remaining, 0u);
    const auto Short = Access::finiteControl(B, Fixture, true, Work - 1);
    EXPECT_FALSE(Short.Complete);
    EXPECT_FALSE(Short.Closed);
    EXPECT_TRUE(Short.Reachable.empty());
    EXPECT_EQ(Short.Remaining, 0u);
    EXPECT_EQ(Access::finiteControl(B, Fixture), Whole);
    Access::clear(B);
    EXPECT_EQ(Access::finiteControl(B, Fixture), Whole);
  }
}

TEST(ResolverFiniteControl, EverySuppliedRootMustBeAnExactModeledEntry) {
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  for (unsigned Variant = 0; Variant < 6; ++Variant) {
    SCOPED_TRACE(Variant);
    CFGBuilder B;
    auto Fixture = Access::seedFiniteControl(B, Image);
    Access::makeFiniteControlDirect(B);
    ASSERT_TRUE(Access::finiteControl(B, Fixture).Closed);
    Access::malformedFiniteControlRoot(B, Fixture, Variant);
    const auto Result = Access::finiteControl(B, Fixture);
    EXPECT_TRUE(Result.Complete);
    EXPECT_FALSE(Result.Closed);
    EXPECT_EQ(Access::finiteControl(B, Fixture), Result);
    Access::clear(B);
    EXPECT_EQ(Access::finiteControl(B, Fixture), Result);
    if (Variant == 2) {
      Access::modelFiniteControlInteriorRoot(B);
      const auto Modeled = Access::finiteControl(B, Fixture);
      EXPECT_TRUE(Modeled.Complete);
      EXPECT_TRUE(Modeled.Closed);
    }
  }
}

TEST(ResolverFiniteControl, MemberMapCannotHideAMalformedEarlierBranch) {
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  CFGBuilder B;
  auto Fixture = Access::seedFiniteControl(B, Image);
  Access::makeFiniteControlDirect(B);
  ASSERT_TRUE(Access::finiteControl(B, Fixture).Closed);
  Access::hideFiniteControlBranchBeforeLast(B, Fixture);
  const auto Result = Access::finiteControl(B, Fixture);
  EXPECT_TRUE(Result.Complete);
  EXPECT_FALSE(Result.Closed);
}

TEST(ResolverFiniteControl, ConditionalRootsNeedTheirOwnAdmission) {
  auto Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  CFGBuilder B;
  const auto Fixture = Access::seedFiniteControl(B, Image);
  Access::makeFiniteControlDirect(B);
  ASSERT_TRUE(Access::finiteControl(B, Fixture).Closed);
  // The ordinary graph may skip a conditional code root with no modeled
  // block. The narrow joint owner must not borrow that omission as closure.
  Access::omitFiniteControlConditionalRoot(B);
  const auto Legacy = Access::finiteControl(B, Fixture, false);
  ASSERT_TRUE(Legacy.Complete);
  EXPECT_TRUE(Legacy.Closed);
  const auto Strict = Access::finiteControl(B, Fixture);
  EXPECT_TRUE(Strict.Complete);
  EXPECT_FALSE(Strict.Closed);
  EXPECT_EQ(Strict.Reachable, Legacy.Reachable);
  EXPECT_FALSE(Strict.Reachable.count(0x140));
  Access::clear(B);
  EXPECT_EQ(Access::finiteControl(B, Fixture), Strict);
}

TEST(ResolverPendingCycles, BatchAndSingleQueriesIncludeTheLateLoopDefinition) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool Memory : {false, true})
        for (bool Reverse : {false, true}) {
          SCOPED_TRACE(static_cast<unsigned>(Architecture));
          SCOPED_TRACE(static_cast<unsigned>(Format));
          SCOPED_TRACE(Memory);
          SCOPED_TRACE(Reverse);
          auto Image = image();
          Image.Arch = Architecture;
          Image.Bits = Architecture == Arch::X86 || Architecture == Arch::ARM
                           ? Bitness::Bits32
                           : Bitness::Bits64;
          Image.Format = Format;
          CFGBuilder B;
          auto Queries = Access::seedPendingCycle(B, Image, Memory);
          if (Reverse)
            std::reverse(Queries.begin(), Queries.end());
          const auto Both =
              Access::batch(B, Queries, 10000000, 0, 0, true, true, true);
          ASSERT_TRUE(Both.Complete);
          EXPECT_EQ(Both.Values, (std::vector<bool>{true, true}));
          EXPECT_EQ(Both.Masks, (std::vector<uint64_t>{20, 20}));
          EXPECT_EQ(Both, Access::batch(B, Queries, 10000000, 0, 0, true, true,
                                        true));
          for (const auto &Q : Queries) {
            CFGBuilder Single;
            Access::seedPendingCycle(Single, Image, Memory);
            const auto One =
                Access::batch(Single, {Q}, 10000000, 0, 0, true, true, true);
            ASSERT_TRUE(One.Complete);
            EXPECT_EQ(One.Masks, (std::vector<uint64_t>{20}));
          }
          for (auto &Q : Queries) {
            Q.Relation = Access::Relation::UnsignedLessThan;
            Q.UnsignedUpperBound = 4;
          }
          const auto Bound = Access::batch(B, Queries);
          ASSERT_TRUE(Bound.Complete);
          EXPECT_EQ(Bound.Values, (std::vector<bool>{false, false}));
        }
}

TEST(ResolverPendingCycles, ChangingModesReopensRegisterAndFrameWalks) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  for (bool Memory : {false, true}) {
    SCOPED_TRACE(Memory);
    CFGBuilder B;
    auto Q = Access::seedPendingCycle(B, Image, Memory);
    auto Bound = Q.front();
    Bound.Relation = Access::Relation::UnsignedLessThan;
    Bound.UnsignedUpperBound = 4;
    // The late loop value 4 must survive both a change of policy and the
    // return to the original mode in the same batch.
    const std::vector<Access::Query> Queries{Q.front(), Bound, Q.back()};
    constexpr size_t Budget = 10000000;
    const auto Full = Access::batch(B, Queries, Budget, 0, 0, true, true, true);
    ASSERT_TRUE(Full.Complete);
    EXPECT_EQ(Full.Values, (std::vector<bool>{true, false, true}));
    ASSERT_EQ(Full.Masks.size(), 3u);
    EXPECT_EQ(Full.Masks.front(), 20u);
    EXPECT_EQ(Full.Masks.back(), 20u);
    const size_t Work = Budget - Full.Remaining;
    ASSERT_GT(Work, 0u);
    for (size_t Limit : {Work - 1, Work, Work + 1}) {
      CFGBuilder Cold;
      Access::seedPendingCycle(Cold, Image, Memory);
      EXPECT_EQ(Access::batch(B, Queries, Limit, 0, 0, true, true, true),
                Access::batch(Cold, Queries, Limit, 0, 0, true, true, true));
    }
  }
}

TEST(ResolverPendingCycles, RealUpdatesCannotBecomeTransparentBackedges) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (bool Memory : {false, true}) {
      auto Image = image();
      Image.Arch = Architecture;
      Image.Bits = Architecture == Arch::X86 || Architecture == Arch::ARM
                       ? Bitness::Bits32
                       : Bitness::Bits64;
      Image.Format = BinaryFormat::ELF;
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Memory);
      CFGBuilder B;
      auto Queries = Access::seedPendingCycle(B, Image, Memory, true);
      for (auto &Q : Queries) {
        Q.Relation = Access::Relation::UnsignedLessThan;
        Q.UnsignedUpperBound = 4;
      }
      const auto Bound = Access::batch(B, Queries);
      EXPECT_EQ(Bound.Values, (std::vector<bool>{false, false}));
    }
}

TEST(ResolverPendingCycles, WarmAndColdLimitsKeepTheSameTransaction) {
  auto Image = image();
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  for (bool Memory : {false, true}) {
    CFGBuilder Warm;
    const auto Queries = Access::seedPendingCycle(Warm, Image, Memory);
    constexpr size_t Budget = 10000000;
    const auto Complete =
        Access::batch(Warm, Queries, Budget, 0, 0, true, true, true);
    ASSERT_TRUE(Complete.Complete);
    const size_t Work = Budget - Complete.Remaining;
    ASSERT_GT(Work, 0u);
    for (size_t Limit : {size_t{0}, Work - 1, Work, Work + 1, Budget})
      for (uint32_t Depth : {1u, 2u, 4u, 8u, 64u}) {
        CFGBuilder Cold;
        Access::seedPendingCycle(Cold, Image, Memory);
        EXPECT_EQ(
            Access::batch(Warm, Queries, Limit, Depth, 0, true, true, true),
            Access::batch(Cold, Queries, Limit, Depth, 0, true, true, true));
      }
  }
}

TEST(ResolverPredicateDemand, UnusedLocalShapesDoNotExpandTheirOperands) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (NdOp Opcode :
         {NdOp::BOOL_AND, NdOp::BOOL_OR, NdOp::BOOL_XOR, NdOp::INT_SLESS,
          NdOp::INT_SLESSEQUAL, NdOp::INT_LESS, NdOp::INT_LESSEQUAL})
      for (unsigned Variant : {0u, 1u, 2u}) {
        SCOPED_TRACE(static_cast<unsigned>(Architecture));
        SCOPED_TRACE(static_cast<unsigned>(Opcode));
        SCOPED_TRACE(Variant);
        auto Image = image();
        Image.Arch = Architecture;
        Image.Bits = Architecture == Arch::X86 || Architecture == Arch::ARM
                         ? Bitness::Bits32
                         : Bitness::Bits64;
        CFGBuilder B;
        const auto Q = Access::seedUnusedPredicate(B, Image, Opcode, Variant);
        const auto A = Access::batch(B, {Q});
        EXPECT_TRUE(A.Complete);
        EXPECT_EQ(A.Values, (std::vector<bool>{true}));
      }
}

TEST(ResolverPredicateDemand, NeededAndUncertainShapesKeepTheCompleteWalk) {
  auto Image = image();
  for (NdOp Opcode :
       {NdOp::BOOL_AND, NdOp::BOOL_OR, NdOp::INT_LESS, NdOp::INT_LESSEQUAL,
        NdOp::INT_EQUAL, NdOp::INT_NOTEQUAL}) {
    SCOPED_TRACE(static_cast<unsigned>(Opcode));
    CFGBuilder B;
    auto Q = Access::seedUnusedPredicate(B, Image, Opcode);
    Q.Relation = Opcode == NdOp::BOOL_AND || Opcode == NdOp::BOOL_OR
                     ? Access::Relation::JoinedUnsignedFeasibleSet
                     : Access::Relation::UnsignedFeasibleSet;
    const auto A = Access::batch(B, {Q}, 1000000, 0, 0, true, true, true);
    EXPECT_FALSE(A.Complete);
    EXPECT_EQ(A.QueryComplete, (std::vector<bool>{false}));
  }
  for (unsigned Variant : {3u, 4u, 5u}) {
    SCOPED_TRACE(Variant);
    CFGBuilder B;
    const auto Q =
        Access::seedUnusedPredicate(B, Image, NdOp::BOOL_AND, Variant);
    EXPECT_FALSE(Access::batch(B, {Q}).Complete);
  }
}

TEST(ResolverPredicateDemand, RepeatedEdgesRecheckModeAndPayTheSameScan) {
  auto Image = image();
  constexpr size_t Budget = 1000000;
  CFGBuilder Warm;
  auto Q = Access::seedUnusedPredicate(Warm, Image, NdOp::INT_LESS, 1);
  const auto Seed = Access::batch(Warm, {Q}, Budget);
  ASSERT_TRUE(Seed.Complete);
  // Change the query so an exact batch hit cannot mask a stale edge decision.
  Q.UnsignedUpperBound = 5;
  auto Cold = [&](size_t Limit) {
    CFGBuilder B;
    Access::seedUnusedPredicate(B, Image, NdOp::INT_LESS, 1);
    return Access::batch(B, {Q}, Limit, 0, 0, true, true, true);
  };
  const auto Full = Cold(Budget);
  ASSERT_TRUE(Full.Complete);
  const size_t Work = Budget - Full.Remaining;
  ASSERT_GT(Work, 0u);
  for (size_t Limit : {Work - 1, Work, Work + 1, Budget})
    EXPECT_EQ(Access::batch(Warm, {Q}, Limit, 0, 0, true, true, true),
              Cold(Limit));

  // Equality ignores the comparison, but the finite set needs its operand.
  // Walking the deep operand must still report an incomplete proof.
  Q.Relation = Access::Relation::UnsignedFeasibleSet;
  auto Needed = Access::batch(Warm, {Q}, Budget, 0, 0, true, true, true);
  EXPECT_FALSE(Needed.Complete);
  EXPECT_EQ(Needed, Cold(Budget));
  Q.Relation = Access::Relation::UnsignedLessThan;
  Q.UnsignedUpperBound = 6;
  EXPECT_EQ(Access::batch(Warm, {Q}, Budget, 0, 0, true, true, true),
            Cold(Budget));
}

TEST(ResolverPredicateDemand, PolicyChangesAndBudgetsAgreeColdAndWarm) {
  auto Image = image();
  CFGBuilder Warm;
  auto Q = Access::seedUnusedPredicate(Warm, Image, NdOp::INT_LESS, 2);
  constexpr size_t Budget = 1000000;
  const auto A = Access::batch(Warm, {Q}, Budget);
  ASSERT_TRUE(A.Complete);
  const size_t Work = Budget - A.Remaining;
  ASSERT_GT(Work, 0u);
  for (auto Relation : {Access::Relation::UnsignedLessThan,
                        Access::Relation::UnsignedFeasibleSet,
                        Access::Relation::JoinedUnsignedFeasibleSet,
                        Access::Relation::UnsignedLessThan}) {
    Q.Relation = Relation;
    for (size_t Limit : {size_t{0}, Work - 1, Work, Work + 1, Budget})
      for (uint32_t Depth : {1u, 2u, 4u, 64u}) {
        CFGBuilder Cold;
        Access::seedUnusedPredicate(Cold, Image, NdOp::INT_LESS, 2);
        EXPECT_EQ(Access::batch(Warm, {Q}, Limit, Depth, 0, true, true, true),
                  Access::batch(Cold, {Q}, Limit, Depth, 0, true, true, true));
      }
  }
}

TEST(ResolverGuardPredicates, GuardedBoundsDoNotClaimFiniteJoinOwnership) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    CFGBuilder B;
    auto Guarded = Access::seedJoinedGuard(B, Image, kGuardedBoundStraightLine);
    Guarded.Relation = Access::Relation::GuardedUnsignedLessThan;
    Guarded.UnsignedUpperBound = kGuardedBoundEnvelope;
    auto Cheap = Guarded;
    Cheap.Relation = Access::Relation::UnsignedLessThan;
    auto Join = Guarded;
    Join.Relation = Access::Relation::JoinedUnsignedFeasibleSet;
    const std::vector<Access::Query> Queries{Cheap, Guarded, Join, Guarded,
                                             Cheap};
    const auto Answer =
        Access::batch(B, Queries, kGuardedBoundBudget, 0, 0, true, true, true);
    ASSERT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values,
              (std::vector<bool>{false, true, false, true, false}));
    EXPECT_EQ(Answer.Masks, std::vector<uint64_t>(Queries.size(), 0));
    EXPECT_EQ(
        Access::batch(B, Queries, kGuardedBoundBudget, 0, 0, true, true, true),
        Answer);
    Access::clear(B);
    EXPECT_EQ(
        Access::batch(B, Queries, kGuardedBoundBudget, 0, 0, true, true, true),
        Answer);
    Guarded.UnsignedUpperBound = kGuardedBoundLargeEnvelope;
    const auto Large = Access::batch(B, {Guarded}, kGuardedBoundBudget, 0, 0,
                                     true, true, true);
    ASSERT_TRUE(Large.Complete);
    EXPECT_EQ(Large.Values, (std::vector<bool>{true}));
    EXPECT_EQ(Large.Masks, (std::vector<uint64_t>{0}));
  }
}

TEST(ResolverGuardPredicates, EarlierFiltersDoNotHideADominatingBound) {
  auto Image = image();
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  for (unsigned Variant : {9u, 10u}) {
    SCOPED_TRACE(Variant);
    CFGBuilder B;
    auto Q = Access::seedJoinedGuard(B, Image, Variant);
    Q.Relation = Access::Relation::GuardedUnsignedLessThan;
    Q.UnsignedUpperBound = kGuardedBoundEnvelope;
    const auto Answer =
        Access::batch(B, {Q}, kGuardedBoundBudget, 0, 0, true, true, true);
    ASSERT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{Variant == 9}));
    EXPECT_EQ(
        Access::batch(B, {Q}, kGuardedBoundBudget, 0, 0, true, true, true),
        Answer);
  }
}

TEST(ResolverGuardPredicates, IdenticalIncomingValuesKeepTheirJoinEvidence) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    CFGBuilder Warm;
    const auto Q = Access::seedJoinedGuard(Warm, Image, 8);
    const auto Answer =
        Access::batch(Warm, {Q}, kGuardedBoundBudget, 0, 0, true, true, true);
    ASSERT_TRUE(Answer.Complete);
    EXPECT_EQ(Answer.Values, (std::vector<bool>{true}));
    EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{7}));
    const size_t Work = kGuardedBoundBudget - Answer.Remaining;
    ASSERT_GT(Work, 0u);
    for (size_t Budget : {size_t{0}, Work - 1, Work, Work + 1}) {
      CFGBuilder Cold;
      Access::seedJoinedGuard(Cold, Image, 8);
      EXPECT_EQ(Access::batch(Warm, {Q}, Budget, 0, 0, true, true, true),
                Access::batch(Cold, {Q}, Budget, 0, 0, true, true, true));
    }
  }
}

TEST(ResolverGuardPredicates,
     GuardedBoundsRejectChangedUnboundedAndUnguardedLanes) {
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Image = image();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X64 || Target == Arch::AArch64
                     ? Bitness::Bits64
                     : Bitness::Bits32;
    for (unsigned Variant : {1u, 2u, 3u, 4u, 5u, kGuardedBoundNarrowGuard}) {
      if (Variant == kGuardedBoundNarrowGuard &&
          Image.getPointerSize() == kGuardedBoundWordBytes)
        continue;
      SCOPED_TRACE(static_cast<unsigned>(Target));
      SCOPED_TRACE(Variant);
      CFGBuilder B;
      auto Query = Access::seedJoinedGuard(B, Image, Variant);
      Query.Relation = Access::Relation::GuardedUnsignedLessThan;
      Query.UnsignedUpperBound = kGuardedBoundEnvelope;
      const auto Answer = Access::batch(B, {Query}, kGuardedBoundBudget, 0, 0,
                                        true, true, true);
      EXPECT_EQ(Answer.Values, (std::vector<bool>{false}));
      EXPECT_EQ(Answer.Masks, (std::vector<uint64_t>{0}));
      EXPECT_EQ(Access::batch(B, {Query}, kGuardedBoundBudget, 0, 0, true, true,
                              true),
                Answer);
    }
  }
}

} // namespace
