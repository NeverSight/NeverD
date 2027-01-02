//===- LLVMPrivateFrameRegions.cpp - Frame storage by object --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/analysis/LLVMPrivateFrameRegions.h"

#include "neverd/ArchSupport.h"
#include "neverd/analysis/LLVMPrivateFrameAccesses.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/ir/FrameAddressWalk.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Transforms/Utils/Local.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace neverd {
namespace {

using namespace frame_access;

constexpr llvm::StringLiteral kRegionsAttachment("neverd.frame.regions");
constexpr llvm::StringLiteral kPiecesAttachment("neverd.frame.pieces");
constexpr llvm::StringLiteral kSlotAttachment("neverd.frame.slot");

/// The bits of the regions' first number.
constexpr uint64_t kReturnsAgain = 1, kIndexed = 2, kByNumber = 4,
                   kHasBorrowAlignment = 8;

llvm::MDNode *numbers(llvm::LLVMContext &Context,
                      llvm::ArrayRef<uint64_t> Values) {
  llvm::SmallVector<llvm::Metadata *, 8> Operands;
  for (const uint64_t Value : Values)
    Operands.push_back(llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(Context), Value)));
  return llvm::MDNode::get(Context, Operands);
}

std::optional<std::vector<uint64_t>> numbers(const llvm::MDNode *Node) {
  if (!Node)
    return std::nullopt;
  std::vector<uint64_t> Values;
  for (const llvm::MDOperand &Operand : Node->operands()) {
    const auto *Value = llvm::mdconst::dyn_extract<llvm::ConstantInt>(Operand);
    if (!Value || Value->getBitWidth() != 64)
      return std::nullopt;
    Values.push_back(Value->getZExtValue());
  }
  return Values;
}

FrameRegions frameRegionsOf(const llvm::AllocaInst &Frame) {
  const auto Values = numbers(Frame.getMetadata(kRegionsAttachment));
  if (!Values || Values->empty())
    return std::nullopt;
  const bool HasAlignment = Values->front() & kHasBorrowAlignment;
  const size_t Stride = HasAlignment ? 3 : 2;
  if ((Values->size() - 1) % Stride)
    return std::nullopt;
  FrameObjects Objects;
  Objects.ReturnsAgain = Values->front() & kReturnsAgain;
  Objects.Indexed = Values->front() & kIndexed;
  Objects.ByNumber = Values->front() & kByNumber;
  for (size_t I = 1; I < Values->size(); I += Stride) {
    const FrameRegion Region{static_cast<int64_t>((*Values)[I]),
                             static_cast<int64_t>((*Values)[I + 1]),
                             HasAlignment ? (*Values)[I + 2] : 0};
    if (Region.BorrowAlignment &&
        (Region.BorrowAlignment == 1 ||
         !llvm::isPowerOf2_64(Region.BorrowAlignment) ||
         Region.BorrowAlignment > kSyntheticStackAlignment))
      return std::nullopt;
    if (Region.Begin >= Region.End ||
        (!Objects.Regions.empty() && Region.Begin < Objects.Regions.back().End))
      return std::nullopt;
    Objects.Regions.push_back(Region);
  }
  return Objects;
}

/// Where to compute an operand of \p User. The mark that says which call of the
/// original an invoke is stands right before it.
llvm::Instruction *operandPlace(llvm::Instruction *User) {
  while (auto *Mark =
             llvm::dyn_cast_or_null<llvm::IntrinsicInst>(User->getPrevNode())) {
    if (Mark->getIntrinsicID() != llvm::Intrinsic::sideeffect ||
        !Mark->hasOperandBundles())
      break;
    User = Mark;
  }
  return User;
}

/// Splits one function's frame.
class FrameSplitter {
public:
  FrameSplitter(llvm::Function &F, const PrivateFrame &Frame,
                const FrameObjects &Objects)
      : F(F), Frame(Frame), Objects(Objects), Regions(Objects.Regions),
        KeepsAll(Objects.ReturnsAgain || F.callsFunctionThatReturnsTwice()),
        Layout(F.getParent()->getDataLayout()),
        PointerBits(Layout.getPointerSizeInBits()) {}

  bool run();

private:
  enum class Reads : uint8_t {
    Bytes,   ///< an access of the bytes there
    Address, ///< hands the address on
    Compare, ///< tells the address from another
    Number,  ///< the address as a number that leads to no byte
  };
  struct FrameUse {
    llvm::Use *Operand;
    int64_t Disp;
    uint64_t Bytes;
    Reads Kind;
    /// The region it lies in, none for a number.
    std::optional<size_t> Region;
  };

  bool collect();
  bool visit();
  std::optional<int64_t> step(const llvm::Use &Operand, int64_t Disp) const;
  std::optional<FrameUse> classify(llvm::Use &Operand, int64_t Disp);
  bool settle();
  bool staysIn(size_t Region, llvm::Instruction &Choice, int64_t Disp);
  void rewrite();

  bool holds(size_t Region, int64_t Begin, uint64_t Bytes) const {
    return Regions[Region].Begin <= Begin &&
           Begin + static_cast<int64_t>(Bytes) <= Regions[Region].End;
  }
  bool touches(int64_t Begin, uint64_t Bytes) const {
    return llvm::any_of(Regions, [&](const FrameRegion &Region) {
      return Region.Begin < Begin + static_cast<int64_t>(Bytes) &&
             Begin < Region.End;
    });
  }
  std::optional<size_t> regionOf(int64_t Begin, uint64_t Bytes) const {
    for (size_t I = 0; I < Regions.size(); ++I)
      if (holds(I, Begin, Bytes))
        return I;
    return std::nullopt;
  }
  /// The region of an address: one that ends there has it where no other
  /// begins.
  std::optional<size_t> regionOfAddress(int64_t Disp) const {
    if (const auto Region = regionOf(Disp, 1))
      return Region;
    for (size_t I = 0; I < Regions.size(); ++I)
      if (Regions[I].End == Disp)
        return I;
    return std::nullopt;
  }

  llvm::Function &F;
  const PrivateFrame Frame;
  const FrameObjects &Objects;
  const std::vector<FrameRegion> &Regions;
  /// Whether every object stays in memory.
  const bool KeepsAll;
  const llvm::DataLayout &Layout;
  const unsigned PointerBits;
  size_t Budget = kMaxFrameUses;

  /// Each value that is an address of the frame, by its displacement from the
  /// entry stack pointer, and the instructions that compute them.
  llvm::DenseMap<const llvm::Value *, int64_t> Known;
  llvm::SmallVector<llvm::Instruction *, 16> Steps;
  /// The joins of more than one address.
  llvm::SmallPtrSet<const llvm::PHINode *, 4> Choices;
  std::vector<FrameUse> Uses;
  /// What is taken from an address, and whether a run-time value moves one.
  std::vector<const llvm::Value *> Subtrahends;
  bool Indexed = false;
  /// The values made of an address some join chooses.
  llvm::SmallPtrSet<const llvm::Value *, 16> Chosen;
  /// What nothing observes: values made of an address, and stores to bytes
  /// that hold no object.
  llvm::SmallSetVector<llvm::Instruction *, 8> Idle;
};

/// Whether \p I does nothing but make a value, and nothing except others that
/// do no more reads that. Nor does the caller read what is left in the return
/// register of a function that returns no value.
bool unobserved(const llvm::Instruction &I) {
  const bool NoValue = llvm_value_provenance::returnsNoValue(*I.getFunction());
  llvm::SmallPtrSet<const llvm::Instruction *, 16> Seen{&I};
  llvm::SmallVector<const llvm::Instruction *, 16> Work{&I};
  while (!Work.empty()) {
    const llvm::Instruction *Value = Work.pop_back_val();
    if (NoValue && llvm::isa<llvm::ReturnInst>(Value))
      continue;
    if (!llvm::wouldInstructionBeTriviallyDead(Value) ||
        Seen.size() > kMaxReturnVisited)
      return false;
    for (const llvm::User *Reader : Value->users())
      if (const auto *Next = llvm::cast<llvm::Instruction>(Reader);
          Seen.insert(Next).second)
        Work.push_back(Next);
  }
  return true;
}

/// The lowest bits of an address that the user of \p Operand reads or clears
/// with a mask, or fills with a tag.
uint64_t bitsTold(const llvm::Use &Operand) {
  const auto *Mix = llvm::dyn_cast<llvm::BinaryOperator>(Operand.getUser());
  if (!Mix || (Mix->getOpcode() != llvm::Instruction::And &&
               Mix->getOpcode() != llvm::Instruction::Or))
    return 0;
  const auto *Literal = llvm::dyn_cast<llvm::ConstantInt>(
      Mix->getOperand(1 - Operand.getOperandNo()));
  if (!Literal || Literal->getBitWidth() > 64)
    return kSyntheticStackAlignment - 1;
  const auto Bits = static_cast<uint64_t>(Literal->getSExtValue());
  return Mix->getOpcode() == llvm::Instruction::And && Literal->isNegative()
             ? ~Bits
             : Bits;
}

/// The displacement of what the user of \p Operand makes of the address
/// \p Disp, where that is another address of the frame.
std::optional<int64_t> FrameSplitter::step(const llvm::Use &Operand,
                                           int64_t Disp) const {
  const auto *User = llvm::cast<llvm::Instruction>(Operand.getUser());
  llvm::Type *Type = User->getType();
  if (const auto *Element = llvm::dyn_cast<llvm::GetElementPtrInst>(User)) {
    int64_t Next = 0;
    if (Type->isVectorTy())
      return std::nullopt;
    llvm::APInt Offset(Layout.getIndexTypeSizeInBits(Type), 0);
    if (Offset.getBitWidth() > 64 ||
        !Element->accumulateConstantOffset(Layout, Offset) ||
        llvm::AddOverflow(Disp, Offset.getSExtValue(), Next))
      return std::nullopt;
    return Next;
  }
  if (llvm::isa<llvm::IntToPtrInst, llvm::FreezeInst>(User))
    return Disp;
  // A cast keeps the address where it keeps the pointer's bits, and widens it
  // as the entry stack pointer is.
  if (llvm::isa<llvm::PtrToIntInst, llvm::TruncInst>(User))
    return Type->isIntegerTy() && Type->getIntegerBitWidth() >= PointerBits
               ? std::optional(Disp)
               : std::nullopt;
  if (llvm::isa<llvm::ZExtInst, llvm::SExtInst>(User))
    return llvm::isa<llvm::SExtInst>(User) ==
                   Frame.EntrySP->getType()->isIntegerTy(32)
               ? std::optional(Disp)
               : std::nullopt;
  const auto *Binary = llvm::dyn_cast<llvm::BinaryOperator>(User);
  if (!Binary)
    return std::nullopt;
  const auto *Literal = llvm::dyn_cast<llvm::ConstantInt>(
      Binary->getOperand(1 - Operand.getOperandNo()));
  if (!Literal || Literal->getBitWidth() > 64)
    return std::nullopt;
  const int64_t Delta = Literal->getSExtValue();
  int64_t Next = 0;
  switch (Binary->getOpcode()) {
  case llvm::Instruction::Add:
    return llvm::AddOverflow(Disp, Delta, Next) ? std::nullopt
                                                : std::optional(Next);
  case llvm::Instruction::Sub:
    return Operand.getOperandNo() || llvm::SubOverflow(Disp, Delta, Next)
               ? std::nullopt
               : std::optional(Next);
  case llvm::Instruction::And: {
    if (Literal->getValue().countr_one() >= PointerBits)
      return Disp;
    // The stack's alignment tells the low bits of each of its addresses.
    const uint64_t Cleared = ~static_cast<uint64_t>(Delta);
    if (!llvm::isMask_64(Cleared) || Cleared >= kSyntheticStackAlignment)
      return std::nullopt;
    const uint64_t Low =
        (Frame.EntryOffset + static_cast<uint64_t>(Disp)) & Cleared;
    return llvm::SubOverflow(Disp, static_cast<int64_t>(Low), Next)
               ? std::nullopt
               : std::optional(Next);
  }
  default:
    return std::nullopt;
  }
}

/// What the user of \p Operand reads of the address \p Disp; nothing where it
/// may lead to a byte no region says.
std::optional<FrameSplitter::FrameUse>
FrameSplitter::classify(llvm::Use &Operand, int64_t Disp) {
  auto *User = llvm::cast<llvm::Instruction>(Operand.getUser());
  const auto Access = [&](llvm::Type *Type) -> std::optional<FrameUse> {
    const llvm::TypeSize Size = Layout.getTypeStoreSize(Type);
    if (Size.isScalable())
      return std::nullopt;
    return FrameUse{&Operand, Disp, Size.getFixedValue(), Reads::Bytes, {}};
  };
  const auto As = [&](Reads Kind) {
    // A number that leads to memory is the address where its byte is.
    if (Kind == Reads::Number && Objects.ByNumber)
      Kind = Reads::Compare;
    return FrameUse{&Operand, Disp, 0, Kind, {}};
  };
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(User))
    return Access(Load->getType());
  if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User))
    return Operand.getOperandNo() == llvm::StoreInst::getPointerOperandIndex()
               ? Access(Store->getValueOperand()->getType())
               : As(Reads::Address);
  if (const auto *Update = llvm::dyn_cast<llvm::AtomicRMWInst>(User);
      Update && !Operand.getOperandNo())
    return Access(Update->getValOperand()->getType());
  if (const auto *Update = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(User);
      Update && !Operand.getOperandNo())
    return Access(Update->getNewValOperand()->getType());
  if (const auto *Memory = llvm::dyn_cast<llvm::MemIntrinsic>(User)) {
    const auto *Length = llvm::dyn_cast<llvm::ConstantInt>(Memory->getLength());
    if (Length && Length->getValue().isIntN(32) && !Length->isZero())
      return FrameUse{&Operand, Disp, Length->getZExtValue(), Reads::Bytes, {}};
    return As(Reads::Address);
  }
  if (llvm::isa<llvm::ICmpInst>(User))
    return As(Reads::Compare);
  if (llvm::isa<llvm::TruncInst, llvm::PtrToIntInst>(User))
    return As(Reads::Number);
  if (llvm::isa<llvm::GetElementPtrInst>(User)) {
    Indexed = true;
    return As(Reads::Address);
  }
  const auto *Binary = llvm::dyn_cast<llvm::BinaryOperator>(User);
  if (!Binary)
    return As(Reads::Address);
  switch (Binary->getOpcode()) {
  case llvm::Instruction::Xor:
  case llvm::Instruction::Shl:
  case llvm::Instruction::LShr:
  case llvm::Instruction::AShr:
  case llvm::Instruction::Mul:
  case llvm::Instruction::UDiv:
  case llvm::Instruction::SDiv:
  case llvm::Instruction::URem:
  case llvm::Instruction::SRem:
    return As(Reads::Number);
  case llvm::Instruction::Add:
    Indexed = true;
    return As(Reads::Address);
  case llvm::Instruction::Sub:
    // The distance of two addresses is a number. Another value taken from
    // one leaves it in its object.
    if (!Operand.getOperandNo())
      Subtrahends.push_back(Binary->getOperand(1));
    return As(Reads::Address);
  case llvm::Instruction::And: {
    // The low bits of an address are a number.
    const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(
        Binary->getOperand(1 - Operand.getOperandNo()));
    if (Mask && !Mask->isNegative())
      return As(Reads::Number);
    Indexed = true;
    return As(Reads::Address);
  }
  case llvm::Instruction::Or: {
    // A tag goes into bits the stack's alignment leaves clear.
    const auto *Tag = llvm::dyn_cast<llvm::ConstantInt>(
        Binary->getOperand(1 - Operand.getOperandNo()));
    Indexed |= !Tag || Tag->getValue().uge(kSyntheticStackAlignment) ||
               (Tag->getZExtValue() &
                (Frame.EntryOffset + static_cast<uint64_t>(Disp)));
    return As(Reads::Address);
  }
  default:
    return std::nullopt;
  }
}

/// Finds every use of the frame, with each join in turn taken for the one
/// address all its ways bring.  Fails where a use reads the frame by its
/// layout, and says so.
bool FrameSplitter::collect() {
  struct Address {
    llvm::Value *Value;
    int64_t Disp;
    /// Whether the entry stack pointer is not on the way to it. A callback
    /// takes the frame's object itself, and finds its bytes there.
    bool Object;
  };
  for (bool Again = true; Again;) {
    Again = false;
    Known.clear();
    Steps.clear();
    Uses.clear();
    Subtrahends.clear();
    Idle.clear();
    Indexed = false;
    std::vector<Address> Work{
        {Frame.Object, -static_cast<int64_t>(Frame.EntryOffset), true}};
    while (!Work.empty()) {
      const Address At = Work.back();
      Work.pop_back();
      for (llvm::Use &Operand : At.Value->uses()) {
        auto *User = llvm::dyn_cast<llvm::Instruction>(Operand.getUser());
        if (!User || !Budget)
          return false;
        --Budget;
        auto *Join = llvm::dyn_cast<llvm::PHINode>(User);
        const auto Next = Join && !Choices.contains(Join)
                              ? std::optional(At.Disp)
                              : step(Operand, At.Disp);
        if (Next) {
          if (Known.try_emplace(User, *Next).second) {
            Steps.push_back(User);
            Work.push_back({User, *Next, At.Object && User != Frame.End});
          }
          continue;
        }
        // It does not matter where a value leads that nothing reads.
        if (unobserved(*User)) {
          Idle.insert(User);
          continue;
        }
        const auto Use = classify(Operand, At.Disp);
        if (!Use || (At.Object && Use->Kind != Reads::Bytes))
          return false;
        Uses.push_back(*Use);
      }
    }
    for (const llvm::Instruction *Step : Steps) {
      const auto *Join = llvm::dyn_cast<llvm::PHINode>(Step);
      if (!Join)
        continue;
      const int64_t Disp = Known.lookup(Join);
      if (llvm::any_of(Join->incoming_values(), [&](const llvm::Value *From) {
            const auto At = Known.find(From);
            return At == Known.end() || At->second != Disp;
          })) {
        Choices.insert(Join);
        Again = true;
      }
    }
  }
  return true;
}

/// Whether all that the function reaches through \p Choice, where that is the
/// address \p Disp, lies in the region of that address: what two ways choose
/// between, or a loop moves, points into the object it starts in.
bool FrameSplitter::staysIn(size_t Region, llvm::Instruction &Choice,
                            int64_t Disp) {
  FrameAddressWalk<llvm::Instruction *> Walk(&Choice, Disp);
  while (const auto At = Walk.next()) {
    Chosen.insert(At->Value);
    for (llvm::Use &Operand : At->Value->uses()) {
      auto *User = llvm::dyn_cast<llvm::Instruction>(Operand.getUser());
      if (!User || !Budget)
        return false;
      --Budget;
      const bool Joins =
          llvm::isa<llvm::PHINode>(User) ||
          (llvm::isa<llvm::SelectInst>(User) && Operand.getOperandNo());
      if (const auto Next =
              Joins ? std::optional(At->Disp) : step(Operand, At->Disp)) {
        Walk.leadsTo(User, *Next);
        continue;
      }
      const auto Use = classify(Operand, At->Disp);
      if (!Use)
        return false;
      if (Use->Kind == Reads::Bytes || Use->Kind == Reads::Address)
        Walk.reaches(At->Disp, Use->Bytes);
    }
  }
  return Walk.complete() &&
         llvm::all_of(Walk.reached(), [&](const FrameRegion &Run) {
           return holds(Region, Run.Begin,
                        static_cast<uint64_t>(Run.End - Run.Begin));
         });
}

/// Finds the region of each use. Fails where one reaches past them.
bool FrameSplitter::settle() {
  llvm::erase_if(Uses, [&](const FrameUse &Use) {
    if (Use.Kind != Reads::Bytes || regionOf(Use.Disp, Use.Bytes))
      return false;
    // An argument the function's entry stores for code that never reads it.
    auto *User = llvm::cast<llvm::Instruction>(Use.Operand->getUser());
    if (!llvm::isa<llvm::StoreInst>(User) ||
        User->getParent() != &F.getEntryBlock() || touches(Use.Disp, Use.Bytes))
      return false;
    Idle.insert(User);
    return true;
  });
  for (FrameUse &Use : Uses) {
    if (Use.Kind == Reads::Number)
      continue;
    Use.Region = Use.Kind == Reads::Bytes ? regionOf(Use.Disp, Use.Bytes)
                                          : regionOfAddress(Use.Disp);
    auto *User = llvm::cast<llvm::Instruction>(Use.Operand->getUser());
    if (Use.Region) {
      if (llvm::isa<llvm::PHINode, llvm::SelectInst>(User) &&
          !staysIn(*Use.Region, *User, Use.Disp))
        return false;
      continue;
    }
    // Two addresses are told apart by where their bytes lie.
    if (Use.Kind != Reads::Compare ||
        (llvm::isa<llvm::ICmpInst>(User) &&
         Known.contains(User->getOperand(1 - Use.Operand->getOperandNo()))))
      return false;
    Use.Kind = Reads::Number;
  }
  // An index may start outside its object. The distance of two addresses is
  // none.
  Indexed |= llvm::any_of(Subtrahends, [&](const llvm::Value *Taken) {
    return !Known.contains(Taken) && !Chosen.contains(Taken);
  });
  return !Indexed || Objects.Indexed || Regions.size() < 2;
}

void FrameSplitter::rewrite() {
  llvm::LLVMContext &Context = F.getContext();
  llvm::Type *Byte = llvm::Type::getInt8Ty(Context);
  const auto IsAligned = [&](int64_t Disp) {
    return (static_cast<int64_t>(Frame.EntryOffset) + Disp) %
               static_cast<int64_t>(kSyntheticStackAlignment) ==
           0;
  };
  // What an address's low bits say of it goes with it. No access relies on an
  // alignment its bytes never had.
  const auto AsStack = [&](const FrameUse &Use) {
    if (!IsAligned(Use.Disp))
      return false;
    if (Use.Kind != Reads::Bytes || Use.Bytes >= kSyntheticStackAlignment)
      return true;
    auto *User = llvm::cast<llvm::Instruction>(Use.Operand->getUser());
    return llvm::isa<llvm::LoadInst, llvm::StoreInst>(User) &&
           llvm::getLoadStoreAlignment(User) >=
               llvm::Align(kSyntheticStackAlignment);
  };
  // A mask or an index can lead to an address as aligned as the stack from
  // one that is not.
  std::vector<bool> Handed(Regions.size(), KeepsAll),
      FullyAligned(Regions.size(),
                   Indexed || Objects.Indexed || Objects.ByNumber);
  std::vector<uint64_t> Told(Regions.size(), 1);
  bool NamesEntry = false, NamesEnds = false;
  for (const FrameUse &Use : Uses) {
    if (!Use.Region) {
      NamesEntry = true;
      continue;
    }
    if (Use.Kind != Reads::Bytes) {
      Handed[*Use.Region] = true;
      NamesEnds |= Use.Disp == Regions[*Use.Region].End;
      Told[*Use.Region] = std::max(Told[*Use.Region],
                                   frameBitsAlignment(bitsTold(*Use.Operand)));
    }
    if (AsStack(Use))
      FullyAligned[*Use.Region] = true;
  }
  // The stack's alignment tells the lowest bits of an address, whatever the
  // size of its object.
  std::vector<FramePiece> Pieces;
  for (size_t I = 0; I < Regions.size(); ++I)
    if (Handed[I])
      Pieces.push_back(
          {Regions[I],
           std::max(Told[I], frameRegionAlignment(Regions[I], Frame.EntryOffset,
                                                  FullyAligned[I]))});
  const FrameStorage Storage =
      layOutFrameStorage(std::move(Pieces), Frame.EntryOffset, NamesEntry);

  llvm::IRBuilder<> Entry(Frame.Object);
  llvm::AllocaInst *Object = nullptr;
  if (Storage.Size) {
    Object =
        Entry.CreateAlloca(llvm::ArrayType::get(Byte, Storage.Size), nullptr);
    Object->setAlignment(llvm::Align(Storage.Alignment));
    setFrameAllocationPieces(*Object,
                             {Frame.EntryOffset, NamesEnds, Storage.Pieces});
  }
  // Where each run of bytes that stay together now begins: a region some
  // address of which goes elsewhere, and an object of the others.
  struct Run {
    FrameRegion Bytes;
    llvm::AllocaInst *Storage = nullptr;
    uint64_t Offset = 0;
    /// The one type it is read and written as.
    llvm::Type *Type = nullptr;
    bool AsStack = false;
  };
  std::map<int64_t, Run> Runs;
  for (size_t I = 0; I < Regions.size(); ++I)
    if (Handed[I])
      Runs[Regions[I].Begin] = {Regions[I], Object,
                                *Storage.offsetOf(Regions[I].Begin)};
  std::vector<const FrameUse *> Accesses;
  for (const FrameUse &Use : Uses)
    if (Use.Region && !Handed[*Use.Region])
      Accesses.push_back(&Use);
  llvm::stable_sort(Accesses, [](const FrameUse *A, const FrameUse *B) {
    return A->Disp < B->Disp;
  });
  const auto TypeOf = [&](const FrameUse &Use) -> llvm::Type * {
    auto *User = llvm::cast<llvm::Instruction>(Use.Operand->getUser());
    if (!llvm::isa<llvm::LoadInst, llvm::StoreInst>(User))
      return nullptr;
    llvm::Type *Type = llvm::getLoadStoreType(User);
    return Layout.getTypeStoreSize(Type) == Layout.getTypeAllocSize(Type)
               ? Type
               : nullptr;
  };
  Run *Last = nullptr;
  for (const FrameUse *Use : Accesses) {
    const int64_t End = Use->Disp + static_cast<int64_t>(Use->Bytes);
    if (!Last || Use->Disp >= Last->Bytes.End) {
      Last = &Runs[Use->Disp];
      Last->Bytes = {Use->Disp, End};
      Last->Type = TypeOf(*Use);
    } else if (Use->Disp != Last->Bytes.Begin || End != Last->Bytes.End ||
               TypeOf(*Use) != Last->Type) {
      Last->Bytes.End = std::max(Last->Bytes.End, End);
      Last->Type = nullptr;
    }
    Last->AsStack |= AsStack(*Use);
  }
  for (auto &[Begin, Bytes] : Runs) {
    if (Bytes.Storage)
      continue;
    const uint64_t Alignment =
        frameRegionAlignment(Bytes.Bytes, Frame.EntryOffset, Bytes.AsStack);
    const auto Size =
        static_cast<uint64_t>(Bytes.Bytes.End - Bytes.Bytes.Begin);
    Bytes.Offset =
        (Frame.EntryOffset + static_cast<uint64_t>(Begin)) % Alignment;
    if (Bytes.Offset)
      Bytes.Type = nullptr;
    Bytes.Storage = Entry.CreateAlloca(
        Bytes.Type ? Bytes.Type
                   : llvm::ArrayType::get(Byte, Bytes.Offset + Size),
        nullptr, frameSlotName(Begin));
    Bytes.Storage->setAlignment(llvm::Align(Alignment));
    Bytes.Storage->setMetadata(
        kSlotAttachment, numbers(Context, {static_cast<uint64_t>(Begin)}));
  }

  // The address as the original's frame pointer had it, in \p Type.
  const auto NumberOf = [&](llvm::IRBuilder<> &B, llvm::Value *Address,
                            llvm::Type *Type) {
    llvm::Type *Narrow = Frame.EntrySP->getType();
    return Type->getIntegerBitWidth() > Narrow->getIntegerBitWidth()
               ? B.CreateSExt(B.CreatePtrToInt(Address, Narrow), Type)
               : B.CreatePtrToInt(Address, Type);
  };
  const auto AddressOf = [&](llvm::IRBuilder<> &B, const FrameUse &Use,
                             llvm::Type *Type) -> llvm::Value * {
    if (!Use.Region) {
      llvm::Type *Number =
          Type->isIntegerTy() ? Type : Frame.EntrySP->getType();
      llvm::Value *Address = B.CreateAdd(
          NumberOf(B, Object, Number),
          llvm::ConstantInt::getSigned(Number, Storage.EntryPlace + Use.Disp));
      return Type->isIntegerTy() ? Address : B.CreateIntToPtr(Address, Type);
    }
    // An address past the end of its region has no other.
    const Run &Holds = Handed[*Use.Region]
                           ? Runs.at(Regions[*Use.Region].Begin)
                           : std::prev(Runs.upper_bound(Use.Disp))->second;
    const uint64_t Offset =
        Holds.Offset + static_cast<uint64_t>(Use.Disp - Holds.Bytes.Begin);
    llvm::Value *Address =
        Offset ? B.CreateInBoundsGEP(Byte, Holds.Storage, B.getInt64(Offset),
                                     kFrameSlot)
               : Holds.Storage;
    return Type->isIntegerTy() ? NumberOf(B, Address, Type) : Address;
  };
  // A block that enters a PHI twice brings one value.
  std::map<std::tuple<llvm::BasicBlock *, int64_t, llvm::Type *>, llvm::Value *>
      Brought;
  for (const FrameUse &Use : Uses) {
    llvm::Type *Type = Use.Operand->get()->getType();
    auto *User = llvm::cast<llvm::Instruction>(Use.Operand->getUser());
    llvm::Value **Shared = nullptr;
    if (auto *Join = llvm::dyn_cast<llvm::PHINode>(User)) {
      auto *From = Join->getIncomingBlock(*Use.Operand);
      Shared = &Brought[{From, Use.Disp, Type}];
      User = From->getTerminator();
    }
    llvm::Value *Address = Shared ? *Shared : nullptr;
    if (!Address) {
      // Nothing stands before the instruction a handler begins with.
      llvm::IRBuilder<> B(User->isEHPad() ? Frame.Object : operandPlace(User));
      Address = AddressOf(B, Use, Type);
      if (Shared)
        *Shared = Address;
    }
    Use.Operand->set(Address);
  }
  // The return register of a function without a value holds a constant where
  // the leftovers go, as where it was never set.
  if (!Idle.empty() && llvm_value_provenance::returnsNoValue(F))
    for (llvm::BasicBlock &BB : F)
      if (auto *Return = llvm::dyn_cast<llvm::ReturnInst>(BB.getTerminator());
          Return && Return->getReturnValue())
        Return->setOperand(0, llvm::Constant::getNullValue(F.getReturnType()));
  for (llvm::Instruction *Reader : Idle)
    if (!Reader->isTerminator())
      Steps.push_back(Reader);
  for (llvm::Instruction *Old : Steps)
    if (!Old->use_empty())
      Old->replaceAllUsesWith(llvm::PoisonValue::get(Old->getType()));
  for (llvm::Instruction *Old : Steps)
    Old->eraseFromParent();
  if (Object)
    Object->takeName(Frame.Object);
  Frame.Object->eraseFromParent();
}

bool FrameSplitter::run() {
  if (Frame.Object->getAlign() > llvm::Align(kSyntheticStackAlignment) ||
      !collect() || !settle())
    return false;
  rewrite();
  return true;
}

} // namespace

void setFrameRegions(llvm::AllocaInst &Frame, const FrameObjects &Objects) {
  const bool HasAlignment =
      llvm::any_of(Objects.Regions,
                   [](const FrameRegion &R) { return R.BorrowAlignment != 0; });
  std::vector<uint64_t> Values{(Objects.ReturnsAgain ? kReturnsAgain : 0) |
                               (Objects.Indexed ? kIndexed : 0) |
                               (Objects.ByNumber ? kByNumber : 0) |
                               (HasAlignment ? kHasBorrowAlignment : 0)};
  for (const FrameRegion &Region : Objects.Regions) {
    Values.insert(Values.end(), {static_cast<uint64_t>(Region.Begin),
                                 static_cast<uint64_t>(Region.End)});
    if (HasAlignment)
      Values.push_back(Region.BorrowAlignment);
  }
  Frame.setMetadata(kRegionsAttachment, numbers(Frame.getContext(), Values));
}

void setFrameAllocationPieces(llvm::AllocaInst &Frame,
                              const FrameAllocationPieces &Placed) {
  std::vector<uint64_t> Values{Placed.EntryOffset, Placed.NamesEnds};
  for (const FramePiece &Piece : Placed.Pieces)
    Values.insert(Values.end(),
                  {static_cast<uint64_t>(Piece.Region.Begin),
                   static_cast<uint64_t>(Piece.Region.End), Piece.Offset});
  Frame.setMetadata(kPiecesAttachment, numbers(Frame.getContext(), Values));
}

std::optional<FrameAllocationPieces>
getFrameAllocationPieces(const llvm::AllocaInst &Frame) {
  const auto Values = numbers(Frame.getMetadata(kPiecesAttachment));
  if (!Values || Values->size() % 3 != 2)
    return std::nullopt;
  FrameAllocationPieces Result;
  Result.EntryOffset = (*Values)[0];
  Result.NamesEnds = (*Values)[1];
  for (size_t I = 2; I < Values->size(); I += 3)
    Result.Pieces.push_back(
        {FrameRegion{static_cast<int64_t>((*Values)[I]),
                     static_cast<int64_t>((*Values)[I + 1])},
         /*Alignment=*/1, (*Values)[I + 2]});
  return Result;
}

std::optional<int64_t> getFrameAllocationSlot(const llvm::AllocaInst &Local) {
  const auto Values = numbers(Local.getMetadata(kSlotAttachment));
  return Values && Values->size() == 1
             ? std::optional(static_cast<int64_t>(Values->front()))
             : std::nullopt;
}

llvm::PreservedAnalyses
SplitPrivateFramePass::run(llvm::Function &F, llvm::FunctionAnalysisManager &) {
  const auto Frame = findPrivateFrame(F);
  const FrameRegions Objects =
      Frame ? frameRegionsOf(*Frame->Object) : std::nullopt;
  if (!Objects || !FrameSplitter(F, *Frame, *Objects).run())
    return llvm::PreservedAnalyses::all();
  llvm::PreservedAnalyses Preserved;
  Preserved.preserveSet<llvm::CFGAnalyses>();
  return Preserved;
}

} // namespace neverd
