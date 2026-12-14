//===- I386SegmentPair.cpp - Unlocked segmented CMPXCHG8B ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A single unprefixed read/compare/write, not an atomic library call.
//===----------------------------------------------------------------------===//

#include "I386SegmentPair.h"

#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/ModRef.h"

#include <stdexcept>

namespace neverd {

bool isI386SegmentPair(const HighStmt &Load, const HighStmt &Compare,
                       const HighStmt &Store) {
  // All three statements must be from one instruction. A matching access
  // elsewhere, even in the same basic block, is not a native pair update.
  const auto Address = Load.sourceAddress();
  if (Address == InvalidVA || !Address || Compare.sourceAddress() != Address ||
      Store.sourceAddress() != Address || Load.Addr != Compare.Addr ||
      Load.Addr != Store.Addr || Load.Kind != StmtKind::Assign || !Load.Dst ||
      Load.Dst->Kind != ExprKind::Var || Load.Dst->Var.Size != 8 || !Load.Val ||
      Load.Val->Kind != ExprKind::Load || !Load.Val->Type ||
      Load.Val->Type->Size != 8 || Load.Val->Type->Kind != NdTypeKind::Int ||
      Load.Val->MemoryOrdering != NdMemoryOrdering::None ||
      (Load.Val->MemoryAddressSpace != NdMemoryAddressSpace::X86FS &&
       Load.Val->MemoryAddressSpace != NdMemoryAddressSpace::X86GS) ||
      Load.Val->Operands.size() != 1 || !Load.Val->Operands[0] ||
      Compare.Kind != StmtKind::Assign || !Compare.Dst ||
      Compare.Dst->Kind != ExprKind::Var || !Compare.Val ||
      Compare.Val->Kind != ExprKind::BinOp ||
      Compare.Val->Op != NdOp::INT_EQUAL || Compare.Val->Operands.size() != 2 ||
      Store.Kind != StmtKind::Store || !Store.StoreAddr || !Store.StoreVal ||
      Store.MemoryOrdering != NdMemoryOrdering::None ||
      Store.MemoryAddressSpace != Load.Val->MemoryAddressSpace ||
      !Store.StoreAddr->structuralEq(*Load.Val->Operands[0]) ||
      Store.StoreVal->Kind != ExprKind::BinOp ||
      Store.StoreVal->Op != NdOp::SELECT ||
      Store.StoreVal->Operands.size() != 3)
    return false;

  const auto &Eq = Compare.Val->Operands;
  const auto &Choice = Store.StoreVal->Operands;
  if (!Eq[1] || !Eq[1]->Type || Eq[1]->Type->Size != 8 || !Choice[1] ||
      !Choice[1]->Type || Choice[1]->Type->Size != 8 || !Eq[0] ||
      !Eq[0]->structuralEq(*Load.Dst) || !Choice[0] ||
      !Choice[0]->structuralEq(*Compare.Dst) || !Choice[2] ||
      !Choice[2]->structuralEq(*Load.Dst))
    return false;

  // Folding moves the desired word before the comparison. It must be
  // available there and computing it cannot perform a second memory effect,
  // fault or depend on the just-loaded old value.
  HighExprSet Seen;
  llvm::SmallVector<const HighExpr *, 16> Pending{Load.Val->Operands[0].get(),
                                                  Eq[1].get(), Choice[1].get()};
  while (!Pending.empty()) {
    const HighExpr *E = Pending.pop_back_val();
    if (!E)
      return false;
    if (!Seen.insert(E).second)
      continue;
    switch (E->Kind) {
    case ExprKind::Const:
      continue;
    case ExprKind::Var:
      if (E->Var == Load.Dst->Var || E->Var == Compare.Dst->Var ||
          E->Var.Kind == MedVar::Unspecified)
        return false;
      continue;
    case ExprKind::UnaryOp:
      if (E->Op != NdOp::INT_ZEXT && E->Op != NdOp::INT_SEXT &&
          E->Op != NdOp::INT_NOT)
        return false;
      break;
    case ExprKind::Cast:
    case ExprKind::BitCast:
      break;
    case ExprKind::BinOp:
      if (E->Op != NdOp::INT_OR && E->Op != NdOp::INT_AND &&
          E->Op != NdOp::INT_XOR && E->Op != NdOp::INT_LEFT &&
          E->Op != NdOp::INT_RIGHT && E->Op != NdOp::INT_ADD &&
          E->Op != NdOp::INT_SUB)
        return false;
      break;
    default:
      return false;
    }
    for (const auto &Operand : E->Operands)
      Pending.push_back(Operand.get());
  }
  return true;
}

std::optional<I386SegmentPair> i386SegmentPairCall(Arch Architecture,
                                                   const llvm::CallInst &Call) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!Asm || !Asm->getAsmString().starts_with(I386SegmentPair::Marker))
    return std::nullopt;
  for (const auto Space :
       {NdMemoryAddressSpace::X86FS, NdMemoryAddressSpace::X86GS}) {
    const I386SegmentPair Pair{Space};
    if (Architecture == Arch::X86 && Asm->getAsmString() == Pair.assembly() &&
        Asm->getConstraintString() == Pair.Constraints &&
        Asm->hasSideEffects() && !Asm->isAlignStack() && !Asm->canThrow() &&
        Asm->getDialect() == llvm::InlineAsm::AD_ATT &&
        Call.getFunctionType() == Asm->getFunctionType() &&
        !Call.getFunctionType()->isVarArg() && !Call.getNumOperandBundles() &&
        !Call.hasFnAttr(llvm::Attribute::NoSync) &&
        Call.getCallingConv() == llvm::CallingConv::C &&
        !Call.doesNotReturn() &&
        Call.getMemoryEffects() == llvm::MemoryEffects::unknown() &&
        Call.getType()->isIntegerTy(64) && Call.arg_size() == 4 &&
        Call.getArgOperand(0)->getType()->isIntegerTy(32) &&
        Call.getArgOperand(1)->getType()->isIntegerTy(32) &&
        Call.getArgOperand(2)->getType()->isIntegerTy(32) &&
        Call.getArgOperand(3)->getType()->isIntegerTy(64))
      return Pair;
  }
  throw std::invalid_argument("invalid owned i386 segmented CMPXCHG8B");
}

std::string
renderI386SegmentPair(I386SegmentPair Pair, const std::string &Address,
                      const std::string &Low, const std::string &High,
                      const std::string &Expected, const std::string &Old) {
  return "uint64_t " + Old + " = (uint64_t)(" + Expected +
         "); __asm__ volatile(\"cmpxchg8b %%" + Pair.segment() +
         ":(%1)\" : \"+A\"(" + Old + ") : \"r\"((uint32_t)(uintptr_t)(" +
         Address + ")), \"b\"((uint32_t)(" + Low + ")), \"c\"((uint32_t)(" +
         High + ")) : \"cc\", \"memory\"); " + Old;
}

} // namespace neverd
