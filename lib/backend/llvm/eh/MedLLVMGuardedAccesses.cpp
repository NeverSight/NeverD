//===- MedLLVMGuardedAccesses.cpp - Memory accesses of guarded code -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MedLLVMGuardedAccesses.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace neverd::med_llvm_eh {
namespace {

/// Where a value points in the frame, as far as the function computes it.
struct Place {
  enum class Kind : uint8_t {
    /// Nothing computed it yet.
    Unset,
    /// Not computed from the frame's address. It can still be an address the
    /// function handed out before.
    Apart,
    /// The frame's start plus Offset.
    At,
    /// Somewhere in the frame.
    Inside,
    /// In the frame or not.
    Unknown,
  };
  Kind K = Kind::Unset;
  int64_t Offset = 0;

  bool ofFrame() const { return K == Kind::At || K == Kind::Inside; }
  bool operator==(const Place &Other) const {
    return K == Other.K && (K != Kind::At || Offset == Other.Offset);
  }
};

constexpr Place Apart{Place::Kind::Apart, 0};
constexpr Place Inside{Place::Kind::Inside, 0};
constexpr Place Unknown{Place::Kind::Unknown, 0};

Place join(const Place &A, const Place &B) {
  if (A.K == Place::Kind::Unset || A == B)
    return B;
  if (B.K == Place::Kind::Unset)
    return A;
  return A.ofFrame() && B.ofFrame() ? Inside : Unknown;
}

/// Frame addresses of raw lifted IR, whose variables are still in allocas.
class FrameAddresses {
public:
  FrameAddresses(const llvm::Function &Function, const llvm::AllocaInst &Frame)
      : Layout(Function.getDataLayout()), Frame(Frame) {
    for (const llvm::Instruction &Instruction : llvm::instructions(Function))
      if (const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(&Instruction);
          Slot && Slot != &Frame &&
          llvm::all_of(Slot->uses(), [](const llvm::Use &Use) {
            const auto *Store = llvm::dyn_cast<llvm::StoreInst>(Use.getUser());
            return llvm::isa<llvm::LoadInst>(Use.getUser()) ||
                   (Store && Store->getValueOperand() != Use.get());
          }))
        Homes.try_emplace(Slot);
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const llvm::Instruction &Instruction : llvm::instructions(Function))
        Changed |= visit(Instruction);
    }
  }

  Place of(const llvm::Value *Value) const {
    if (const auto *Instruction = llvm::dyn_cast<llvm::Instruction>(Value))
      return Places.lookup(Instruction);
    return Apart;
  }

  /// Whether \p Pointer is the alloca of a variable, which only loads and
  /// stores name.
  bool isHome(const llvm::Value *Pointer) const {
    return Homes.count(llvm::dyn_cast<llvm::AllocaInst>(Pointer)) != 0;
  }

private:
  const llvm::DataLayout &Layout;
  const llvm::AllocaInst &Frame;
  llvm::DenseMap<const llvm::Instruction *, Place> Places;
  /// What the variable each of these allocas holds points at.
  llvm::DenseMap<const llvm::AllocaInst *, Place> Homes;

  static bool widen(Place &Old, const Place &New) {
    const Place Joined = join(Old, New);
    if (Joined == Old)
      return false;
    Old = Joined;
    return true;
  }

  static Place moved(const Place &Base, const llvm::APInt &By) {
    if (Base.K != Place::Kind::At)
      return Base;
    const std::optional<int64_t> Bytes = By.trySExtValue();
    int64_t Offset = 0;
    if (!Bytes || llvm::AddOverflow(Base.Offset, *Bytes, Offset))
      return Inside;
    return {Place::Kind::At, Offset};
  }

  /// \p Base plus a value that is no constant.
  static Place indexed(const Place &Base) {
    return Base.K == Place::Kind::At ? Inside : Base;
  }

  Place sum(const llvm::BinaryOperator &Sum) const {
    const bool Minus = Sum.getOpcode() == llvm::Instruction::Sub;
    const Place Left = of(Sum.getOperand(0)), Right = of(Sum.getOperand(1));
    if (Left.K == Place::Kind::Unset || Right.K == Place::Kind::Unset)
      return {};
    if (const auto *By = llvm::dyn_cast<llvm::ConstantInt>(Sum.getOperand(1)))
      return moved(Left, Minus ? -By->getValue() : By->getValue());
    if (const auto *By = llvm::dyn_cast<llvm::ConstantInt>(Sum.getOperand(0));
        By && !Minus)
      return moved(Right, By->getValue());
    if (Right.K == Place::Kind::Apart)
      return indexed(Left);
    // The distance of two places in the frame is no address.
    if (Minus)
      return Left.ofFrame() && Right.ofFrame() ? Apart : Unknown;
    return Left.K == Place::Kind::Apart ? indexed(Right) : Unknown;
  }

  Place compute(const llvm::Instruction &I) const {
    if (&I == &Frame)
      return {Place::Kind::At, 0};
    // A value nothing recovered is on no path that uses it as an address.
    if (llvm_source_unknown::isValue(&I))
      return {};
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I)) {
      const auto Home = Homes.find(
          llvm::dyn_cast<llvm::AllocaInst>(Load->getPointerOperand()));
      return Home == Homes.end() ? Apart : Home->second;
    }
    if (const auto *Address = llvm::dyn_cast<llvm::GetElementPtrInst>(&I)) {
      const Place Base = of(Address->getPointerOperand());
      llvm::APInt By(Layout.getIndexTypeSizeInBits(Address->getType()), 0);
      return Address->accumulateConstantOffset(Layout, By) ? moved(Base, By)
                                                           : indexed(Base);
    }
    if (llvm::isa<llvm::PtrToIntInst, llvm::IntToPtrInst, llvm::BitCastInst,
                  llvm::AddrSpaceCastInst, llvm::FreezeInst>(I))
      return I.getType()->isVectorTy() ? Apart : of(I.getOperand(0));
    if (const auto *Binary = llvm::dyn_cast<llvm::BinaryOperator>(&I))
      switch (Binary->getOpcode()) {
      case llvm::Instruction::Add:
      case llvm::Instruction::Sub:
        return sum(*Binary);
      case llvm::Instruction::And:
      case llvm::Instruction::Or: {
        // An alignment, or a small offset under one.
        const Place Left = of(Binary->getOperand(0)),
                    Right = of(Binary->getOperand(1));
        if (Left.K == Place::Kind::Unset || Right.K == Place::Kind::Unset)
          return {};
        return indexed(Left.K == Place::Kind::Apart ? Right : Left);
      }
      default:
        return Apart;
      }
    if (const auto *Choice = llvm::dyn_cast<llvm::SelectInst>(&I))
      return join(of(Choice->getTrueValue()), of(Choice->getFalseValue()));
    if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&I)) {
      Place Joined;
      for (const llvm::Value *Value : Phi->incoming_values())
        Joined = join(Joined, of(Value));
      return Joined;
    }
    return Apart;
  }

  bool visit(const llvm::Instruction &I) {
    if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I)) {
      const auto Home = Homes.find(
          llvm::dyn_cast<llvm::AllocaInst>(Store->getPointerOperand()));
      return Home != Homes.end() &&
             widen(Home->second, of(Store->getValueOperand()));
    }
    return !I.getType()->isVoidTy() && widen(Places[&I], compute(I));
  }
};

/// The bytes of the frame that code behind a handler can read.
class FrameReads {
public:
  FrameReads(const llvm::Function &Function, const FrameAddresses &Addresses)
      : Layout(Function.getDataLayout()), Addresses(Addresses) {
    // The lowest place whose address memory or a callee holds. What was handed
    // out reaches the bytes above it.
    std::optional<int64_t> HandedOut;
    const auto HandOut = [&](const llvm::Value *Value) {
      const Place P = Addresses.of(Value);
      if (P.K == Place::Kind::Apart || P.K == Place::Kind::Unset)
        return;
      const int64_t From = P.K == Place::Kind::At ? P.Offset : Lowest;
      HandedOut = std::min(HandedOut.value_or(From), From);
    };
    for (const llvm::Instruction &I : llvm::instructions(Function)) {
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I)) {
        if (!Addresses.isHome(Store->getPointerOperand()))
          HandOut(Store->getValueOperand());
      } else if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I)) {
        for (const llvm::Use &Argument : Call->args())
          HandOut(Argument.get());
      } else if (llvm::isa<llvm::AtomicRMWInst, llvm::AtomicCmpXchgInst>(I)) {
        for (const llvm::Use &Operand : llvm::drop_begin(I.operands()))
          HandOut(Operand.get());
      }
    }

    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Behind;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Work;
    for (const llvm::BasicBlock &Block : Function)
      if (Block.isEHPad())
        Work.push_back(&Block);
    while (!Work.empty()) {
      const llvm::BasicBlock *Block = Work.pop_back_val();
      if (!Behind.insert(Block).second)
        continue;
      llvm::append_range(Work, llvm::successors(Block));
      for (const llvm::Instruction &I : *Block)
        addReads(I, HandedOut);
    }
  }

  bool any() const { return !Ranges.empty(); }
  bool overlap(int64_t Begin, llvm::TypeSize Size) const {
    const int64_t End = endOf(Begin, Size);
    return llvm::any_of(Ranges, [&](const auto &Range) {
      return Begin < Range.second && Range.first < End;
    });
  }

private:
  static constexpr int64_t Lowest = std::numeric_limits<int64_t>::min();
  static constexpr int64_t Highest = std::numeric_limits<int64_t>::max();

  static int64_t endOf(int64_t Begin, llvm::TypeSize Size) {
    int64_t End = Highest;
    return Size.isScalable() || Size.getFixedValue() > uint64_t(Highest) ||
                   llvm::AddOverflow(
                       Begin, static_cast<int64_t>(Size.getFixedValue()), End)
               ? Highest
               : End;
  }

  const llvm::DataLayout &Layout;
  const FrameAddresses &Addresses;
  llvm::SmallVector<std::pair<int64_t, int64_t>, 8> Ranges;

  void add(int64_t Begin, int64_t End) {
    const std::pair<int64_t, int64_t> Range{Begin, End};
    if (!llvm::is_contained(Ranges, Range))
      Ranges.push_back(Range);
  }

  void addReads(const llvm::Instruction &I, std::optional<int64_t> HandedOut) {
    const llvm::Value *Pointer = nullptr;
    llvm::Type *Type = I.getType();
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I))
      Pointer = Load->getPointerOperand();
    else if (llvm::isa<llvm::AtomicRMWInst, llvm::AtomicCmpXchgInst>(I)) {
      Pointer = I.getOperand(0);
      Type = I.getOperand(1)->getType();
    }
    if (!Pointer) {
      // A callee reads what it is given, or what it was given before.
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I);
      if (HandedOut && Call && !Call->onlyAccessesInaccessibleMemory() &&
          !Call->onlyWritesMemory())
        add(*HandedOut, Highest);
      return;
    }
    if (Addresses.isHome(Pointer))
      return;
    const Place P = Addresses.of(Pointer);
    if (P.K == Place::Kind::At)
      add(P.Offset, endOf(P.Offset, Layout.getTypeStoreSize(Type)));
    else if (P.K != Place::Kind::Apart)
      add(Lowest, Highest);
    else if (HandedOut)
      add(*HandedOut, Highest);
  }
};

} // namespace

void makeGuardedAccessesVolatile(const std::set<llvm::BasicBlock *> &Protected,
                                 const llvm::AllocaInst *Frame,
                                 FrameReaders Readers) {
  if (Protected.empty())
    return;
  const llvm::Function &Function = *(*Protected.begin())->getParent();
  std::optional<FrameAddresses> Addresses;
  std::optional<FrameReads> Reads;
  if (Frame && Readers == FrameReaders::Handlers) {
    Addresses.emplace(Function, *Frame);
    Reads.emplace(Function, *Addresses);
  }
  const auto IsHome = [&](const llvm::Value *Pointer) {
    const llvm::Value *Base = Pointer->stripPointerCasts();
    return Base != Frame && llvm::isa<llvm::AllocaInst>(Base);
  };
  const auto LoadStaysPlain = [&](const llvm::Value *Pointer) {
    return llvm::isa<llvm::GlobalVariable>(Pointer->stripPointerCasts()) ||
           (Addresses && Addresses->of(Pointer).ofFrame());
  };
  const auto StoreStaysPlain = [&](const llvm::Value *Pointer,
                                   llvm::Type *Type) {
    if (!Addresses)
      return false;
    const Place P = Addresses->of(Pointer);
    if (P.K == Place::Kind::At)
      return !Reads->overlap(P.Offset,
                             Function.getDataLayout().getTypeStoreSize(Type));
    return P.K == Place::Kind::Inside && !Reads->any();
  };
  for (llvm::BasicBlock *Block : Protected)
    for (llvm::Instruction &I : *Block) {
      if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I)) {
        const llvm::Value *Pointer = Load->getPointerOperand();
        if (!IsHome(Pointer) && !LoadStaysPlain(Pointer))
          Load->setVolatile(true);
      } else if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I)) {
        const llvm::Value *Pointer = Store->getPointerOperand();
        if (!IsHome(Pointer) &&
            !StoreStaysPlain(Pointer, Store->getValueOperand()->getType()))
          Store->setVolatile(true);
      } else if (auto *Exchange = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&I)) {
        Exchange->setVolatile(true);
      } else if (auto *Update = llvm::dyn_cast<llvm::AtomicRMWInst>(&I)) {
        Update->setVolatile(true);
      } else if (auto *Memory = llvm::dyn_cast<llvm::MemIntrinsic>(&I)) {
        Memory->setVolatile(llvm::ConstantInt::getTrue(I.getContext()));
      }
    }
}

} // namespace neverd::med_llvm_eh
