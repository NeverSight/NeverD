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
/// single-function unit names these objects by symbol too.
//===----------------------------------------------------------------------===//
#include "LLVMCLinkedObjects.h"

#include "neverd/Common.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Transforms/Utils/Local.h"

#include <map>
#include <optional>
#include <string>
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

class LinkedObjectNamer {
public:
  LinkedObjectNamer(llvm::Module &Module, const BinaryImage &Image,
                    std::map<va_t, LinkedDataObject> Objects)
      : Module(Module), Image(Image), Layout(Module.getDataLayout()),
        Objects(std::move(Objects)) {}

  void name(llvm::GlobalVariable &Storage, va_t Base) {
    const unsigned Bits = Layout.getPointerSizeInBits();
    std::map<llvm::Value *, Link> Links;
    std::vector<llvm::Value *> Order;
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
    std::vector<llvm::Instruction *> Replaced;
    for (llvm::Value *Value : Order) {
      const llvm::APInt &Offset = Links.at(Value).Offset;
      if (Offset.isNegative())
        continue;
      const uint64_t Address = Base + Offset.getZExtValue();
      auto Object = Objects.upper_bound(Address);
      if (Object == Objects.begin())
        continue;
      --Object;
      if (Address - Object->first >= Object->second.Bytes)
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
  const std::map<va_t, LinkedDataObject> Objects;
};

} // namespace

void nameLinkedImageObjects(llvm::Module &Module, const BinaryImage &Image) {
  std::vector<std::pair<llvm::GlobalVariable *, va_t>> Storages;
  for (llvm::GlobalVariable &Global : Module.globals())
    if (llvm_original_image::isMarked(Global))
      if (const auto Base = parseNdDataSymbol(Global.getName()))
        Storages.emplace_back(&Global, *Base);
  if (Storages.empty())
    return;
  auto Objects = collectLinkedDataObjects(Image);
  // An object a C library header declares is the header's, as `stdout` the
  // loader copied.
  std::erase_if(Objects, [&](const auto &Entry) {
    return libc::headerOfDataObject(
               cNameOfSymbol(Entry.second.Name, Image.Format, Image.Arch)) !=
           nullptr;
  });
  if (Objects.empty())
    return;
  LinkedObjectNamer Namer(Module, Image, std::move(Objects));
  for (auto &[Storage, Base] : Storages)
    Namer.name(*Storage, Base);
}

} // namespace neverd::llvmc
