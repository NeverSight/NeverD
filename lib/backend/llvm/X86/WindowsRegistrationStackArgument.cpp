//===- WindowsRegistrationStackArgument.cpp - Private filter arguments ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "WindowsRegistrationFramePrivate.h"

#include "neverd/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"

#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd::x86_registration {
namespace {

bool originalCallee(const llvm::CallInst &Call, const llvm::Function &F) {
  const auto *Marker =
      Call.getMetadata(language_eh_md::InternalSourceCallAttachment);
  if (!Marker || Marker->getNumOperands() != 1)
    return false;
  const auto *Address = llvm::mdconst::dyn_extract_or_null<llvm::ConstantInt>(
      Marker->getOperand(0));
  // The marker names the CALL instruction. The called definition has
  // its own source identity and is the body whose memory uses we check.
  if (!Address || !Address->getType()->isIntegerTy(64) || Address->isZero() ||
      !llvm::isUInt<32>(Address->getZExtValue()))
    return false;
  auto Identity = rewrite_source::getOriginalVA(F);
  if (!Identity) {
    llvm::consumeError(Identity.takeError());
    return false;
  }
  return *Identity && **Identity && llvm::isUInt<32>(**Identity);
}

/// A complete address is usable for memory. A partial one may only be
/// discarded. Lifting a SETcc to AL can leave pointer bits in the high
/// bytes of EAX until the result is narrowed.
struct ArgumentBits {
  std::optional<uint64_t> Offset;
  uint64_t Mask = 0;
  bool Frame = false;

  bool observable() const { return Mask || Frame; }
};

} // namespace

std::optional<uint64_t> privateStackArgumentBytes(const llvm::CallInst &Call,
                                                  size_t &Work) {
  const auto *F = Call.getCalledFunction();
  if (!F || F == Call.getFunction() || F->isDeclarationForLinker() ||
      !F->isDSOLocal() || F->isInterposable() || F->isVarArg() ||
      F->hasPersonalityFn() ||
      F->hasFnAttribute(llvm::Attribute::ReturnsTwice) || Call.isTailCall() ||
      Call.hasOperandBundles() ||
      Call.hasFnAttr(llvm::Attribute::ReturnsTwice) ||
      Call.getCallingConv() != llvm::CallingConv::C ||
      F->getCallingConv() != Call.getCallingConv() ||
      Call.getFunctionType() != F->getFunctionType() || Call.arg_size() != 1 ||
      !Call.getArgOperand(0)->getType()->isIntegerTy(32) ||
      !Call.getType()->isIntegerTy(32) || !originalCallee(Call, *F))
    return std::nullopt;

  std::map<const llvm::Value *, ArgumentBits> Facts;
  std::map<const llvm::AllocaInst *, ArgumentBits> Slots;
  Facts[F->getArg(0)] = {0, UINT32_MAX};
  auto Get = [&](const llvm::Value *V) {
    auto It = Facts.find(V);
    return It == Facts.end() ? ArgumentBits{} : It->second;
  };
  uint64_t Extent = 0;
  // Only follow a straight-line definition, including its frame setup.
  // This makes every private SSA spill have a unique reaching definition.
  const llvm::BasicBlock *Next = &F->getEntryBlock();
  for (const auto &B : *F) {
    if (&B != Next || !B.getTerminator())
      return std::nullopt;
    for (const auto &I : B) {
      if (Work >= limits::kMaxRegistrationEHStateWork ||
          I.getNumOperands() >= limits::kMaxRegistrationEHStateWork - Work)
        return std::nullopt;
      Work += 1 + I.getNumOperands();
      if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(&I)) {
        if (&B != &F->back() || Get(Ret->getReturnValue()).observable() ||
            !Extent)
          return std::nullopt;
        return Extent;
      }
      if (llvm::isa<llvm::UncondBrInst>(I)) {
        Next = I.getSuccessor(0);
        continue;
      }
      if (const auto *C = llvm::dyn_cast<llvm::CallInst>(&I)) {
        if (C->getIntrinsicID() != llvm::Intrinsic::frameaddress ||
            C->hasOperandBundles() || C->arg_size() != 1 ||
            !llvm::isa<llvm::ConstantInt>(C->getArgOperand(0)) ||
            !llvm::cast<llvm::ConstantInt>(C->getArgOperand(0))->isOne())
          return std::nullopt;
        Facts[C].Frame = true;
        continue;
      }
      if (auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(&I)) {
        if (!Slot->isStaticAlloca())
          return std::nullopt;
        Facts[Slot].Frame = true;
        continue;
      }
      const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I);
      const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I);
      if (Load || Store) {
        if ((Load && !Load->isSimple()) || (Store && !Store->isSimple()))
          return std::nullopt;
        const auto *Address =
            Load ? Load->getPointerOperand() : Store->getPointerOperand();
        const auto *Type =
            Load ? Load->getType() : Store->getValueOperand()->getType();
        if (const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(Address)) {
          if (!Slot->isStaticAlloca() || Slot->isArrayAllocation() ||
              Slot->getAllocatedType() != Type)
            return std::nullopt;
          if (Store)
            Slots[Slot] = Get(Store->getValueOperand());
          else if (auto It = Slots.find(Slot); It != Slots.end())
            Facts[Load] = It->second;
          else
            return std::nullopt;
          continue;
        }
        const auto Offset = Get(Address).Offset;
        if (!Offset || (Load ? Load->getAlign() : Store->getAlign()) != 1 ||
            (!Type->isIntegerTy(8) && !Type->isIntegerTy(16) &&
             !Type->isIntegerTy(32)) ||
            (Store && Get(Store->getValueOperand()).observable()))
          return std::nullopt;
        Extent = std::max(Extent, *Offset + Type->getIntegerBitWidth() / 8);
        continue;
      }
      if (I.isTerminator() || I.isEHPad() || llvm::isa<llvm::PHINode>(I) ||
          I.mayHaveSideEffects() || I.mayReadFromMemory())
        return std::nullopt;
      uint64_t Mask = 0;
      bool Frame = false;
      for (const auto &Op : I.operands()) {
        auto Value = Get(Op.get());
        Mask |= Value.Mask;
        Frame |= Value.Frame;
      }
      // Frame setup may compute and spill the helper's own SP or EBP.
      // They cannot supply a destination or any observable result.
      if (Frame) {
        if (Mask)
          return std::nullopt;
        Facts[&I].Frame = true;
        continue;
      }
      if (!Mask)
        continue;
      if (I.hasPoisonGeneratingFlags())
        return std::nullopt;
      const auto First = Get(I.getOperand(0));
      const auto *C = I.getNumOperands() == 2
                          ? llvm::dyn_cast<llvm::ConstantInt>(I.getOperand(1))
                          : nullptr;
      if (I.getOpcode() == llvm::Instruction::Add && First.Offset && C &&
          C->getBitWidth() == 32 && !C->isNegative() &&
          *First.Offset + C->getZExtValue() <=
              limits::kMaxRegistrationEHStateWork)
        Facts[&I] = {*First.Offset + C->getZExtValue(), Mask};
      else if ((I.getOpcode() == llvm::Instruction::ZExt &&
                I.getType()->isIntegerTy(64)) ||
               (I.getOpcode() == llvm::Instruction::IntToPtr &&
                I.getType()->getPointerAddressSpace() == 0))
        Facts[&I] = First;
      else if (I.getOpcode() == llvm::Instruction::And && C &&
               C->getBitWidth() <= 64)
        Facts[&I] = {std::nullopt, Mask & C->getZExtValue()};
      else if (I.getOpcode() == llvm::Instruction::Or)
        Facts[&I] = {std::nullopt, Mask};
      else if (I.getOpcode() == llvm::Instruction::Trunc &&
               I.getType()->getIntegerBitWidth() < 64)
        Facts[&I] = {std::nullopt,
                     Mask & llvm::maskTrailingOnes<uint64_t>(
                                I.getType()->getIntegerBitWidth())};
      else
        return std::nullopt;
    }
  }
  return std::nullopt;
}

} // namespace neverd::x86_registration
