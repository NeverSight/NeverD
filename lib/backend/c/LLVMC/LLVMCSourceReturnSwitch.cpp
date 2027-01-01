//===- LLVMCSourceReturnSwitch.cpp - Literal result switches --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover one value switch from pure LLVM branches, selects and return PHIs.
///
//===----------------------------------------------------------------------===//

#include "LLVMCWriter.h"

#include "neverd/ir/SourceReturnSwitch.h"

#include "llvm/ADT/StringExtras.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace neverd {
namespace {
using source_regions::SelectorInterval;
using Result = source_regions::ConstantResult<llvm::Instruction>;

/// The optimizer often separates a sparse dispatch into unsigned range
/// checks, small switches and nested selects feeding a single return phi.
/// Only read the chosen operands. A same-sign compare with incompatible
/// operands would introduce poison and cannot justify a source case.
std::optional<bool> test(SelectorInterval &Range, const llvm::Value *Condition,
                         const llvm::Argument *Selector) {
  const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Condition);
  if (!Cmp || Cmp->getOperand(0) != Selector)
    return std::nullopt;
  const auto *C = llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(1));
  if (!C)
    return std::nullopt;
  if (Cmp->hasSameSign()) {
    const uint64_t Sign = UINT64_C(1) << (C->getBitWidth() - 1);
    if ((Range.compare(Sign) >= 0) != C->isNegative())
      return std::nullopt;
  }
  const int Order = Range.compare(C->getZExtValue());
  switch (Cmp->getPredicate()) {
  case llvm::ICmpInst::ICMP_EQ:
    return Order == 0;
  case llvm::ICmpInst::ICMP_NE:
    return Order != 0;
  case llvm::ICmpInst::ICMP_ULT:
    return Order < 0;
  case llvm::ICmpInst::ICMP_ULE:
    return Order <= 0;
  case llvm::ICmpInst::ICMP_UGT:
    return Order > 0;
  case llvm::ICmpInst::ICMP_UGE:
    return Order >= 0;
  default:
    return std::nullopt;
  }
}

std::optional<Result> follow(const llvm::Argument *Selector,
                             SelectorInterval &Range) {
  const llvm::BasicBlock *Pred = nullptr;
  const llvm::BasicBlock *BB = &Selector->getParent()->getEntryBlock();
  const llvm::Instruction *Site = nullptr;
  while (Range.step()) {
    const auto *Term = BB->getTerminator();
    if (const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Term)) {
      const llvm::Value *V = Ret->getReturnValue();
      if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(V)) {
        if (Phi->getParent() != BB || !Pred)
          return std::nullopt;
        V = Phi->getIncomingValueForBlock(Pred);
      }
      while (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(V)) {
        if (!Range.step())
          return std::nullopt;
        auto Yes = test(Range, Select->getCondition(), Selector);
        if (!Yes)
          return std::nullopt;
        Site = Select;
        V = *Yes ? Select->getTrueValue() : Select->getFalseValue();
      }
      if (const auto *C = llvm::dyn_cast<llvm::ConstantInt>(V))
        return Result{C->getZExtValue(), Site};
      return std::nullopt;
    }
    Pred = BB;
    if (const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Term)) {
      auto Yes = test(Range, Br->getCondition(), Selector);
      if (!Yes)
        return std::nullopt;
      Site = Br;
      BB = Br->getSuccessor(!*Yes);
    } else if (const auto *SW = llvm::dyn_cast<llvm::SwitchInst>(Term)) {
      if (SW->getCondition() != Selector)
        return std::nullopt;
      Site = SW;
      BB = SW->getDefaultDest();
      for (const auto &Case : SW->cases()) {
        if (!Range.step())
          return std::nullopt;
        if (Range.compare(Case.getCaseValue()->getZExtValue()) == 0) {
          BB = Case.getCaseSuccessor();
          break;
        }
      }
    } else if (const auto *Go = llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
      BB = Go->getSuccessor(0);
    } else {
      return std::nullopt;
    }
  }
  return std::nullopt;
}
} // namespace

bool LLVMCWriter::tryWriteReturnSwitch(llvm::Function &Fn,
                                       const llvm::SwitchInst &SW, int Indent) {
  auto *Selector = llvm::dyn_cast<llvm::Argument>(SW.getCondition());
  auto *Ty = Fn.getReturnType();
  if (!Selector || PointerParams.count(Selector) ||
      !PointerReturnType.empty() || InferredVoid || ReturnsNoValue ||
      !DeferredUnknownFlags.empty() || !Ty->isIntegerTy() ||
      Ty->getIntegerBitWidth() > 64 ||
      Selector->getType()->getIntegerBitWidth() > 64 ||
      Fn.size() > limits::kMaxCompareTreeBlocks)
    return false;
  bool Split = false;
  for (const auto &BB : Fn)
    for (const auto &I : BB) {
      if (!llvm::isa<llvm::ICmpInst, llvm::SelectInst, llvm::PHINode,
                     llvm::ReturnInst, llvm::CondBrInst, llvm::UncondBrInst,
                     llvm::SwitchInst>(I))
        return false;
      Split |= llvm::isa<llvm::SelectInst, llvm::CondBrInst>(I);
    }
  if (!Split)
    return false;
  auto Cases = source_regions::collectReturnSwitch<llvm::Instruction>(
      Selector->getType()->getIntegerBitWidth(),
      [&](SelectorInterval &Range) { return follow(Selector, Range); });
  if (!Cases)
    return false;
  for (const auto &BB : Fn)
    for (const auto &I : BB)
      if (auto It = ValNames.find(&I); It != ValNames.end())
        FoldedLocalNames.push_back(It->second);
  auto Return = [&](Result R) {
    std::string Text = constStr(llvm::ConstantInt::get(Ty, R.Value));
    // No statement remains for the decision which supplied this
    // literal. If only an outer select survived with an address, the
    // value still goes through it on this path. Follow data uses only;
    // neither a shared use nor the condition tells us where it went.
    if (SourceRecorder) {
      for (auto *At = R.Origin; At;) {
        if (auto Event = SourceRecorder->instruction(*At)) {
          Text = SourceRecorder->begin(*Event) + Text +
                 SourceRecorder->end(*Event);
          break;
        }
        if (!llvm::isa<llvm::SelectInst>(At) || !At->hasOneUse())
          break;
        auto *Parent = llvm::dyn_cast<llvm::SelectInst>(*At->user_begin());
        if (!Parent || Parent->getCondition() == At)
          break;
        At = Parent;
      }
    }
    OS << "return " << Text << ";\n";
  };
  emitIndent(Indent);
  OS << "switch (" << switchSelector(SW) << ") {\n";
  for (const auto &[Key, R] : Cases->Cases) {
    emitIndent(Indent);
    OS << "case 0x" << llvm::utohexstr(Key) << ": ";
    Return(R);
  }
  emitIndent(Indent);
  OS << "default: ";
  Return(Cases->Default);
  emitIndent(Indent);
  OS << "}\n";
  return true;
}

} // namespace neverd
