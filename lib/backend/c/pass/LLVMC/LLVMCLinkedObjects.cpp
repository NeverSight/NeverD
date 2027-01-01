//===- LLVMCLinkedObjects.cpp - Image objects named by symbol ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A single function's LLVM C reads the image through one external byte
/// array, the loaded image's storage, which its provider relocates and
/// initializes. An object the program links by its symbol, as the type_info
/// a catch compares, the virtual table a constructor stores or an object the
/// dynamic loader copied, has one identity in the program. Named by that
/// symbol, its address is the same object in the image's own process and in
/// a program built again from the C; as an offset into the storage it is
/// that object only where the provider is the image itself. HighC's
/// single-function unit names these objects by symbol too. In a whole
/// program an external GOT mirror may also cover the program's own writable
/// objects. Recover those definitions only for complete, disjoint accesses.
//===----------------------------------------------------------------------===//
#include "LLVMCLinkedObjects.h"

#include "../../../RelocatedCodePointer.h"
#include "../../LinkedObjects.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Transforms/Utils/Local.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd::llvmc {

namespace {

/// The most steps one integer takes to compute from literals.
constexpr unsigned LiteralBudget = 16;

/// The integer \p Value computes from literals alone. An unoptimized module
/// keeps such a computation as instructions (`sub i64 15768, 15752`), which
/// LLVM C reads as its value.
std::optional<llvm::APInt> literal(const llvm::Value *Value, unsigned &Budget) {
  if (Budget == 0 || !Value->getType()->isIntegerTy())
    return std::nullopt;
  --Budget;
  if (const auto *Constant = llvm::dyn_cast<llvm::ConstantInt>(Value))
    return Constant->getValue();
  const auto *Op = llvm::dyn_cast<llvm::Operator>(Value);
  if (!Op)
    return std::nullopt;
  const unsigned Bits = Value->getType()->getIntegerBitWidth();
  switch (Op->getOpcode()) {
  case llvm::Instruction::ZExt:
  case llvm::Instruction::SExt:
  case llvm::Instruction::Trunc: {
    const auto Operand = literal(Op->getOperand(0), Budget);
    if (!Operand)
      return std::nullopt;
    return Op->getOpcode() == llvm::Instruction::SExt
               ? Operand->sext(Bits)
               : Operand->zextOrTrunc(Bits);
  }
  case llvm::Instruction::Add:
  case llvm::Instruction::Sub:
  case llvm::Instruction::Mul:
  case llvm::Instruction::And:
  case llvm::Instruction::Or:
  case llvm::Instruction::Xor:
  case llvm::Instruction::Shl: {
    const auto Left = literal(Op->getOperand(0), Budget);
    const auto Right = Left ? literal(Op->getOperand(1), Budget) : std::nullopt;
    if (!Right)
      return std::nullopt;
    switch (Op->getOpcode()) {
    case llvm::Instruction::Add:
      return *Left + *Right;
    case llvm::Instruction::Sub:
      return *Left - *Right;
    case llvm::Instruction::Mul:
      return *Left * *Right;
    case llvm::Instruction::And:
      return *Left & *Right;
    case llvm::Instruction::Or:
      return *Left | *Right;
    case llvm::Instruction::Xor:
      return *Left ^ *Right;
    default:
      if (Right->uge(Bits))
        return std::nullopt;
      return Left->shl(*Right);
    }
  }
  default:
    return std::nullopt;
  }
}

/// A link in an address computation from the storage: a GEP of a pointer
/// link, the integer of one, or that integer plus or less a literal.
struct Link {
  /// The byte offset into the storage the link addresses.
  llvm::APInt Offset;
};

// Links common to a selected function's provider and a whole unit's
// external pointer mirror. Keep intermediate addresses: two constant
// offsets from the same base can end in different objects.
class StorageAddresses {
public:
  StorageAddresses(llvm::GlobalVariable &Storage, bool FollowIntToPtr)
      : StorageAddresses(Storage, Storage.getParent()->getDataLayout(),
                         FollowIntToPtr) {}

  StorageAddresses(llvm::Value &Storage, const llvm::DataLayout &Layout,
                   bool FollowIntToPtr)
      : Layout(Layout), FollowIntToPtr(FollowIntToPtr) {
    const unsigned Bits = Layout.getPointerSizeInBits();
    std::vector<llvm::Value *> Work{&Storage};
    Links.emplace(&Storage, Link{llvm::APInt(Bits, 0)});
    while (!Work.empty()) {
      llvm::Value *From = Work.back();
      Work.pop_back();
      const llvm::APInt Offset = Links.at(From).Offset;
      for (llvm::User *User : From->users()) {
        if (Links.count(User))
          continue;
        const auto Next = extend(*User, *From, Offset);
        if (!Next)
          continue;
        Links.emplace(User, Link{*Next});
        Order.push_back(User);
        Work.push_back(User);
      }
    }
  }

  std::map<llvm::Value *, Link> Links;
  std::vector<llvm::Value *> Order;

private:
  /// The offset \p User addresses when it extends the link \p From at
  /// \p Offset, if it does.
  std::optional<llvm::APInt> extend(llvm::User &User, llvm::Value &From,
                                    const llvm::APInt &Offset) const {
    const unsigned Bits = Offset.getBitWidth();
    if (auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(&User)) {
      if (GEP->getPointerOperand() != &From || GEP->getType()->isVectorTy() ||
          Layout.getIndexSizeInBits(GEP->getPointerAddressSpace()) != Bits)
        return std::nullopt;
      llvm::SmallMapVector<llvm::Value *, llvm::APInt, 4> Variables;
      llvm::APInt Constant(Bits, 0);
      if (!GEP->collectOffset(Layout, Bits, Variables, Constant))
        return std::nullopt;
      for (const auto &[Variable, Scale] : Variables) {
        unsigned Budget = LiteralBudget;
        const auto Value = literal(Variable, Budget);
        if (!Value)
          return std::nullopt;
        Constant += Value->sextOrTrunc(Bits) * Scale;
      }
      return Offset + Constant;
    }
    if (auto *Cast = llvm::dyn_cast<llvm::PtrToIntOperator>(&User))
      return Cast->getType()->isIntegerTy(Bits) ? std::optional(Offset)
                                                : std::nullopt;
    if (!From.getType()->isIntegerTy())
      return std::nullopt;
    auto *Op = llvm::dyn_cast<llvm::Operator>(&User);
    if (Op && FollowIntToPtr &&
        Op->getOpcode() == llvm::Instruction::IntToPtr &&
        From.getType()->isIntegerTy(Bits) && User.getType()->isPointerTy() &&
        User.getType()->getPointerAddressSpace() == 0)
      return Offset;
    if (!Op || (Op->getOpcode() != llvm::Instruction::Add &&
                Op->getOpcode() != llvm::Instruction::Sub))
      return std::nullopt;
    const bool FromLeft = Op->getOperand(0) == &From;
    if (!FromLeft && (Op->getOpcode() == llvm::Instruction::Sub ||
                      Op->getOperand(1) != &From))
      return std::nullopt;
    unsigned Budget = LiteralBudget;
    const auto Other = literal(Op->getOperand(FromLeft ? 1 : 0), Budget);
    if (!Other || Other->getBitWidth() != Bits)
      return std::nullopt;
    return Op->getOpcode() == llvm::Instruction::Add ? Offset + *Other
                                                     : Offset - *Other;
  }

  const llvm::DataLayout &Layout;
  bool FollowIntToPtr;
};

class LinkedObjectNamer {
public:
  LinkedObjectNamer(llvm::Module &Module, const BinaryImage &Image,
                    const LinkedObjectMap &Objects)
      : Module(Module), Image(Image), Layout(Module.getDataLayout()),
        Objects(Objects) {}

  void name(llvm::GlobalVariable &Storage, va_t Base) {
    StorageAddresses Addresses(Storage, /*FollowIntToPtr=*/false);
    const auto &Links = Addresses.Links;
    std::vector<llvm::Instruction *> Replaced;
    for (llvm::Value *Value : Addresses.Order) {
      const llvm::APInt &Offset = Links.at(Value).Offset;
      if (Offset.isNegative())
        continue;
      const uint64_t Address = Base + Offset.getZExtValue();
      const auto *Object = linkedObjectHolding(Image, Objects, Address);
      if (!Object)
        continue;
      llvm::Constant *Declared = declaration(Object->second.Name);
      if (!Declared)
        continue;
      llvm::Constant *Named = llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(Module.getContext()), Declared,
          llvm::ConstantInt::get(Layout.getIntPtrType(Module.getContext()),
                                 Address - Object->first));
      if (Value->getType()->isIntegerTy())
        Named = llvm::ConstantExpr::getPtrToInt(Named, Value->getType());
      // A link further on computes its own address, which may lie in
      // another object or none.
      Value->replaceUsesWithIf(
          Named, [&](llvm::Use &Use) { return !Links.count(Use.getUser()); });
      if (auto *Instruction = llvm::dyn_cast<llvm::Instruction>(Value))
        Replaced.push_back(Instruction);
    }
    for (llvm::Instruction *Instruction : Replaced)
      llvm::RecursivelyDeleteTriviallyDeadInstructions(Instruction);
  }

private:
  /// The declaration of \p Symbol, by its C name: one the module has, else a
  /// new external byte array marked a data symbol. Null where the name is
  /// another definition's or a function's.
  llvm::Constant *declaration(const std::string &Symbol) {
    const llvm::StringRef Name =
        cNameOfSymbol(Symbol, Image.Format, Image.Arch);
    if (llvm::GlobalValue *Existing = Module.getNamedValue(Name)) {
      auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Existing);
      return Global && Global->isDeclaration() ? Global : nullptr;
    }
    auto *Global = new llvm::GlobalVariable(
        Module,
        llvm::ArrayType::get(llvm::Type::getInt8Ty(Module.getContext()), 0),
        /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage, nullptr,
        Name);
    data_symbol::mark(*Global);
    return Global;
  }

  llvm::Module &Module;
  const BinaryImage &Image;
  const llvm::DataLayout &Layout;
  const LinkedObjectMap &Objects;
};

struct ObjectUse {
  llvm::Use *Base;
  uint64_t Offset;
  uint64_t Displacement;
};

struct ObjectDefinition {
  uint64_t Size = 0;
  std::vector<ObjectUse> Uses;
  llvm::Constant *Initializer = nullptr;
  bool GOT = false;
  bool Required = false;
  std::optional<va_t> Pointee;
  int64_t Addend = 0;
  std::optional<MIPSGOTPageBinding> Page;
  llvm::GlobalVariable *Global = nullptr;
};

using ObjectDefinitions = std::map<va_t, ObjectDefinition>;

bool accessFits(const llvm::Use &Use, const llvm::DataLayout &Layout,
                uint64_t Remaining) {
  const auto *User = Use.getUser();
  llvm::Type *Type = nullptr;
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(User))
    Type = Load->getType();
  else if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User);
           Store && Use.getOperandNo() == Store->getPointerOperandIndex())
    Type = Store->getValueOperand()->getType();
  if (!Type)
    return false;
  const auto Bytes = Layout.getTypeStoreSize(Type);
  return !Bytes.isScalable() && Bytes.getFixedValue() <= Remaining;
}

// When the scaled index precedes the object's constant displacement, move
// the part common to every access before the index. For example i386 reads
// the halves of a table element at Base + Index + K and Base + Index + K + 4.
// Keep the index shared, and the second read four bytes after the first.
uint64_t commonDisplacement(const llvm::Use &Use) {
  const auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(Use.getUser());
  if (!GEP || GEP->use_empty() || GEP->getPointerAddressSpace() != 0 ||
      Use.getOperandNo() != GEP->getPointerOperandIndex())
    return 0;
  uint64_t Common = InvalidVA;
  for (const auto *User : GEP->users()) {
    const auto *Step = llvm::dyn_cast<llvm::GetElementPtrInst>(User);
    if (!Step || Step->getPointerOperand() != GEP ||
        Step->getNumIndices() != 1 ||
        !Step->getSourceElementType()->isIntegerTy(8))
      return 0;
    const auto *Index = llvm::dyn_cast<llvm::ConstantInt>(Step->getOperand(1));
    if (!Index || Index->isNegative() ||
        Index->getBitWidth() > GEP->getDataLayout().getIndexSizeInBits(
                                   GEP->getPointerAddressSpace()))
      return 0;
    Common = std::min(Common, Index->getZExtValue());
  }
  return Common;
}

// Keep the GEP itself. Only rebase its pointer when even the last possible
// element, including every byte read or written there, is inside the object.
bool indexedAccessFits(const llvm::Use &Use, const llvm::DataLayout &Layout,
                       uint64_t Remaining, uint64_t Displacement) {
  const auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(Use.getUser());
  if (!GEP || Use.getOperandNo() != GEP->getPointerOperandIndex() ||
      GEP->getNumIndices() != 1 || !GEP->getType()->isPointerTy())
    return false;
  const auto Stride = Layout.getTypeAllocSize(GEP->getSourceElementType());
  const auto Max =
      llvm::computeKnownBits(GEP->getOperand(1), Layout).getMaxValue();
  if (Stride.isScalable() || !Stride.getFixedValue() || Max.isNegative() ||
      Max.getActiveBits() >=
          Layout.getIndexSizeInBits(GEP->getPointerAddressSpace()) ||
      Max.getLimitedValue() > (Remaining - 1) / Stride.getFixedValue())
    return false;
  Remaining -= Max.getZExtValue() * Stride.getFixedValue();
  return llvm::all_of(GEP->uses(), [&](const llvm::Use &Access) {
    if (!Displacement)
      return accessFits(Access, Layout, Remaining);
    const auto *Step = llvm::cast<llvm::GetElementPtrInst>(Access.getUser());
    const auto *Index = llvm::cast<llvm::ConstantInt>(Step->getOperand(1));
    const uint64_t Extra = Index->getZExtValue() - Displacement;
    return Extra < Remaining &&
           llvm::all_of(
               Step->uses(),
               [&](const llvm::Use &Part) {
                 return accessFits(Part, Layout, Remaining - Extra);
               });
  });
}

// Unoptimized functions spill a table's base even if a later indexed load
// already uses the base directly. Follow any full-width reloads from that
// frame slot too. A spill is not evidence for splitting a surrounding object.
bool spillsObjectBase(llvm::Use &Use, const llvm::DataLayout &Layout,
                      uint64_t Size) {
  auto *Store = llvm::dyn_cast<llvm::StoreInst>(Use.getUser());
  if (!Store || Use.getOperandNo() != 0 || !Store->isSimple())
    return false;
  auto *Slot = Store->getPointerOperand();
  if (!llvm::isa<llvm::AllocaInst>(llvm::getUnderlyingObject(Slot)))
    return false;
  for (auto *User : Slot->users()) {
    if (User == Store)
      continue;
    auto *Load = llvm::dyn_cast<llvm::LoadInst>(User);
    if (!Load || !Load->isSimple() || Load->getType() != Use->getType())
      return false;
    StorageAddresses Reload(*Load, Layout, /*FollowIntToPtr=*/true);
    for (const auto &[Link, Address] : Reload.Links)
      for (llvm::Use &Access : Link->uses()) {
        if (Reload.Links.count(Access.getUser()))
          continue;
        if (Address.Offset.isNegative() || Address.Offset.uge(Size) ||
            !accessFits(Access, Layout, Size - Address.Offset.getZExtValue()))
          return false;
      }
  }
  return true;
}

// A resolver is part of the loader's state. A neighbouring STT_OBJECT can
// have storage of its own only if no use through the old mirror may alias it.
// Check the entire use graph before replacing any address. An unbounded index,
// an access spanning objects, or a use of the GOT itself keeps the mirror.
bool collectObjectUses(llvm::GlobalVariable &Storage, va_t Base, uint64_t Size,
                       const StorageAddresses &Addresses,
                       ObjectDefinitions &Objects) {
  const auto &Layout = Storage.getParent()->getDataLayout();
  for (const auto &[Value, Link] : Addresses.Links)
    for (llvm::Use &Use : Value->uses()) {
      llvm::User *User = Use.getUser();
      if (Addresses.Links.count(User))
        continue;
      if (Link.Offset.isNegative() || Link.Offset.uge(Size))
        return false;
      const uint64_t Displacement = commonDisplacement(Use);
      if (Displacement >= Size - Link.Offset.getZExtValue())
        return false;
      const va_t Addr = Base + Link.Offset.getZExtValue() + Displacement;
      auto It = Objects.upper_bound(Addr);
      if (It == Objects.begin())
        return false;
      --It;
      ObjectDefinition &Object = It->second;
      const uint64_t Offset = Addr - It->first;
      if (Offset >= Object.Size)
        return false;
      if (!accessFits(Use, Layout, Object.Size - Offset) &&
          !indexedAccessFits(Use, Layout, Object.Size - Offset, Displacement) &&
          (Offset != 0 || (!llvm::isa<llvm::ReturnInst>(User) &&
                           !spillsObjectBase(Use, Layout, Object.Size))))
        return false;
      Object.Uses.push_back({&Use, Offset, Displacement});
    }
  return true;
}

// No pointer is initialized with its old numeric address. A complete
// relocated code word can name the corresponding definition. Other fixups,
// including partial words and dynamically supplied data, need their provider.
llvm::Constant *
objectInitializer(llvm::Module &Module, const BinaryImage &Image, va_t Addr,
                  uint64_t Size, const RelocationProvenanceIndex &Relocations,
                  const std::map<va_t, llvm::Function *> &Entries) {
  const Section *Sec = Image.getSectionFor(Addr);
  if (!Sec || !Sec->isWritable() || Sec->isExecutable() ||
      (Sec->Type != llvm::ELF::SHT_PROGBITS &&
       Sec->Type != llvm::ELF::SHT_NOBITS) ||
      Size > Sec->Size - (Addr - Sec->VA) ||
      Size > limits::kMaxWholeProgramStretchLen ||
      Image.readOnlyAfterRelocations(Addr, Size) ||
      overlapsRuntimeCallablePointerSlot(Image, Addr, Size, &Relocations))
    return nullptr;
  const unsigned Width = Image.getPointerSize();
  const va_t First = Addr - std::min<va_t>(Addr, Width - 1);
  const va_t End = Addr + Size;
  auto &Context = Module.getContext();
  if (!hasRelocationProvenanceIn(Image, First, End, &Relocations)) {
    if (Sec->Type == llvm::ELF::SHT_NOBITS)
      return llvm::ConstantAggregateZero::get(
          llvm::ArrayType::get(llvm::Type::getInt8Ty(Context), Size));
    if (const auto *Bytes = Image.readVA(Addr, Size))
      return llvm::ConstantDataArray::get(Context, llvm::ArrayRef(Bytes, Size));
    return nullptr;
  }
  // Keep adjacent callbacks in the same object. A vacant word needs
  // no binding. Every other word must name a unique local definition.
  if (!Size || Size % Width || (Size > Width && Addr % Width) ||
      Image.hasBytePatchIn(Addr, Size) ||
      hasRelocationProvenanceIn(Image, First, Addr, &Relocations))
    return nullptr;
  const auto *Bytes = Image.readVA(Addr, Size);
  if (!Bytes)
    return nullptr;
  auto *Word = Module.getDataLayout().getIntPtrType(Context);
  llvm::SmallVector<llvm::Constant *, 4> Values;
  for (va_t Slot = Addr; Slot < End; Slot += Width) {
    const auto Value = readPtr(Bytes + (Slot - Addr), Width == 8,
                               archLittleEndian(Image.Arch));
    if (!Image.CodePtrRelocSlots.contains(Slot)) {
      // A zero with a fixup can still acquire a value from the loader.
      if (Value || Image.findImportAt(Slot) ||
          hasRelocationProvenanceIn(Image, Slot, Slot + Width, &Relocations))
        return nullptr;
      Values.push_back(llvm::ConstantInt::get(Word, 0));
      continue;
    }
    if (Image.DataPtrRelocSlots.contains(Slot) ||
        Image.RelDataPtrRelocSlots.contains(Slot) ||
        Image.RelCodeRelocSlots.contains(Slot) || Image.findImportAt(Slot) ||
        hasRelocationProvenanceIn(Image, Slot + 1, Slot + Width, &Relocations))
      return nullptr;
    const auto Target = relocatedCodePointerEntry(Image, Value);
    if (!Target || Image.isRuntimeFunctionAt(*Target))
      return nullptr;
    auto It = Entries.find(*Target);
    if (It == Entries.end() || !It->second)
      return nullptr;
    Values.push_back(llvm::ConstantExpr::getPtrToInt(It->second, Word));
  }
  if (Values.size() == 1)
    return Values.front();
  return llvm::ConstantArray::get(llvm::ArrayType::get(Word, Values.size()),
                                  Values);
}

// A local GOT word can name a writable object in the same mirror. Check
// every access through the loaded address as well as direct mirror uses.
// An alignment test observes only low bits preserved by the new definition.
bool localAddressUsesFit(llvm::LoadInst &Load, const llvm::DataLayout &Layout,
                         va_t Address, uint64_t Size) {
  StorageAddresses Derived(Load, Layout, /*FollowIntToPtr=*/true);
  const auto Alignment = llvm::commonAlignment(
      llvm::Align(limits::kMaxEmbeddedDataAlignment), Address);
  for (const auto &[Value, Link] : Derived.Links)
    for (llvm::Use &Use : Value->uses()) {
      if (Derived.Links.count(Use.getUser()))
        continue;
      if (Link.Offset.isNegative() || Link.Offset.uge(Size))
        return false;
      if (accessFits(Use, Layout, Size - Link.Offset.getZExtValue()))
        continue;
      const auto *Op = llvm::dyn_cast<llvm::BinaryOperator>(Use.getUser());
      if (!Op || Op->getOpcode() != llvm::Instruction::And)
        return false;
      const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(
          Op->getOperand(1 - Use.getOperandNo()));
      if (!Mask || Mask->getValue().uge(Alignment.value()))
        return false;
    }
  return true;
}

// The page points outside the mapping. Check the offsets of the actual
// accesses, including masked array indices, before separating the data
// section from the dynamic loader's GOT words.
bool pageUsesFit(llvm::LoadInst &Load, const llvm::DataLayout &Layout,
                 va_t Base, uint64_t Size, int64_t Addend) {
  using Range = llvm::ConstantRange;
  const unsigned Bits = Layout.getPointerSizeInBits();
  const auto Alignment = llvm::commonAlignment(
      llvm::Align(limits::kMaxEmbeddedDataAlignment), Base);
  llvm::SmallVector<std::pair<llvm::Value *, Range>, 8> Work;
  Work.emplace_back(&Load, Range(llvm::APInt(Bits, Addend)));
  llvm::SmallPtrSet<llvm::Value *, 8> Seen;
  while (!Work.empty()) {
    auto [From, Offsets] = Work.pop_back_val();
    if (!Seen.insert(From).second)
      return false;
    for (const auto &Use : From->uses()) {
      auto *User = Use.getUser();
      const auto Last = Offsets.getUnsignedMax().getZExtValue();
      if (Last < Size && (accessFits(Use, Layout, Size - Last) ||
                          llvm::isa<llvm::ReturnInst>(User)))
        continue;
      if (auto *Cast = llvm::dyn_cast<llvm::SExtInst>(User);
          Cast && Last < Size && Bits == 32 &&
          Cast->getType()->isIntegerTy(64) &&
          llvm::all_of(Cast->users(), llvm::IsaPred<llvm::ReturnInst>))
        continue;
      if (auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(User);
          Cast && Cast->getAddressSpace() == 0) {
        Work.emplace_back(Cast, Offsets);
        continue;
      }
      if (llvm::isa<llvm::SelectInst>(User) && Use.getOperandNo() != 0) {
        Work.emplace_back(User, Offsets);
        continue;
      }
      const auto *Op = llvm::dyn_cast<llvm::BinaryOperator>(User);
      if (!Op)
        return false;
      auto *Other = Op->getOperand(1 - Use.getOperandNo());
      if (Op->getOpcode() == llvm::Instruction::And) {
        const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(Other);
        if (!Mask || Mask->getValue().uge(Alignment.value()))
          return false;
        continue;
      }
      if (Op->getOpcode() != llvm::Instruction::Add)
        return false;
      // Preserve the constant displacement separately: the carry from
      // Index + Lo can obscure a tight upper bound on the scaled index.
      Range Next = Offsets;
      if (auto *Add = llvm::dyn_cast<llvm::BinaryOperator>(Other);
          Add && Add->getOpcode() == llvm::Instruction::Add)
        if (auto *Lo = llvm::dyn_cast<llvm::ConstantInt>(Add->getOperand(1))) {
          Next = Next.add(Range(Lo->getValue()));
          Other = Add->getOperand(0);
        }
      const auto Index = Range::fromKnownBits(
          llvm::computeKnownBits(Other, Layout), /*IsSigned=*/false);
      Work.emplace_back(User, Next.add(Index));
    }
  }
  return true;
}

// A local page can reach multiple named objects. Keep their relative
// offsets in one definition. An interior object already named elsewhere
// would acquire two storage identities.
bool groupPageData(llvm::Module &Module, const BinaryImage &Image, va_t Base,
                   va_t End, ObjectDefinitions &Objects,
                   const std::set<va_t> &Bound) {
  const auto *Sec = Image.getSectionFor(Base);
  if (!Sec || Sec->VA != Base || !Sec->Size || Sec->Size > End - Base ||
      Image.hasBytePatchIn(Base, Sec->Size))
    return false;
  auto &Data = Objects[Base];
  for (auto It = Objects.find(Base);
       It != Objects.end() && It->first - Base < Sec->Size; ++It) {
    auto &[Addr, Object] = *It;
    const auto Delta = Addr - Base;
    if (Object.GOT || Object.Size > Sec->Size - Delta || Bound.count(Addr) ||
        Module.getNamedValue(makeNdDataSymbol(Addr)))
      return false;
    if (!Delta)
      continue;
    for (auto Use : Object.Uses) {
      Use.Offset += Delta;
      Data.Uses.push_back(Use);
    }
  }
  Objects.erase(Objects.upper_bound(Base),
                Objects.lower_bound(Base + Sec->Size));
  Data.Size = Sec->Size;
  Data.Required = true;
  for (auto &[Addr, Object] : Objects)
    if (Object.Pointee && *Object.Pointee >= Base &&
        *Object.Pointee - Base < Sec->Size) {
      Object.Addend += static_cast<int64_t>(*Object.Pointee - Base);
      Object.Pointee = Base;
    }
  return true;
}

// Unlike a symbol lookup, each local entry has one image-relative
// initializer. Keep the word itself and every load from it in the C unit.
bool localGOTInitializer(const BinaryImage &Image, const MIPSLocalGOT &Local,
                         va_t Slot, ObjectDefinition &Word,
                         ObjectDefinitions &Objects,
                         const llvm::DataLayout &Layout,
                         const RelocationProvenanceIndex &Relocations) {
  const unsigned Width = Image.getPointerSize();
  if (Image.hasBytePatchIn(Slot, Width) ||
      Image.readOnlyAfterRelocations(Slot, Width))
    return false;
  uint64_t Size = 0;
  if (Word.Page) {
    Word.Pointee = Word.Page->Base;
    Word.Addend = Word.Page->Addend;
    Size = Word.Page->Size;
  } else if (!Image.CodePtrRelocSlots.contains(Slot)) {
    const auto Initial = Local.initialDataAddress(Image, Slot, &Relocations);
    if (!Initial)
      return false;
    const auto Target = Objects.find(*Initial);
    if (Target == Objects.end() || Target->second.GOT ||
        Image.hasBytePatchIn(*Initial, Target->second.Size))
      return false;
    Word.Pointee = *Initial;
    Target->second.Required = true;
    Size = Target->second.Size;
  }
  for (auto [Use, Offset, Displacement] : Word.Uses) {
    auto *Load = llvm::dyn_cast<llvm::LoadInst>(Use->getUser());
    if (Offset || Displacement || !Load ||
        Load->getType() != Layout.getIntPtrType(Load->getContext()))
      return false;
    if (Word.Page) {
      if (!pageUsesFit(*Load, Layout, *Word.Pointee, Size, Word.Addend))
        return false;
    } else if (Word.Pointee &&
               !localAddressUsesFit(*Load, Layout, *Word.Pointee, Size))
      return false;
  }
  return true;
}

void separateObjects(llvm::GlobalVariable &Storage, va_t Base,
                     const BinaryImage &Image,
                     const RelocationProvenanceIndex &Relocations,
                     const std::map<va_t, llvm::Function *> &Entries,
                     const std::set<va_t> &Bound) {
  auto &Module = *Storage.getParent();
  const auto &Layout = Module.getDataLayout();
  const auto Bytes = Layout.getTypeAllocSize(Storage.getValueType());
  const auto *Seg = Image.getSegmentFor(Base);
  if (Bytes.isScalable() || !Seg || Seg->VA != Base || !Seg->isWritable() ||
      Seg->isExecutable() || Bytes.getFixedValue() > Seg->Size ||
      Bytes.getFixedValue() > InvalidVA - Base)
    return;
  const va_t End = Base + Bytes.getFixedValue();
  if (!llvm::any_of(Image.RuntimeCallablePointerSlots, [&](const auto &Slot) {
        return Slot.Kind == RuntimeCallablePointerSlotKind::ELFLazyResolver &&
               Slot.SlotVA >= Base && Slot.SlotVA < End &&
               Image.getPointerSize() <= End - Slot.SlotVA;
      }))
    return;
  ObjectDefinitions Objects;
  for (const auto &Extent : Image.ExactDataObjects) {
    if (Extent.Evidence != ExactDataObjectEvidence::ELFObjectSymbol ||
        !Extent.Size || Extent.Base < Base || Extent.Base >= End)
      continue;
    ObjectDefinition &Object = Objects[Extent.Base];
    if (Extent.Size > End - Extent.Base ||
        (Object.Size && Object.Size != Extent.Size))
      return;
    Object.Size = Extent.Size;
  }
  const auto Local = mipsLocalGOT(Image);
  if (Local && Local->Begin >= Base && Local->End <= End) {
    const unsigned Width = Image.getPointerSize();
    for (const auto *Slots :
         {&Image.CodePtrRelocSlots, &Image.DataPtrRelocSlots})
      for (auto It = Slots->lower_bound(Local->Begin);
           It != Slots->end() && *It < Local->End; ++It) {
        if (*It % Width || Width > Local->End - *It)
          return;
        auto [Word, Added] = Objects.try_emplace(*It);
        if (!Added)
          return;
        Word->second.Size = Width;
        Word->second.GOT = true;
      }
    for (va_t Slot : Image.MIPS->UnmappedGOTPageSlots) {
      if (Slot < Local->Begin || Slot >= Local->End)
        continue;
      const auto Page = mipsGOTPageBinding(Image, Slot);
      if (!Page || Page->Base != Base || Page->Size > End - Base)
        continue;
      auto [Word, Added] = Objects.try_emplace(Slot);
      if (!Added)
        return;
      Word->second.Size = Width;
      Word->second.GOT = true;
      Word->second.Page = Page;
    }
  }
  va_t PreviousEnd = Base;
  for (const auto &[Addr, Object] : Objects) {
    if (Addr < PreviousEnd)
      return;
    PreviousEnd = Addr + Object.Size;
  }

  Storage.removeDeadConstantUsers();
  StorageAddresses Addresses(Storage, /*FollowIntToPtr=*/true);
  if (!collectObjectUses(Storage, Base, Bytes.getFixedValue(), Addresses,
                         Objects))
    return;
  if (Local)
    for (auto &[Addr, Object] : Objects)
      if (Object.GOT && !Object.Uses.empty() &&
          !localGOTInitializer(Image, *Local, Addr, Object, Objects, Layout,
                               Relocations))
        return;
  // Check each direct GOT target against its own symbol first. Only then
  // move the symbols and their inbound links into the page's storage.
  if (llvm::any_of(Objects,
                   [](const auto &Entry) {
                     return Entry.second.Page && !Entry.second.Uses.empty();
                   }) &&
      !groupPageData(Module, Image, Base, End, Objects, Bound))
    return;
  for (auto &[Addr, Object] : Objects) {
    if (Object.Uses.empty() && !Object.Required)
      continue;
    if (Module.getNamedValue(makeNdDataSymbol(Addr)))
      return;
    if (Object.Pointee)
      continue;
    Object.Initializer = objectInitializer(Module, Image, Addr, Object.Size,
                                           Relocations, Entries);
    if (!Object.Initializer)
      return;
  }
  auto &Ctx = Module.getContext();
  // Create all storage before taking any object's address. The GOT may
  // precede or follow the object it names.
  for (auto &[Addr, Object] : Objects) {
    if (!Object.Initializer && !Object.Pointee)
      continue;
    auto *Type = Object.Initializer ? Object.Initializer->getType()
                                    : Layout.getIntPtrType(Ctx);
    Object.Global = new llvm::GlobalVariable(
        Module, Type, /*isConstant=*/false,
        Bound.count(Addr) ? llvm::GlobalValue::ExternalLinkage
                          : llvm::GlobalValue::InternalLinkage,
        Object.Initializer, makeNdDataSymbol(Addr));
    Object.Global->setAlignment(llvm::commonAlignment(
        llvm::Align(limits::kMaxEmbeddedDataAlignment), Addr));
  }
  for (auto &[Addr, Object] : Objects) {
    auto *Global = Object.Global;
    if (!Global)
      continue;
    if (Object.Pointee) {
      auto *Word = Layout.getIntPtrType(Ctx);
      auto *Address = llvm::ConstantExpr::getPtrToInt(
          Objects.at(*Object.Pointee).Global, Word);
      if (Object.Addend)
        Address = llvm::ConstantExpr::getAdd(
            Address, llvm::ConstantInt::getSigned(Word, Object.Addend));
      Global->setInitializer(Address);
    }
    for (auto [Use, Offset, Displacement] : Object.Uses) {
      llvm::Constant *Named = llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(Ctx), Global,
          llvm::ConstantInt::get(Layout.getIntPtrType(Ctx), Offset));
      if (Use->get()->getType()->isIntegerTy())
        Named = llvm::ConstantExpr::getPtrToInt(Named, Use->get()->getType());
      Use->set(Named);
      if (Displacement)
        for (llvm::User *Step : Use->getUser()->users()) {
          auto *Index = llvm::cast<llvm::ConstantInt>(Step->getOperand(1));
          Step->setOperand(
              1, llvm::ConstantInt::get(Index->getType(),
                                        Index->getZExtValue() - Displacement));
        }
    }
  }
  llvm::SmallVector<llvm::WeakTrackingVH> Replaced;
  for (llvm::Value *Value : Addresses.Order)
    if (auto *Instruction = llvm::dyn_cast<llvm::Instruction>(Value))
      Replaced.push_back(Instruction);
  llvm::RecursivelyDeleteTriviallyDeadInstructionsPermissive(Replaced);
  Storage.removeDeadConstantUsers();
}

} // namespace

void nameLinkedImageObjects(llvm::Module &Module, const BinaryImage &Image,
                            const CEmitterOptions &Opts) {
  std::vector<std::pair<llvm::GlobalVariable *, va_t>> Storages;
  for (llvm::GlobalVariable &Global : Module.globals())
    if (llvm_original_image::isMarked(Global))
      if (const auto Base = parseNdDataSymbol(Global.getName()))
        Storages.emplace_back(&Global, *Base);
  if (Storages.empty())
    return;
  std::optional<LinkedObjectMap> Own;
  const LinkedObjectMap &Objects = linkedObjects(Image, Opts, Own);
  if (Objects.empty())
    return;
  LinkedObjectNamer Namer(Module, Image, Objects);
  for (auto &[Storage, Base] : Storages)
    Namer.name(*Storage, Base);
}

void defineELFImageObjects(llvm::Module &Module, const BinaryImage &Image) {
  if (!Image.isELF() || Image.IsRelocatable || !relocatesItsAddresses(Image) ||
      Image.ExactDataObjects.empty() ||
      Image.RuntimeCallablePointerSlots.empty() ||
      (!Image.is32Bit() && !Image.is64Bit()) ||
      Module.getDataLayout().getPointerSize() != Image.getPointerSize() ||
      Module.getDataLayout().getIndexSize(0) != Image.getPointerSize() ||
      Module.getDataLayout().isLittleEndian() != archLittleEndian(Image.Arch))
    return;
  // A second mirror or a separate view into the same segment can still
  // name a byte we would move. Do not split either view in that case.
  std::map<va_t, llvm::GlobalVariable *> Storages;
  for (auto &Global : Module.globals()) {
    auto Base = parseNdCodePtrSymbol(Global.getName());
    const bool Mirror = Base.has_value();
    if (!Base)
      Base = parseNdDataSymbol(Global.getName());
    if (!Base)
      continue;
    const auto *Seg = Image.getSegmentFor(*Base);
    if (!Seg || !Seg->isWritable())
      continue;
    auto [It, Inserted] = Storages.try_emplace(Seg->VA, nullptr);
    if (Inserted && Mirror && *Base == Seg->VA && Global.isDeclaration() &&
        Global.hasExternalLinkage() && !Global.isThreadLocal() &&
        !Global.getAddressSpace() && !Global.isConstant() &&
        Global.getValueType()->isSized() &&
        !llvm_original_image::isMarked(Global))
      It->second = &Global;
    else
      It->second = nullptr;
  }
  if (Storages.empty())
    return;

  std::map<va_t, llvm::Function *> Entries;
  for (auto &Function : Module)
    if (!Function.isDeclaration()) {
      if (auto Entry = rewrite_source::getOriginalVA(Function)) {
        if (*Entry && !Entries.emplace(**Entry, &Function).second)
          Entries[**Entry] = nullptr;
      } else {
        llvm::consumeError(Entry.takeError());
      }
    }
  std::set<va_t> Bound;
  for (const auto &[Slot, Binding] : collectDataSymbolBindings(Image))
    if (Binding.Definition && !Binding.Addend)
      Bound.insert(*Binding.Definition);
  const RelocationProvenanceIndex Relocations(Image);
  for (auto [Base, Storage] : Storages)
    if (Storage)
      separateObjects(*Storage, Base, Image, Relocations, Entries, Bound);
}

} // namespace neverd::llvmc
