//===- COFFSEHFaults.cpp - Values C keeps over a faulting __try -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Finds the `__try`s in which a fault enters an `__except` whose code still
/// needs a value from before the `__try`, or one Clang may compute there.
//===----------------------------------------------------------------------===//

#include "COFFSEHFaults.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/TargetParser/Triple.h"

#include <limits>
#include <optional>

namespace neverd::c_stub {

bool ConstantComputations::spanFault(size_t Handler) const {
  std::vector<llvm::SmallVector<size_t, 2>> Previous(Next.size());
  for (size_t From = 0; From < Next.size(); ++From)
    for (const size_t To : Next[From])
      Previous[To].push_back(From);
  const auto Reach = [](const auto &Edges, size_t Start) {
    std::vector<bool> Seen(Edges.size(), false);
    std::vector<size_t> Work(Edges[Start].begin(), Edges[Start].end());
    while (!Work.empty()) {
      const size_t At = Work.back();
      Work.pop_back();
      if (Seen[At])
        continue;
      Seen[At] = true;
      Work.insert(Work.end(), Edges[At].begin(), Edges[At].end());
    }
    return Seen;
  };
  const std::vector<bool> Before = Reach(Previous, Handler);
  // What a loop does not change is computed before it.
  if (Before[Handler])
    return true;
  std::vector<bool> Behind = Reach(Next, Handler);
  Behind[Handler] = true;

  // The point every way to a point passes last, by Cooper, Harvey and
  // Kennedy's walk over the points in reverse postorder.
  constexpr size_t None = std::numeric_limits<size_t>::max();
  std::vector<size_t> Order, Rank(Next.size(), None);
  std::vector<std::pair<size_t, size_t>> Path{{0, 0}};
  std::vector<bool> Entered(Next.size(), false);
  Entered[0] = true;
  while (!Path.empty()) {
    auto &[At, Edge] = Path.back();
    if (Edge < Next[At].size()) {
      const size_t To = Next[At][Edge++];
      if (!Entered[To]) {
        Entered[To] = true;
        Path.push_back({To, 0});
      }
      continue;
    }
    Rank[At] = Order.size();
    Order.push_back(At);
    Path.pop_back();
  }
  std::vector<size_t> Last(Next.size(), None);
  Last[0] = 0;
  const auto Meet = [&](size_t A, size_t B) {
    while (A != B)
      (Rank[A] < Rank[B] ? A : B) = Last[Rank[A] < Rank[B] ? A : B];
    return A;
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (size_t I = Order.size(); I-- > 0;) {
      const size_t At = Order[I];
      if (!At)
        continue;
      size_t Found = None;
      for (const size_t From : Previous[At])
        if (Rank[From] != None && Last[From] != None)
          Found = Found == None ? From : Meet(Found, From);
      if (Found != Last[At]) {
        Last[At] = Found;
        Changed = true;
      }
    }
  }

  const auto Spans = [&](const std::vector<size_t> &Uses,
                         const std::vector<size_t> &More = {}) {
    size_t Common = None;
    bool Serves = false;
    for (const std::vector<size_t> *Points : {&Uses, &More})
      for (const size_t At : *Points) {
        if (Rank[At] == None)
          continue;
        Serves |= Behind[At];
        Common = Common == None ? At : Meet(Common, At);
      }
    return Serves && Before[Common];
  };
  if (Spans(Expanded))
    return true;
  for (const auto &[Constant, Uses] : Needs)
    if (Constant.first == Kind::Address ? Spans(Uses, Expanded) : Spans(Uses))
      return true;
  return false;
}

bool isWideNumber(uint64_t Value, unsigned Bytes, Arch TheArch) {
  if (Bytes > sizeof(Value))
    return true;
  const int64_t Signed = llvm::SignExtend64(Value, Bytes * 8);
  Value = Signed & llvm::maskTrailingOnes<uint64_t>(Bytes * 8);
  switch (TheArch) {
  case Arch::X86:
    return false;
  case Arch::X64:
    return !llvm::isInt<32>(Signed) && !llvm::isUInt<32>(Value);
  default:
    return !llvm::isUInt<16>(Value) && !llvm::isUInt<16>(~Signed);
  }
}

bool isCompilerKnownRoutine(llvm::StringRef Name) {
  static const llvm::TargetLibraryInfoImpl Library{
      llvm::Triple("x86_64-pc-windows-msvc")};
  // What Clang expands of Microsoft's own.
  static constexpr llvm::StringLiteral Expanded[] = {
      "_BitScan",   "_Interlocked", "_abnormal_termination",
      "_alloca",    "_bittest",     "_byteswap_",
      "_exception", "_lrot",        "_rot",
      "_setjmp"};
  llvm::LibFunc Known;
  return Name.starts_with("__builtin_") || Library.getLibFunc(Name, Known) ||
         llvm::any_of(Expanded, [&](llvm::StringRef Begin) {
           return Name.starts_with(Begin);
         });
}

namespace {

/// Whether a call prints as one the compiler keeps.
using CallsOut = llvm::function_ref<bool(const llvm::CallBase &)>;

using Blocks = llvm::SmallPtrSet<const llvm::BasicBlock *, 16>;
using Values = llvm::SmallPtrSet<const llvm::Value *, 16>;

/// The dispatch \p Resume leaves.
const llvm::CatchSwitchInst &dispatchOf(const llvm::CatchReturnInst &Resume) {
  return *Resume.getCatchPad()->getCatchSwitch();
}

/// The blocks \p Dispatch guards. None where no marker tells. What a handler
/// in them goes on to has a marker of its own.
Blocks guardedBlocks(const llvm::CatchSwitchInst &Dispatch) {
  const llvm::BasicBlock *Pad = Dispatch.getParent();
  const auto Marks = [&](const llvm::BasicBlock &BB, llvm::Intrinsic::ID ID) {
    const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
    return Invoke && Invoke->getIntrinsicID() == ID &&
           Invoke->getUnwindDest() == Pad;
  };
  Blocks Guarded;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work;
  for (const llvm::BasicBlock *From : llvm::predecessors(Pad))
    if (Marks(*From, llvm::Intrinsic::seh_try_begin))
      Work.push_back(
          llvm::cast<llvm::InvokeInst>(From->getTerminator())->getNormalDest());
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    if (BB->isEHPad() || !Guarded.insert(BB).second ||
        Marks(*BB, llvm::Intrinsic::seh_try_end))
      continue;
    llvm::append_range(Work, llvm::successors(BB));
  }
  return Guarded;
}

/// Whether \p Inst, printed in the block it is in, is there for what it does.
bool printsInPlace(const llvm::Instruction &Inst, CallsOut Kept) {
  if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
    return Kept(*Call);
  if (Inst.isTerminator())
    return true;
  const llvm::Value *Pointer = llvm::getLoadStorePointerOperand(&Inst);
  return Pointer &&
         !llvm::isa<llvm::AllocaInst>(llvm::getUnderlyingObject(Pointer));
}

/// The values from elsewhere that the code of \p Guarded names in C.
Values namedIn(const Blocks &Guarded, CallsOut Kept) {
  Values Named, Seen;
  llvm::SmallVector<const llvm::Value *, 16> Work;
  const auto Add = [&](const llvm::User &Of) {
    for (const llvm::Use &Operand : Of.operands())
      if (Seen.insert(Operand).second)
        Work.push_back(Operand);
  };
  for (const llvm::BasicBlock *BB : Guarded)
    for (const llvm::Instruction &Inst : *BB)
      if (printsInPlace(Inst, Kept))
        Add(Inst);
  while (!Work.empty()) {
    const llvm::Value *Value = Work.pop_back_val();
    const auto *Inst = llvm::dyn_cast<llvm::Instruction>(Value);
    if (!Inst || !Guarded.contains(Inst->getParent()))
      Named.insert(Value);
    // A PHI reads its operands on the ways to it.
    else if (!llvm::isa<llvm::PHINode>(Inst))
      Add(*Inst);
  }
  return Named;
}

using Kind = ConstantComputations::Kind;

/// Tell \p Into what \p Point needs for the constant \p Value.
void needConstant(ConstantComputations &Into, size_t Point,
                  const llvm::Constant &Value, Arch TheArch) {
  if (const auto *Global = llvm::dyn_cast<llvm::GlobalValue>(&Value)) {
    Into.need(Point, Kind::Address, reinterpret_cast<uintptr_t>(Global));
  } else if (const auto *Integer = llvm::dyn_cast<llvm::ConstantInt>(&Value)) {
    if (Integer->getBitWidth() > 64 ||
        isWideNumber(Integer->getZExtValue(),
                     llvm::divideCeil(Integer->getBitWidth(), 8), TheArch))
      Into.need(Point, Kind::Number, reinterpret_cast<uintptr_t>(Integer));
  } else if (const auto *Expression =
                 llvm::dyn_cast<llvm::ConstantExpr>(&Value)) {
    for (const llvm::Use &Part : Expression->operands())
      needConstant(Into, Point, *llvm::cast<llvm::Constant>(Part), TheArch);
  } else if (!Value.isNullValue() && (Value.getType()->isFPOrFPVectorTy() ||
                                      Value.getType()->isVectorTy())) {
    Into.need(Point, Kind::Number, reinterpret_cast<uintptr_t>(&Value));
  }
}

/// The constants \p Fn, whose blocks \p At numbers, computes in C.
ConstantComputations
constantsOf(const llvm::Function &Fn, Arch TheArch,
            const llvm::DenseMap<const llvm::BasicBlock *, size_t> &At) {
  ConstantComputations Constants(Fn.size());
  for (const llvm::BasicBlock &BB : Fn) {
    const size_t Here = At.at(&BB);
    for (const llvm::BasicBlock *Next : llvm::successors(&BB))
      Constants.go(Here, At.at(Next));
    for (const llvm::Instruction &Inst : BB) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
      // The marks of the scopes and their filters are no code of this body.
      if (llvm::isa<llvm::FuncletPadInst>(Inst) ||
          (Call && llvm::isa<llvm::IntrinsicInst>(Call) &&
           Call->getType()->isTokenTy()))
        continue;
      if (Call)
        if (const llvm::Function *Callee = Call->getCalledFunction();
            Callee && !Callee->isDeclaration())
          Constants.expand(Here);
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
      for (const llvm::Use &Operand : Inst.operands()) {
        const auto *Value = llvm::dyn_cast<llvm::Constant>(Operand);
        if (!Value || (Call && !Call->isArgOperand(&Operand)))
          continue;
        // A PHI reads its operand at the end of the block it comes from.
        const size_t Point = Phi ? At.at(Phi->getIncomingBlock(Operand)) : Here;
        needConstant(Constants, Point, *Value, TheArch);
        // A division by a number becomes a multiplication by another one.
        const auto *Divisor = llvm::dyn_cast<llvm::ConstantInt>(Value);
        if (Divisor && Inst.isIntDivRem() && Divisor->getBitWidth() > 32)
          Constants.need(Point, Kind::Operation,
                         reinterpret_cast<uintptr_t>(Divisor));
      }
      switch (Inst.getOpcode()) {
      case llvm::Instruction::FNeg:
      case llvm::Instruction::UIToFP:
      case llvm::Instruction::FPToUI:
        Constants.need(Here, Kind::Operation, Inst.getOpcode());
        break;
      default:
        break;
      }
    }
  }
  return Constants;
}

} // namespace

FaultPlan careOverFaults(
    const llvm::Function &Fn, Arch TheArch,
    llvm::function_ref<bool(const llvm::BasicBlock &)> EndsFinally,
    llvm::function_ref<bool(const llvm::Instruction &)> MayRaise,
    llvm::function_ref<std::string(const llvm::CallBase &)> CalleeName) {
  FaultPlan Plan;
  std::optional<llvm::DominatorTree> Dominators;
  std::optional<ConstantComputations> Constants;
  llvm::DenseMap<const llvm::BasicBlock *, size_t> At;
  const auto Kept = [&](const llvm::CallBase &Call) {
    const llvm::Function *Callee = Call.getCalledFunction();
    return !Call.isInlineAsm() && !(Callee && Callee->isIntrinsic()) &&
           !isCompilerKnownRoutine(CalleeName(Call));
  };
  // Whether the code behind \p Resume reads a value from before \p Dispatch
  // that \p Named does not hold.
  const auto LosesValue = [&](const llvm::CatchReturnInst &Resume,
                              const llvm::BasicBlock *Dispatch,
                              const Values &Named) {
    Blocks After;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Work{Resume.getSuccessor()};
    while (!Work.empty()) {
      const llvm::BasicBlock *BB = Work.pop_back_val();
      if (After.insert(BB).second)
        llvm::append_range(Work, llvm::successors(BB));
    }
    if (!Dominators)
      Dominators.emplace(const_cast<llvm::Function &>(Fn));
    for (const llvm::BasicBlock *BB : After)
      for (const llvm::Instruction &Inst : *BB)
        for (const llvm::Use &Operand : Inst.operands()) {
          // A PHI reads its operand at the end of the block it comes from.
          if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
              Phi && !After.contains(Phi->getIncomingBlock(Operand)))
            continue;
          if (Named.contains(Operand))
            continue;
          if (llvm::isa<llvm::Argument>(Operand))
            return true;
          const auto *Value = llvm::dyn_cast<llvm::Instruction>(Operand);
          if (Value && Dominators->dominates(Value->getParent(), Dispatch))
            return true;
        }
    return false;
  };
  for (const llvm::BasicBlock &BB : Fn) {
    const auto *Resume =
        llvm::dyn_cast<llvm::CatchReturnInst>(BB.getTerminator());
    if (!Resume)
      continue;
    const llvm::CatchSwitchInst &Switch = dispatchOf(*Resume);
    const llvm::BasicBlock *Dispatch = Switch.getParent();
    if (EndsFinally(*Dispatch))
      continue;
    const Blocks Guarded = guardedBlocks(Switch);
    if (!Guarded.empty() &&
        llvm::none_of(Guarded, [&](const llvm::BasicBlock *Inside) {
          return llvm::any_of(*Inside, [&](const llvm::Instruction &Inst) {
            const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
            return !(Call && Kept(*Call)) && MayRaise(Inst);
          });
        }))
      continue;
    // Without a call that may enter a handler Clang restores none of the
    // registers that a function called on x86 has to keep.
    if (TheArch != Arch::X86 &&
        !LosesValue(*Resume, Dispatch, namedIn(Guarded, Kept))) {
      if (!Constants) {
        for (const llvm::BasicBlock &Point : Fn)
          At.try_emplace(&Point, At.size());
        Constants.emplace(constantsOf(Fn, TheArch, At));
      }
      if (!Constants->spanFault(At.at(Dispatch))) {
        if (Plan.Care == FaultCare::None)
          Plan.Care = FaultCare::NoInline;
        continue;
      }
    }
    Plan.Care = FaultCare::Held;
    Plan.Held.insert(Dispatch);
  }
  return Plan;
}

} // namespace neverd::c_stub
