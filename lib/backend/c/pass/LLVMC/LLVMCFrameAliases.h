//===- LLVMCFrameAliases.h - Synthetic frame address analysis -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_PASS_LLVMC_FRAMEALIASES_H
#define NEVERD_LIB_BACKEND_C_PASS_LLVMC_FRAMEALIASES_H

#include "neverd/backend/Limits.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace neverd::llvmc {
inline bool isSyntheticFrameAlloca(const llvm::AllocaInst *AI) {
  if (!AI)
    return false;
  const auto *Arr = llvm::dyn_cast<llvm::ArrayType>(AI->getAllocatedType());
  return Arr && Arr->getElementType()->isIntegerTy(8);
}

inline const llvm::AllocaInst *asAlloca(const llvm::Value *V) {
  if (!V)
    return nullptr;
  return llvm::dyn_cast<llvm::AllocaInst>(V->stripPointerCasts());
}

// Dead value cleanup may remove pure computations, never an observable
// instruction or a CFG edge. Unordered atomic loads are retained explicitly.
// A read of the frame or return address is pure too: the entry frame pointer
// a save stores goes with the save when nothing reads it.
inline bool canDropDeadFrameValue(const llvm::Instruction &Inst) {
  if (const auto *Read = llvm::dyn_cast<llvm::IntrinsicInst>(&Inst))
    if (Read->getIntrinsicID() == llvm::Intrinsic::frameaddress ||
        Read->getIntrinsicID() == llvm::Intrinsic::returnaddress)
      return true;
  if (Inst.isTerminator() || Inst.mayHaveSideEffects() ||
      llvm::isa<llvm::CallBase>(Inst))
    return false;
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
    return !Load->isVolatile() && !Load->isAtomic();
  return true;
}

inline bool frameRangesOverlap(int64_t A, uint64_t ASize, int64_t B,
                               uint64_t BSize) {
  if (!ASize || !BSize)
    return false;
  return A <= B ? uint64_t(B) - uint64_t(A) < ASize
                : uint64_t(A) - uint64_t(B) < BSize;
}

using FrameLocation = std::pair<const llvm::AllocaInst *, int64_t>;
using StoredValues =
    std::map<const llvm::AllocaInst *, std::vector<const llvm::Value *>>;

struct FrameAliases {
  std::set<FrameLocation> Locations;
  /// Where a PHI, a select or a scalar carrier on the way points before an
  /// offset is added to it. The C code holds such a join in a variable and
  /// moves it by that offset, so these bytes and the ones in Locations must
  /// lie as far apart in C as they do in the frame.
  std::set<FrameLocation> JoinLocations;
  bool Incomplete = false;
  bool HasNonFrameAlternative = false;
  bool UsesCarrierLoad = false;
  std::set<const llvm::AllocaInst *> Frames;
};

inline FrameAliases peelSyntheticFrames(const llvm::Value *V,
                                        const StoredValues &Stores,
                                        const llvm::DataLayout &DL) {
  FrameAliases Result;
  unsigned Visits = 0;
  // The offsets added so far at each join the walk is below, where not zero.
  std::vector<int64_t> JoinOffsets;
  struct JoinScope {
    std::vector<int64_t> &Offsets;
    bool Entered;
    JoinScope(std::vector<int64_t> &Offsets, int64_t Off)
        : Offsets(Offsets), Entered(Off != 0) {
      if (Entered)
        Offsets.push_back(Off);
    }
    ~JoinScope() {
      if (Entered)
        Offsets.pop_back();
    }
  };
  // Cycle detection is local to the current path. Reuse its storage and
  // pop on return: two arms may reach the same base at different offsets.
  llvm::SmallPtrSet<const llvm::Value *, 16> Path;
  std::function<void(const llvm::Value *, int64_t, bool)> Walk =
      [&](const llvm::Value *Cur, int64_t Off, bool FromLoad) {
        if (!Cur || !Path.insert(Cur).second) {
          Result.Incomplete = true;
          return;
        }
        llvm::scope_exit Pop([&] { Path.erase(Cur); });
        if (++Visits >
            ::neverd::limits::backend::
                kLLVMCFrameAliasesPeelSyntheticFramesWalkWalkVisitsLimit) {
          Result.Incomplete = true;
          return;
        }
        if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(Cur)) {
          if (isSyntheticFrameAlloca(AI)) {
            Result.Frames.insert(AI);
            Result.Locations.emplace(AI, Off);
            for (const int64_t Added : JoinOffsets) {
              int64_t Joined;
              if (llvm::SubOverflow(Off, Added, Joined))
                Result.Incomplete = true;
              else
                Result.JoinLocations.emplace(AI, Joined);
            }
            return;
          }
          if (!FromLoad) {
            Result.HasNonFrameAlternative = true;
            return;
          }
          auto It = Stores.find(AI);
          if (It == Stores.end() || It->second.empty()) {
            Result.Incomplete = true;
            return;
          }
          // A join carrier can hold different frame addresses on its normal
          // and exceptional paths. A textual last store is not its value.
          const JoinScope Join(JoinOffsets, Off);
          for (const llvm::Value *Stored : It->second)
            Walk(Stored, Off, false);
          return;
        }
        if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(Cur)) {
          const JoinScope Join(JoinOffsets, Off);
          for (const llvm::Value *Incoming : Phi->incoming_values())
            Walk(Incoming, Off, false);
          return;
        }
        if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(Cur)) {
          const JoinScope Join(JoinOffsets, Off);
          Walk(Select->getTrueValue(), Off, false);
          Walk(Select->getFalseValue(), Off, false);
          return;
        }
        if (const auto *I2P = llvm::dyn_cast<llvm::IntToPtrInst>(Cur)) {
          if (I2P->getOperand(0)->getType()->getIntegerBitWidth() ==
              DL.getPointerTypeSizeInBits(I2P->getType()))
            return Walk(I2P->getOperand(0), Off, false);
          Result.Incomplete = true;
          return;
        }
        if (const auto *P2I = llvm::dyn_cast<llvm::PtrToIntInst>(Cur)) {
          if (P2I->getType()->getIntegerBitWidth() >=
              DL.getPointerTypeSizeInBits(P2I->getOperand(0)->getType()))
            return Walk(P2I->getOperand(0), Off, false);
          Result.Incomplete = true;
          return;
        }
        if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Cur)) {
          if (llvm::isa<llvm::BitCastInst, llvm::ZExtInst>(Cast))
            return Walk(Cast->getOperand(0), Off, false);
          // Truncation, sign extension and address-space conversion do not
          // establish that all address bits still name this allocation.
          Result.Incomplete = true;
          return;
        }
        if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Cur))
          return Walk(Fr->getOperand(0), Off, false);
        auto Adjust = [&](const llvm::Value *Base, int64_t Delta,
                          bool Subtract = false) {
          int64_t Adjusted;
          bool Overflow = Subtract ? llvm::SubOverflow(Off, Delta, Adjusted)
                                   : llvm::AddOverflow(Off, Delta, Adjusted);
          if (Overflow)
            Result.Incomplete = true;
          else
            Walk(Base, Adjusted, false);
        };
        if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(Cur)) {
          llvm::APInt Acc(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()),
                          0);
          if (GEP->accumulateConstantOffset(DL, Acc) && Acc.isSignedIntN(64))
            return Adjust(GEP->getPointerOperand(), Acc.getSExtValue());
          if (GEP->getNumOperands() == 2)
            if (const auto *CI =
                    llvm::dyn_cast<llvm::ConstantInt>(GEP->getOperand(1)))
              return Adjust(GEP->getPointerOperand(), CI->getSExtValue());
          Result.Incomplete = true;
          return;
        }
        if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(Cur)) {
          const llvm::Value *LHS = BO->getOperand(0);
          const llvm::Value *RHS = BO->getOperand(1);
          // A disjoint OR is an addition even when optimizations left the
          // adjustment from the incoming stack pointer in the expression.
          if (BO->getOpcode() == llvm::Instruction::Add ||
              (BO->getOpcode() == llvm::Instruction::Or &&
               llvm::cast<llvm::PossiblyDisjointInst>(BO)->isDisjoint())) {
            if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(RHS);
                CI && CI->getValue().isSignedIntN(64))
              return Adjust(LHS, CI->getSExtValue());
            if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(LHS);
                CI && CI->getValue().isSignedIntN(64))
              return Adjust(RHS, CI->getSExtValue());
          }
          if (BO->getOpcode() == llvm::Instruction::Sub)
            if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(RHS);
                CI && CI->getValue().isSignedIntN(64))
              return Adjust(LHS, CI->getSExtValue(), true);
          // InstCombine can set the low bits of an aligned allocation
          // instead of adding a byte offset. A derived address need not
          // have the allocation's alignment.
          if (BO->getOpcode() == llvm::Instruction::Or) {
            if (llvm::isa<llvm::ConstantInt>(LHS))
              std::swap(LHS, RHS);
            const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(RHS);
            const auto *Bits = llvm::dyn_cast<llvm::PtrToIntInst>(LHS);
            if (CI && Bits &&
                Bits->getType()->getIntegerBitWidth() ==
                    DL.getPointerTypeSizeInBits(
                        Bits->getOperand(0)->getType())) {
              const auto *Base =
                  llvm::dyn_cast<llvm::AllocaInst>(Bits->getOperand(0));
              if (isSyntheticFrameAlloca(Base) &&
                  CI->getValue().ult(Base->getAlign().value()))
                return Adjust(Base, CI->getZExtValue());
            }
          }
          Result.Incomplete = true;
          return;
        }
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur)) {
          // Only a scalar alloca carrier transports its stored addresses.
          // A value read from frame bytes is not the address of those bytes.
          if (const auto *Slot = asAlloca(LI->getPointerOperand());
              Slot && !isSyntheticFrameAlloca(Slot)) {
            Result.UsesCarrierLoad = true;
            return Walk(Slot, Off, true);
          }
          Result.Incomplete = true;
          return;
        }
        // A literal address, including an entry zero initializer, is known
        // not to alias the synthetic frame. Keep genuinely unresolved
        // alternatives conservative below.
        if (llvm::isa<llvm::ConstantInt, llvm::ConstantPointerNull>(Cur)) {
          Result.HasNonFrameAlternative = true;
          return;
        }
        Result.Incomplete = true;
      };
  Walk(V, 0, false);
  if (Result.Incomplete) {
    llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
    std::function<void(const llvm::Value *)> FindFrames =
        [&](const llvm::Value *Cur) {
          if (!Cur || !Seen.insert(Cur).second)
            return;
          if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(Cur)) {
            if (isSyntheticFrameAlloca(AI))
              Result.Frames.insert(AI);
            return;
          }
          if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur)) {
            if (auto It = Stores.find(asAlloca(LI->getPointerOperand()));
                It != Stores.end())
              for (const llvm::Value *Stored : It->second)
                FindFrames(Stored);
            return;
          }
          if (const auto *Inst = llvm::dyn_cast<llvm::Instruction>(Cur))
            for (const llvm::Value *Operand : Inst->operands())
              FindFrames(Operand);
        };
    FindFrames(V);
  }
  return Result;
}

} // namespace neverd::llvmc

#endif
