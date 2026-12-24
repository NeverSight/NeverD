//===- COFFSEHFaults.cpp - Values C keeps over a faulting __try -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Finds the definitions in which a fault alone enters an `__except` whose
/// code still needs a value from before the `__try`, or one Clang may compute
/// there.
//===----------------------------------------------------------------------===//

#include "COFFSEHFaults.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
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
  llvm::LibFunc Known;
  return Name.starts_with("__builtin_") || Library.getLibFunc(Name, Known);
}

namespace {

/// Whether \p Invoke prints as a call the compiler keeps.
bool callsOut(const llvm::InvokeInst &Invoke) {
  if (Invoke.isInlineAsm())
    return false;
  const llvm::Function *Callee = Invoke.getCalledFunction();
  return !Callee ||
         (!Callee->isIntrinsic() && !isCompilerKnownRoutine(Callee->getName()));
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

FaultCare
careOverFaults(const llvm::Function &Fn, Arch TheArch,
               llvm::function_ref<bool(const llvm::BasicBlock &)> EndsFinally) {
  // The dispatches some call unwinds through, or that a termination handler,
  // a function of its own in C, returns to.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Called;
  auto Enter = [&](const llvm::BasicBlock *Pad) {
    while (Pad && Called.insert(Pad).second) {
      const auto *Dispatch =
          llvm::dyn_cast<llvm::CatchSwitchInst>(Pad->getTerminator());
      Pad = Dispatch ? Dispatch->getUnwindDest() : nullptr;
    }
  };
  llvm::SmallVector<const llvm::CatchReturnInst *, 4> Resumes;
  for (const llvm::BasicBlock &BB : Fn) {
    const llvm::Instruction *Term = BB.getTerminator();
    if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
      if (callsOut(*Invoke))
        Enter(Invoke->getUnwindDest());
    } else if (const auto *End =
                   llvm::dyn_cast<llvm::CleanupReturnInst>(Term)) {
      Enter(End->getUnwindDest());
    } else if (const auto *Resume =
                   llvm::dyn_cast<llvm::CatchReturnInst>(Term)) {
      Resumes.push_back(Resume);
    }
  }
  FaultCare Care = FaultCare::None;
  std::optional<llvm::DominatorTree> Dominators;
  std::optional<ConstantComputations> Constants;
  llvm::DenseMap<const llvm::BasicBlock *, size_t> At;
  for (const llvm::CatchReturnInst *Resume : Resumes) {
    const llvm::BasicBlock *Dispatch =
        Resume->getCatchPad()->getCatchSwitch()->getParent();
    if (Called.contains(Dispatch) || EndsFinally(*Dispatch))
      continue;
    Care = FaultCare::NoInline;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> After;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Work{
        Resume->getSuccessor()};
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
          if (llvm::isa<llvm::Argument>(Operand))
            return FaultCare::InMemory;
          const auto *Value = llvm::dyn_cast<llvm::Instruction>(Operand);
          if (Value && !Value->getType()->isTokenTy() &&
              Dominators->dominates(Value->getParent(), Dispatch))
            return FaultCare::InMemory;
        }
    if (!Constants) {
      for (const llvm::BasicBlock &BB : Fn)
        At.try_emplace(&BB, At.size());
      Constants.emplace(constantsOf(Fn, TheArch, At));
    }
    if (Constants->spanFault(At.at(Dispatch)))
      return FaultCare::InMemory;
  }
  return Care;
}

} // namespace neverd::c_stub
