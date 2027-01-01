//===- LLVMCExprWriter.cpp - LLVM IR value/expression rendering -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Value and expression rendering for the LLVM IR C emitter: converts LLVM
/// Values, Constants, and inline-able instructions to C source strings.
///
//===----------------------------------------------------------------------===//

#include "../CDeferredValue.h"
#include "../CDisplayFieldPath.h"
#include "../CDisplayFrameRecord.h"
#include "../CFloatConstant.h"
#include "../CMemberCall.h"
#include "../COFFSEHTransfer.h"
#include "../OriginalImageSlotNotes.h"
#include "../ReadOnlyImageScalar.h"
#include "../UnalignedMemory.h"
#include "../render/X86/Win64CallStackInput.h"
#include "LLVMCAtomicOrdering.h"
#include "LLVMCFrameLayout.h"
#include "LLVMCStorage.h"
#include "LLVMCVariableEdits.h"
#include "LLVMCWriter.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/DataAccessWidths.h"
#include "neverd/Limits.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/MsvcCallee.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/support/IntegerLiterals.h"

#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Argument.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace neverd {

namespace {
/// The image address of function \p Base, if it is one.
std::optional<va_t> functionAddress(const llvm::Value *Base) {
  const auto *Fn = llvm::dyn_cast<llvm::Function>(Base->stripPointerCasts());
  if (!Fn)
    return std::nullopt;
  auto VA = rewrite_source::getOriginalVA(*Fn);
  if (!VA) {
    llvm::consumeError(VA.takeError());
    return std::nullopt;
  }
  if (!*VA)
    return std::nullopt;
  return static_cast<va_t>(**VA);
}

std::string integerConstantText(const llvm::APInt &Bits) {
  if (Bits.getBitWidth() == 1)
    return Bits.isZero() ? "0" : "1";
  // Unary minus is applied after C chooses the magnitude's type. A
  // decimal 2147483648 widens even an unsigned i32 addition, losing
  // the wrap that a following carry comparison observes.
  if (Bits.getBitWidth() == 32 && Bits.isMinSignedValue())
    return "(-2147483647 - 1)";
  // The positive magnitude of INT64_MIN is not a signed decimal C literal.
  if (Bits.getBitWidth() == 64 && Bits.isMinSignedValue())
    return "(-9223372036854775807LL - 1)";
  if (Bits.isNegative())
    return std::to_string(Bits.getSExtValue());
  // A number reads in its natural base, as HighC writes it, where the
  // hexadecimal literal has the decimal one's type without a suffix: the
  // literal parsers here read no suffix.
  IntegerLiteral Literal;
  Literal.Value = Bits.getZExtValue();
  Literal.Text = std::to_string(Literal.Value);
  if (naturalLiteralRadix(Literal.Value) == LiteralRadix::Hex)
    if (auto Hex =
            spellIntegerLiteral(Literal, LiteralRadix::Hex, LiteralSyntax::C);
        Hex && Hex->find_first_of("uUlL") == std::string::npos)
      return *Hex;
  return Literal.Text;
}

// Fold only literal integer DAGs. Do not borrow display-time load values or
// pointer provenance: LLVM owns bit widths, overflow flags, and poison here.
const llvm::ConstantInt *foldLiteralInteger(const llvm::Value *V,
                                            const llvm::DataLayout &DL,
                                            unsigned &Budget) {
  if (Budget == 0)
    return nullptr;
  --Budget;
  if (const auto *C = llvm::dyn_cast<llvm::ConstantInt>(V))
    return C->getBitWidth() <= 64 ? C : nullptr;
  const auto *I = llvm::dyn_cast<llvm::Instruction>(V);
  if (!I || !I->getType()->isIntegerTy() ||
      I->getType()->getIntegerBitWidth() > 64 ||
      I->hasPoisonGeneratingFlags() ||
      (!I->isBinaryOp() &&
       !llvm::isa<llvm::ICmpInst, llvm::CastInst, llvm::SelectInst>(I)))
    return nullptr;
  llvm::SmallVector<llvm::Constant *, 3> Operands;
  for (const llvm::Value *Operand : I->operands()) {
    if (!Operand->getType()->isIntegerTy())
      return nullptr;
    const auto *C = foldLiteralInteger(Operand, DL, Budget);
    if (!C)
      return nullptr;
    Operands.push_back(const_cast<llvm::ConstantInt *>(C));
  }
  return llvm::dyn_cast_or_null<llvm::ConstantInt>(
      llvm::ConstantFoldInstOperands(I, Operands, DL, nullptr,
                                     /*AllowNonDeterministic=*/false));
}

void checkConstantFoldBudget(const llvm::Constant *Root) {
  // LLVM's layout-aware constant folder recursively visits expressions and
  // vectors. Bound that input before entering it, independently of the scalar
  // instruction planner and display-time immediate-fold budget.
  constexpr unsigned MaxWork = ::neverd::limits::backend::
                         kLLVMCExprWriterCheckConstantFoldBudgetMaxWork,
                     MaxDepth = ::neverd::limits::backend::
                         kLLVMCExprWriterCheckConstantFoldBudgetMaxDepth;
  llvm::SmallVector<std::pair<const llvm::Constant *, unsigned>, 16> Pending;
  Pending.emplace_back(Root, 0);
  unsigned Work = 0;
  while (!Pending.empty()) {
    const auto [C, Depth] = Pending.pop_back_val();
    if (++Work > MaxWork || Depth > MaxDepth)
      throw std::runtime_error("LLVM C constant-fold budget exceeded");
    if (!llvm::isa<llvm::ConstantExpr, llvm::ConstantVector>(C))
      continue;
    if (C->getNumOperands() > MaxWork - Work - Pending.size())
      throw std::runtime_error("LLVM C constant-fold budget exceeded");
    for (const auto &Operand : C->operands())
      Pending.emplace_back(llvm::cast<llvm::Constant>(Operand.get()),
                           Depth + 1);
  }
}

bool looksUnsignedCExpr(const std::string &S) {
  return S.starts_with("(unsigned)") || S.starts_with("(uint") ||
         S.starts_with("((unsigned)") || S.starts_with("((uint");
}

bool integerComparisonNeedsNormalization(const llvm::Type *Type) {
  return Type->isIntegerTy() && !Type->isIntegerTy(32) &&
         !Type->isIntegerTy(64) && !Type->isIntegerTy(128);
}

/// Whether \p S has, outside its parentheses and literals, a quotient, a
/// remainder or a right shift: what these give depends on the signs of their
/// operands.
bool dependsOnOperandSigns(const std::string &S) {
  unsigned Depth = 0;
  char Quote = 0;
  for (size_t I = 0; I < S.size(); ++I) {
    const char C = S[I];
    if (Quote) {
      if (C == '\\')
        ++I;
      else if (C == Quote)
        Quote = 0;
    } else if (C == '"' || C == '\'') {
      Quote = C;
    } else if (C == '(' || C == '[') {
      ++Depth;
    } else if (C == ')' || C == ']') {
      Depth -= Depth != 0;
    } else if (Depth == 0 &&
               (C == '/' || C == '%' ||
                (C == '>' && I + 1 < S.size() && S[I + 1] == '>'))) {
      return true;
    }
  }
  return false;
}

/// \p S as an unsigned int. The cast binds the first operand alone, which
/// gives a sum, a difference or a product the same bits and nothing else.
std::string unsignedCmpOperand(const std::string &S) {
  if (looksUnsignedCExpr(S))
    return S;
  return dependsOnOperandSigns(S) ? "(unsigned)(" + S + ")" : "(unsigned)" + S;
}

unsigned signedIntegerCarrierWidth(unsigned Width) {
  if (Width > limits::kMaxCSourceIntegerBytes * 8)
    throw std::runtime_error(
        "LLVMC signed operand exceeds " +
        std::to_string(limits::kMaxCSourceIntegerBytes * 8) + "-bit carrier");
  return Width <= 8     ? 8
         : Width <= 16  ? 16
         : Width <= 32  ? 32
         : Width <= 64  ? 64
         : Width <= 128 ? 128
                        : Width;
}

std::string signedIntegerCarrier(const llvm::Type *Type) {
  const unsigned Width = signedIntegerCarrierWidth(Type->getIntegerBitWidth());
  if (Width > 128)
    return "_BitInt(" + std::to_string(Width) + ")";
  return Width == 128 ? "__int128_t" : "int" + std::to_string(Width) + "_t";
}

std::string signedIntegerOperand(const llvm::Type *Type,
                                 const std::string &Text) {
  const unsigned Width = Type->getIntegerBitWidth();
  const unsigned Carrier = signedIntegerCarrierWidth(Width);
  const std::string Signed = signedIntegerCarrier(Type);
  if (Width == Carrier)
    return "(" + Signed + ")(" + Text + ")";
  const std::string Unsigned =
      Carrier == 128 ? "__uint128_t" : "uint" + std::to_string(Carrier) + "_t";
  const std::string Shift = std::to_string(Carrier - Width);
  return "((" + Signed + ")((" + Unsigned + ")(" + Text + ") << " + Shift +
         ") >> " + Shift + ")";
}

std::string signedIntegerOperand(const llvm::Value *Value,
                                 const std::string &Text) {
  return signedIntegerOperand(Value->getType(), Text);
}

/// Drop one parenthesis pair that wraps a whole compare operand only when
/// doing so cannot expose an operator with lower or equal precedence. The
/// rendered operand may forward a stored value through a load, so inspecting
/// only the LLVM operand's opcode cannot establish its C precedence.
std::string peelOperandWrap(std::string S) {
  if (S.size() < 2 || S.front() != '(' || S.back() != ')')
    return S;
  int Depth = 0;
  for (size_t I = 0; I < S.size(); ++I) {
    if (S[I] == '(')
      ++Depth;
    else if (S[I] == ')') {
      --Depth;
      if (Depth == 0 && I + 1 != S.size())
        return S;
    }
  }
  if (Depth != 0)
    return S;
  const std::string Inner = S.substr(1, S.size() - 2);
  if (Inner.find_first_of("&|^?:=<>!,") != std::string::npos)
    return S;
  return Inner;
}

/// The name \p V had before scalar replacement put that of the allocation it
/// reads, and the place there, in front of it.
llvm::StringRef nameBeforeSplit(const llvm::Value &V) {
  llvm::StringRef Name = V.getName();
  const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&V);
  const auto *Slot =
      Load ? llvm::dyn_cast<llvm::AllocaInst>(
                 llvm::getUnderlyingObject(Load->getPointerOperand()))
           : nullptr;
  llvm::StringRef Object = Slot ? Slot->getName() : llvm::StringRef();
  while (!Object.empty()) {
    llvm::StringRef Rest = Name;
    if (Rest.consume_front(Object) && Rest.consume_front(".")) {
      const size_t Digits = Rest.find_first_not_of("0123456789");
      if (Digits && Digits != llvm::StringRef::npos && Rest[Digits] == '.' &&
          Digits + 1 < Rest.size()) {
        Name = Rest.drop_front(Digits + 1);
        continue;
      }
    }
    // It was split off another before.
    Object = Object.substr(0, Object.rfind(".sroa.") == llvm::StringRef::npos
                                  ? 0
                                  : Object.rfind(".sroa."));
  }
  return Name;
}

const llvm::Value *losslessIntegerView(const llvm::CastInst *Cast,
                                       bool NormalizedBoolean) {
  // A predicate already spelled as C zero or one can lose its extension.
  // An arbitrary i1 operation still needs its source-width normalization.
  // Other width changes remain visible unless an extension/truncation cancels.
  if (NormalizedBoolean && llvm::isa<llvm::ZExtInst>(Cast) &&
      Cast->getSrcTy()->isIntegerTy(1))
    return Cast->getOperand(0);
  if (llvm::isa<llvm::TruncInst>(Cast)) {
    const auto *Extension = llvm::dyn_cast<llvm::CastInst>(Cast->getOperand(0));
    if (Extension && llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Extension) &&
        Extension->getSrcTy() == Cast->getDestTy())
      return Extension->getOperand(0);
  }
  return nullptr;
}

bool orCanPeelAsAdd(const llvm::Value *Base, const llvm::ConstantInt *Bits) {
  if (Bits->isZero())
    return true;
  const auto *And = llvm::dyn_cast<llvm::BinaryOperator>(Base);
  if (!And || And->getOpcode() != llvm::Instruction::And)
    return false;
  const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(And->getOperand(0));
  if (!Mask)
    Mask = llvm::dyn_cast<llvm::ConstantInt>(And->getOperand(1));
  // When the AND clears every OR bit, OR and ADD have the same value.
  // The mask itself is printed in C, so this proof does not depend on an
  // LLVM alloca alignment that the generated C declaration may not retain.
  return Mask && (Mask->getValue() & Bits->getValue()).isZero();
}
} // namespace

bool LLVMCWriter::isNormalizedBoolean(const llvm::Value *V) const {
  // This is a proof about the emitted C expression, not its LLVM i1 type:
  // an inlined i1 add can promote to int and produce two before truncation.
  llvm::SmallVector<const llvm::Value *, 8> Pending{V};
  unsigned Budget = ::neverd::limits::backend::
      kLLVMCExprWriterLLVMCWriterIsNormalizedBooleanBudget;
  while (!Pending.empty()) {
    const auto *Current = Pending.pop_back_val();
    if (!Current || !Current->getType()->isIntegerTy() || Budget == 0)
      return false;
    --Budget;
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Current)) {
      if (!CI->isZero() && !CI->isOne())
        return false;
      continue;
    }
    if (llvm::isa<llvm::CmpInst>(Current))
      continue;
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Current)) {
      if (llvm::isa<llvm::ZExtInst, llvm::TruncInst>(Cast) ||
          (llvm::isa<llvm::SExtInst>(Cast) &&
           !Cast->getSrcTy()->isIntegerTy(1))) {
        Pending.push_back(Cast->getOperand(0));
        continue;
      }
    }
    if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(Current)) {
      if (BO->getOpcode() == llvm::Instruction::And ||
          BO->getOpcode() == llvm::Instruction::Or ||
          BO->getOpcode() == llvm::Instruction::Xor) {
        Pending.push_back(BO->getOperand(0));
        Pending.push_back(BO->getOperand(1));
        continue;
      }
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Current)) {
      if (!LI->isSimple())
        return false;
      if (const auto *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != Current) {
        Pending.push_back(Stored);
        continue;
      }
    }
    return false;
  }
  return true;
}

const llvm::Value *LLVMCWriter::peelIntegerView(const llvm::Value *V) const {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (const llvm::Value *Inner = losslessIntegerView(
              Cast, isNormalizedBoolean(Cast->getOperand(0)))) {
        V = Inner;
        continue;
      }
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V) {
        V = Stored;
        continue;
      }
    }
    break;
  }
  return V;
}

std::string LLVMCWriter::resolveNdDataName(llvm::StringRef Name) const {
  const std::optional<va_t> Addr = parseNdDataSymbol(Name);
  if (!Addr)
    return {};
  return namedImageObject(*Addr);
}

bool LLVMCWriter::isImageDataAddress(va_t Addr) const {
  // The image's own headers are `__ImageBase`, never a copied object.
  if (!Img || Addr == 0 || Addr == InvalidVA || Img->imageBaseOffset(Addr))
    return false;
  const Segment *Seg = Img->getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable())
    return false;
  // Section-level data provenance wins over a coarse executable mapping,
  // just as it does for HighC and string recognition.
  if (Seg->isExecutable() && !Seg->isWritable() &&
      !Img->hasObjectDataProvenance(Addr) && !isCodeSectionData(Img, Addr))
    return false;
  // An import's slot or stub is no data object.  Asked last: a code address
  // asks whether a function starts there, which reads the symbols.
  return !Img->findImportAt(Addr);
}

std::optional<va_t>
LLVMCWriter::codeSectionAddress(const llvm::ConstantInt &CI) const {
  if (!Img || !CurMod ||
      CI.getBitWidth() != CurMod->getDataLayout().getPointerSizeInBits())
    return std::nullopt;
  const va_t Addr = CI.getZExtValue();
  const Segment *Seg = Img->getSegmentFor(Addr);
  if (!Seg || !Seg->isExecutable() || Seg->isWritable())
    return std::nullopt;
  return Addr;
}

std::optional<va_t>
LLVMCWriter::uniqueAllocaImageImmediate(const llvm::AllocaInst *Slot) const {
  if (!Img || !Slot)
    return std::nullopt;
  std::optional<va_t> Found;
  for (const llvm::User *U : Slot->users()) {
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
    if (!SI || SI->getPointerOperand()->stripPointerCasts() != Slot)
      continue;
    const llvm::Value *Stored = SI->getValueOperand()->stripPointerCasts();
    if (const auto *I2P = llvm::dyn_cast<llvm::IntToPtrInst>(Stored))
      Stored = I2P->getOperand(0);
    const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Stored);
    if (!CI || CI->getBitWidth() > 64)
      return std::nullopt;
    if (CI->isZero())
      continue;
    const auto Addr = static_cast<va_t>(CI->getZExtValue());
    if (!isImageDataAddress(Addr))
      return std::nullopt;
    if (Found && *Found != Addr)
      return std::nullopt;
    Found = Addr;
  }
  return Found;
}

std::optional<std::pair<std::string, std::string>>
LLVMCWriter::imageDataSymbolName(va_t Addr) const {
  // An undefined data symbol names another module's storage, never the
  // image's own at its extern address.
  if (!Img || Img->ObjectExternDataSymbols.count(Addr))
    return std::nullopt;
  const Symbol *Sym = Img->findSymbolAt(Addr);
  if (!Sym || Sym->IsFunc || Sym->Name.empty() ||
      llvm::StringRef(Sym->Name).find(kAutoFuncPrefix) == 0)
    return std::nullopt;
  // A mangled name keeps the underscores its scheme starts with
  // (`_ZTV8QDomNode` is `QDomNode_vtable`).
  const llvm::StringRef CName =
      cNameOfSymbol(Sym->Name, Opts.Format, Opts.TheArch);
  return std::pair{symbolScheme(CName) != SymbolScheme::None
                       ? CName.str()
                       : stripLeadingUnderscores(Sym->Name).str(),
                   CName.str()};
}

std::pair<std::string, std::string>
LLVMCWriter::imageObjectSymbol(va_t Addr) const {
  if (const std::string *User = Opts.userName(Addr); User && !User->empty())
    return {*User, *User};
  if (Dbg)
    if (auto Data = Dbg->resolveDataObject(Addr);
        Data && !Data->Name.empty() && !isStringLiteralName(Data->Name))
      return {Data->Name, Data->Name};
  return imageDataSymbolName(Addr).value_or(
      std::pair<std::string, std::string>());
}

std::optional<std::string> LLVMCWriter::imageTextAddress(va_t Address) const {
  if (!Img || !CurMod || OnlyFunction || Img->IsRelocatable ||
      !synthesizedImageObject(Address))
    return std::nullopt;
  const auto *Seg = Img->getSegmentFor(Address);
  if (!Seg || !Seg->isReadable() || Seg->isWritable() || Seg->isExecutable())
    return std::nullopt;
  const auto *Sec = Img->getSectionFor(Address);
  if (Sec && (!Sec->isReadable() || Sec->isWritable() || Sec->isExecutable()))
    return std::nullopt;
  const va_t Base = Sec ? Sec->VA : Seg->VA;
  const uint64_t Size = Sec ? Sec->Size : Seg->Size;
  if (!Size || Size > limits::kMaxEmbeddedDataLen ||
      Base % limits::kMaxEmbeddedDataAlignment || Size > InvalidVA - Base ||
      Address < Base || Address - Base >= Size)
    return std::nullopt;
  auto [It, New] = ImageTextArrays.try_emplace(Base);
  auto &Array = It->second;
  if (New) {
    // Do not give a memory access, an existing image global or a runtime
    // fixup a second identity. An empty cache entry records a failed proof.
    const auto *Bytes = Img->readVA(Base, Size);
    const auto Use = ImageDataUses.lower_bound(Base);
    const auto Width = Img->getPointerSize();
    const auto First = Width && Base >= Width ? Base - (Width - 1) : 0;
    if (!Bytes || !Width || !Img->readOnlyAfterRelocations(Base, Size) ||
        Img->hasBytePatchIn(Base, Size) || Img->imageBaseOffset(Base) ||
        (Use != ImageDataUses.end() && Use->first < Base + Size) ||
        overlapsRuntimeCallablePointerSlot(*Img, Base, Size, Relocations) ||
        hasRelocationProvenanceIn(*Img, First, Base + Size, Relocations))
      return std::nullopt;
    for (const auto &Global : CurMod->globals()) {
      auto VA = parseNdDataSymbol(Global.getName());
      if (!VA)
        VA = parseNdCodePtrSymbol(Global.getName());
      if (!VA || *VA >= Base + Size)
        continue;
      auto *Type = Global.getValueType();
      if (*VA >= Base || !Type->isSized())
        return std::nullopt;
      const auto Extent = CurMod->getDataLayout().getTypeAllocSize(Type);
      if (Extent.isScalable() || Extent.getFixedValue() > Base - *VA)
        return std::nullopt;
    }
    Array.Name = ImageIdentifierAllocator.allocate(
        "g_" + llvm::utohexstr(Base) + "_bytes", "g");
    Array.Bytes = llvm::ArrayRef<uint8_t>(Bytes, Size);
  }
  if (Array.Bytes.size() != Size)
    return std::nullopt;
  return "(void *)&" + Array.Name + "[" + std::to_string(Address - Base) + "]";
}

std::string LLVMCWriter::namedImageObject(va_t Addr) const {
  if (auto It = ImageObjectNames.find(Addr); It != ImageObjectNames.end())
    return It->second;
  std::string Raw;
  // The name the identifier is spelled from, which a comment beside its
  // declaration names where the identifier is not that name.
  std::string Spelling;
  // The original loaded image storage is the symbol its provider defines,
  // `unk_<base>` in both views, whatever object starts at its base.
  if (isOriginalImageStorageBase(Addr)) {
    std::string Name = ImageIdentifierAllocator.allocate(
        originalImageStorageSymbol(Addr), "g");
    ImageObjectNames[Addr] = Name;
    return Name;
  }
  std::tie(Raw, Spelling) = imageObjectSymbol(Addr);
  if (Raw.empty()) {
    // As the listing names it: a pointer slot, or the size of its accesses.
    const auto Use = ImageDataUses.find(Addr);
    const auto *Widths = Opts.dataAccessWidths();
    const bool PointerSlot =
        (Img && (Img->CodePtrRelocSlots.count(Addr) ||
                 Img->DataPtrRelocSlots.count(Addr))) ||
        (Use != ImageDataUses.end() && Use->second.CallSlot &&
         !(Widths && Widths->at(Addr).has_value()));
    std::optional<uint64_t> AccessBytes;
    if (Widths) {
      if (const auto Width = Widths->at(Addr); Width && *Width)
        AccessBytes = *Width;
    } else if (Use != ImageDataUses.end() &&
               Use->second.AccessBytes.size() == 1) {
      AccessBytes = *Use->second.AccessBytes.begin();
    }
    Raw = makeDataName(Addr, PointerSlot, AccessBytes);
    SynthesizedImageObjects.insert(Addr);
  }
  std::string Name = ImageIdentifierAllocator.allocate(Raw, "g");
  ImageObjectNames[Addr] = Name;
  if (!Spelling.empty())
    if (std::string Comment = symbolComment(Spelling, Name); !Comment.empty())
      ImageObjectSymbols[Name] = std::move(Comment);
  if (Opts.EmitComments)
    if (const auto Text = imageStringComment(Img, Addr)) {
      ImageObjectStrings[Addr] = *Text;
      auto &Comment = ImageObjectSymbols[Name];
      if (!Comment.empty())
        Comment += "; ";
      Comment += *Text;
    }
  return Name;
}

std::string LLVMCWriter::imagePointerComment(const llvm::Value *Pointer) const {
  if (!Opts.EmitComments || (Pointer->getType()->isPointerTy() &&
                             Pointer->getType()->getPointerAddressSpace() != 0))
    return {};
  const auto Addr = imageDataVA(Pointer);
  if (!Addr)
    return {};
  namedImageObject(*Addr);
  const auto It = ImageObjectStrings.find(*Addr);
  return It == ImageObjectStrings.end() ? std::string() : It->second;
}

std::string LLVMCWriter::imagePointerArgument(const llvm::Value *Pointer,
                                              std::string Text) const {
  // A literal already exposes its text. Integer carriers need the checked
  // source pointer contract from call rendering before reaching this helper.
  if (Text.find('"') == std::string::npos)
    if (const auto Comment = imagePointerComment(Pointer); !Comment.empty())
      Text += " /* " + Comment + " */";
  return Text;
}

std::string LLVMCWriter::imageObjectSymbolLine(llvm::StringRef Name) const {
  if (!Opts.EmitComments)
    return {};
  const auto It = ImageObjectSymbols.find(Name.str());
  return It == ImageObjectSymbols.end() ? std::string()
                                        : "/* " + It->second + " */\n";
}

std::optional<va_t> LLVMCWriter::imageDataVA(const llvm::Value *V) const {
  // Numeric addresses need an image; named carriers need a module global.
  // Without either root, recursive local-storage walks cannot find one.
  if (!V || (!Img && CurMod && CurMod->global_empty()))
    return std::nullopt;
  // An address in a thread's segment counts from the segment's base.
  if (V->getType()->isPointerTy() &&
      isLLVMX86SegmentedAddressSpace(V->getType()->getPointerAddressSpace()))
    return std::nullopt;
  V = V->stripPointerCasts();
  // A home may copy a load from another home that eventually copies this
  // same load back. No image address is established by that cycle.
  static thread_local llvm::SmallPtrSet<const llvm::Value *, 32> Active;
  // Cycle detection does not bound a long acyclic cast/home chain. This is
  // optional image provenance: exhaustion keeps the ordinary SSA projection.
  if (Active.size() >=
          ::neverd::limits::backend::
              kLLVMCExprWriterLLVMCWriterImageDataVAActiveSizeLimit ||
      !Active.insert(V).second)
    return std::nullopt;
  struct ActiveGuard {
    llvm::SmallPtrSet<const llvm::Value *, 32> &Values;
    const llvm::Value *Value;
    ~ActiveGuard() { Values.erase(Value); }
  } Guard{Active, V};
  if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(V)) {
    auto Base = imageDataVA(GEP->getPointerOperand());
    if (!Base)
      return std::nullopt;
    llvm::APInt Off(CurMod ? CurMod->getDataLayout().getIndexSizeInBits(
                                 GEP->getPointerAddressSpace())
                           : 64,
                    0);
    // A GEP adds in the target's index width. The high bit of an ELF32
    // displacement from image base zero is still part of its 32-bit VA.
    const auto AddOffset = [&](uint64_t Delta) -> va_t {
      const unsigned Bits = Off.getBitWidth();
      const uint64_t Mask = Bits >= 64 ? UINT64_MAX : (uint64_t{1} << Bits) - 1;
      return (*Base & ~Mask) | ((*Base + Delta) & Mask);
    };
    if (CurMod && GEP->accumulateConstantOffset(CurMod->getDataLayout(), Off) &&
        Off.isSignedIntN(64))
      return AddOffset(Off.getSExtValue());
    if (GEP->getNumOperands() == 2) {
      if (auto *CI = llvm::dyn_cast<llvm::ConstantInt>(GEP->getOperand(1)))
        return AddOffset(CI->getSExtValue());
      if (auto Imm = foldImmediate(GEP->getOperand(1))) {
        uint64_t Delta = 0;
        if (!llvm::StringRef(*Imm).getAsInteger(0, Delta))
          return AddOffset(Delta);
      }
    }
    return std::nullopt;
  }
  if (auto *CE = llvm::dyn_cast<llvm::ConstantExpr>(V)) {
    switch (CE->getOpcode()) {
    case llvm::Instruction::BitCast:
    case llvm::Instruction::AddrSpaceCast:
    case llvm::Instruction::IntToPtr:
    case llvm::Instruction::PtrToInt:
      return imageDataVA(CE->getOperand(0));
    case llvm::Instruction::Add:
    case llvm::Instruction::Sub: {
      // A symbol-relative integer address, as an i386 GOT-relative access
      // folds `&mirror + 268`: the image address plus or less its offset.
      const auto *Offset = llvm::dyn_cast<llvm::ConstantInt>(CE->getOperand(1));
      if (!Offset || Offset->getBitWidth() > 64)
        return std::nullopt;
      const auto Base = imageDataVA(CE->getOperand(0));
      if (!Base)
        return std::nullopt;
      const int64_t Delta = Offset->getSExtValue();
      const va_t Addr =
          CE->getOpcode() == llvm::Instruction::Add
              ? static_cast<va_t>(static_cast<int64_t>(*Base) + Delta)
              : static_cast<va_t>(static_cast<int64_t>(*Base) - Delta);
      // The integer is as wide as the image's addresses.  An anchor before a
      // section (i386 `table@GOTOFF - 1`) addresses no data.
      const unsigned Bits = CE->getType()->getIntegerBitWidth();
      const va_t Wrapped = Bits >= 64 ? Addr : Addr & ((va_t{1} << Bits) - 1);
      if (!isImageDataAddress(Wrapped))
        return std::nullopt;
      return Wrapped;
    }
    default:
      return std::nullopt;
    }
  }
  if (auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(V)) {
    if (auto Addr = parseNdDataSymbol(GV->getName()))
      return Addr;
    if (auto Addr = parseNdCodePtrSymbol(GV->getName()))
      return Addr;
  }
  if (const auto *I2P = llvm::dyn_cast<llvm::IntToPtrInst>(V))
    return imageDataVA(I2P->getOperand(0));
  if (const auto *P2I = llvm::dyn_cast<llvm::PtrToIntInst>(V))
    return imageDataVA(P2I->getOperand(0));
  if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V))
    return imageDataVA(Cast->getOperand(0));
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(LI->getPointerOperand())) {
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V)
        if (auto Addr = imageDataVA(Stored))
          return Addr;
      if (auto Addr = uniqueAllocaImageImmediate(Slot))
        return Addr;
    }
  }
  if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(V)) {
    if (CI->getBitWidth() > 64)
      return std::nullopt;
    const auto Addr = static_cast<va_t>(CI->getZExtValue());
    if (isImageDataAddress(Addr))
      return Addr;
  }
  if (V->getType()->isPointerTy()) {
    if (auto Imm = foldImmediate(V)) {
      uint64_t Addr = 0;
      if (!llvm::StringRef(*Imm).getAsInteger(0, Addr) &&
          isImageDataAddress(static_cast<va_t>(Addr)))
        return static_cast<va_t>(Addr);
    }
  }
  return std::nullopt;
}

std::optional<std::pair<const llvm::GlobalVariable *, uint64_t>>
LLVMCWriter::imageByteArrayBacking(const llvm::Value *V,
                                   uint64_t AccessSize) const {
  if (!CurMod || CurMod->global_empty() || AccessSize == 0)
    return std::nullopt;
  const auto Addr = imageDataVA(V);
  if (!Addr)
    return std::nullopt;
  for (const auto &GV : CurMod->globals()) {
    const auto Base = parseNdDataSymbol(GV.getName());
    const auto *Array = llvm::dyn_cast<llvm::ArrayType>(GV.getValueType());
    if (!Base || !Array || !Array->getElementType()->isIntegerTy(8) ||
        (!llvm_original_image::isMarked(GV) &&
         (!GV.hasInitializer() ||
          (!llvm::isa<llvm::ConstantAggregateZero>(GV.getInitializer()) &&
           !llvm::isa<llvm::ConstantDataArray>(GV.getInitializer())))) ||
        *Addr < *Base || AccessSize > Array->getNumElements())
      continue;
    const uint64_t Offset = *Addr - *Base;
    if (Offset > Array->getNumElements() - AccessSize)
      continue;
    return std::make_pair(&GV, Offset);
  }
  return std::nullopt;
}

std::optional<std::string>
LLVMCWriter::imageByteArrayPointer(const llvm::Value *V,
                                   uint64_t AccessSize) const {
  const auto Backing = imageByteArrayBacking(V, AccessSize);
  if (!Backing)
    return std::nullopt;
  const auto Base = parseNdDataSymbol(Backing->first->getName());
  return "(" + namedImageObject(*Base) + " + " +
         std::to_string(Backing->second) + ")";
}

std::string LLVMCWriter::originalImageStorageSymbol(va_t Base) {
  return "unk_" + llvm::utohexstr(Base);
}

bool LLVMCWriter::isOriginalImageStorageBase(va_t Addr) const {
  if (!CurMod)
    return false;
  // The module's storage, found once: a unit names many objects.
  if (StorageBasesModule != CurMod) {
    StorageBasesModule = CurMod;
    StorageBases.clear();
    for (const auto &Global : CurMod->globals())
      if (llvm_original_image::isMarked(Global))
        if (const auto Base = parseNdDataSymbol(Global.getName()))
          StorageBases.insert(*Base);
  }
  return StorageBases.count(Addr) != 0;
}

std::set<va_t>
LLVMCWriter::storageAddressesTaken(const llvm::GlobalVariable &Storage,
                                   va_t Base) const {
  using namespace llvm::PatternMatch;
  // The storage plus a constant, as an address or as an integer.
  std::set<va_t> Taken;
  const llvm::DataLayout &Layout = CurMod->getDataLayout();
  const auto Note = [&](const llvm::Value *V) {
    uint64_t Offset = 0;
    if (match(V,
              m_Add(m_PtrToInt(m_Specific(&Storage)), m_ConstantInt(Offset))))
      Taken.insert(Base + Offset);
    else if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(V);
             GEP && GEP->getPointerOperand() == &Storage) {
      llvm::APInt Bytes(Layout.getIndexTypeSizeInBits(GEP->getType()), 0);
      if (GEP->accumulateConstantOffset(Layout, Bytes))
        Taken.insert(Base + Bytes.getZExtValue());
    }
  };
  // A constant address is often an operand inside another constant, as
  // `ptrtoint (getelementptr (@storage, offset))`.
  std::set<const llvm::Constant *> Seen;
  const std::function<void(const llvm::Value *)> Walk =
      [&](const llvm::Value *V) {
        Note(V);
        if (const auto *C = llvm::dyn_cast<llvm::ConstantExpr>(V);
            C && Seen.insert(C).second)
          for (const llvm::Use &Operand : C->operands())
            Walk(Operand.get());
      };
  for (const llvm::Function &Function : *CurMod)
    for (const llvm::BasicBlock &Block : Function)
      for (const llvm::Instruction &Instruction : Block) {
        Note(&Instruction);
        for (const llvm::Use &Operand : Instruction.operands())
          Walk(Operand.get());
      }
  return Taken;
}

std::string LLVMCWriter::imageCodeSlotsNote(const llvm::GlobalVariable &Storage,
                                            va_t Base) const {
  // Go code calls through its own closure words (sourceGoFuncValue).
  if (!Img || !CurMod || Img->ExceptionMetadata.GoModule ||
      (Img->CodePtrRelocSlots.empty() && !mayHaveAssemblyInitializers(*Img)))
    return {};
  const auto Taken = storageAddressesTaken(Storage, Base);
  if (Taken.empty())
    return {};
  // A stripped PE can name just one of several initializers reached by
  // _initterm. A definition's recorded address identifies it even without
  // a symbol. The provider needs the i386 link name, including its prefix.
  std::map<va_t, std::string> Definitions;
  if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
      !OnlyFunction && !Img->IsRelocatable)
    for (const auto &[Fn, Spelling] : FunctionSpellings) {
      const auto &Identifier = Spelling.Identifier;
      if (Fn->isDeclaration())
        continue;
      const auto Address = functionAddress(Fn);
      if (!Address)
        continue;
      auto [It, Unique] = Definitions.try_emplace(*Address);
      if (!Unique) {
        It->second.clear();
        continue;
      }
      if (Fn->hasExternalLinkage() &&
          Fn->getCallingConv() == llvm::CallingConv::C &&
          definitionConvention(*Fn).empty() && Identifier == Fn->getName() &&
          !HeaderRoutineCopies.contains(Fn))
        It->second = symbolOfCName(Identifier, Opts.Format, Opts.TheArch);
    }
  return originalImageCodeSlotsNote(
      *Img, Dbg, Taken, CurMod->getDataLayout().getPointerSize(), Definitions);
}

std::string LLVMCWriter::imageDataSlotsNote(const llvm::GlobalVariable &Storage,
                                            va_t Base) const {
  if (!Img || !CurMod)
    return {};
  const auto Taken = storageAddressesTaken(Storage, Base);
  if (Taken.empty())
    return {};
  return originalImageDataSlotsNote(collectDataSymbolBindings(*Img), Taken);
}

std::optional<uint64_t> LLVMCWriter::foldReadonlyScalar(va_t Addr,
                                                        uint16_t Size) const {
  // Original-image storage is provided after relocation and runtime setup.
  // The file's pointer bits are not a scalar constant of that live storage.
  if (CurMod)
    for (const auto &Global : CurMod->globals())
      if (llvm_original_image::isMarked(Global))
        if (const auto Base = parseNdDataSymbol(Global.getName()))
          if (const auto *Array =
                  llvm::dyn_cast<llvm::ArrayType>(Global.getValueType());
              Array && Addr >= *Base && Addr - *Base < Array->getNumElements())
            return std::nullopt;
  // A header byte describes the image that runs, never this file's copy.
  if (!Img || Img->imageBaseOffset(Addr))
    return std::nullopt;
  return foldReadOnlyImageScalar(*Img, Opts.TheArch, Addr, Size, Relocations);
}

std::optional<va_t>
LLVMCWriter::declaredImageDataVA(const llvm::Value *V) const {
  if (V->getType()->isPointerTy())
    if (const auto *Global =
            llvm::dyn_cast<llvm::GlobalVariable>(llvm::getUnderlyingObject(V));
        Global && llvm_original_image::isMarked(*Global))
      return std::nullopt;
  if (auto Backing = imageByteArrayBacking(V, 1);
      Backing && llvm_original_image::isMarked(*Backing->first))
    return std::nullopt;
  // Full-module output owns the bytes of a pointer mirror or a section's
  // byte array it defines. Their interior fields are offsets into that
  // object, as the code spells them, not separate globals at the original
  // VAs. Single-function output instead declares the referenced image
  // objects, and so does a module for a mirror its environment holds (one
  // with runtime-filled slots, such as an i386 GOT run and the data after
  // it), which it does not define.
  // Taking an integer view of a pointer does not transfer its storage to
  // a separate object or a string literal, and neither does the constant sum
  // imageDataVA follows (`&mirror + 268`): it is an offset into that object.
  const llvm::Value *Pointer = V;
  while (const auto *Sum = llvm::dyn_cast<llvm::ConstantExpr>(Pointer)) {
    if ((Sum->getOpcode() != llvm::Instruction::Add &&
         Sum->getOpcode() != llvm::Instruction::Sub) ||
        !llvm::isa<llvm::ConstantInt>(Sum->getOperand(1)))
      break;
    Pointer = Sum->getOperand(0);
  }
  if (const auto *Cast = llvm::dyn_cast<llvm::PtrToIntOperator>(Pointer))
    Pointer = Cast->getPointerOperand();
  if (!OnlyFunction && Pointer->getType()->isPointerTy())
    if (const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(
            llvm::getUnderlyingObject(Pointer));
        Global && Global->hasInitializer() &&
        (parseNdCodePtrSymbol(Global->getName()) ||
         parseNdDataSymbol(Global->getName())))
      return std::nullopt;
  return imageDataVA(V);
}

std::string LLVMCWriter::imageDataCName(const llvm::Value *V) const {
  const auto VA = declaredImageDataVA(V);
  if (!VA)
    return {};
  return namedImageObject(*VA);
}

std::string LLVMCWriter::freshVar(const std::string &Hint) {
  std::string Name;
  // The synthetic frame is named at its first printed use. Number it on its
  // own so omitting an earlier unread spill does not rename that slot.
  if (Hint == "frame") {
    unsigned N = 0;
    do {
      Name = Hint + std::to_string(N++);
    } while (UsedNames.count(Name));
    UsedNames.insert(Name);
    return Name;
  }
  do {
    Name = Hint + std::to_string(NextVar++);
  } while (UsedNames.count(Name));
  UsedNames.insert(Name);
  return Name;
}

std::string LLVMCWriter::getName(const llvm::Value *V) {
  const std::string Name = rawSourceName(V);
  if (Opts.SourceMap && FunctionEntry && SourceValueIds.count(V)) {
    const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(V);
    llvm::Type *Type = Slot ? Slot->getAllocatedType() : V->getType();
    SourceVariable Variable;
    Variable.Function = *FunctionEntry;
    Variable.Id = SourceValueIds.at(V);
    Variable.Name = Name;
    Variable.Bytes = llvmAccessSize(Type);
    if (auto View = PrintfLoadTypes.find(V); View != PrintfLoadTypes.end())
      Variable.Type = View->second;
    else if (auto Enum = argumentEnum(V))
      Variable.Type = Enum;
    else if (Type->isFloatingPointTy())
      Variable.Type = NdType::makeFloat(Variable.Bytes);
    else if (Type->isIntegerTy() || Type->isPointerTy())
      Variable.Type = NdType::makeInt(Variable.Bytes);
    // Aggregate allocations retain their extent, but do not have a scalar
    // edit type. Treating a whole frame as an integer also makes otherwise
    // valid mapped source fail when its byte size exceeds a C integer.
    Variable.Parameter = llvm::isa<llvm::Argument>(V);
    Variable.Ambiguous =
        !Variable.Bytes || (!Type->isIntegerTy() && !Type->isPointerTy() &&
                            !Type->isFloatingPointTy());
    recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
  }
  // Direct uses of the alloca still denote the record, including &frame
  // in a filter. Keep the declared identifier in the source map.
  if (IndirectFrameRecord && V == SyntheticFrame)
    return "(*" + Name + ")";
  return Name;
}

TypeRef LLVMCWriter::statedVariableType(const llvm::Value *V) const {
  TypeRef CallType;
  if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(V))
    if (const auto *Hint = analystCallHint(*Call))
      CallType = Hint->Signature.ReturnType;
  if (!Opts.VariableTypes || !FunctionEntry ||
      (Opts.VariableTypes->Locals.empty() &&
       Opts.VariableTypes->Globals.empty()))
    return CallType;
  const auto Id = SourceValueIds.find(V);
  const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(V);
  if (Id != SourceValueIds.end())
    if (TypeRef Type = Opts.VariableTypes->local(
            *FunctionEntry, Id->second,
            llvmAccessSize(Slot ? Slot->getAllocatedType() : V->getType()))) {
      if ((Type->Kind == NdTypeKind::Float) !=
          (Slot ? Slot->getAllocatedType() : V->getType())->isFloatingPointTy())
        throw std::runtime_error(
            "source variable type changes floating-point bit interpretation");
      return Type;
    }
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V)) {
    // Source assertions describe the value loaded at this address, whether
    // it is declared separately or held inside shared image byte storage.
    // Declaration ownership must not erase the load's original identity.
    if (const auto Address = imageDataVA(Load->getPointerOperand()))
      if (TypeRef Type = Opts.VariableTypes->global(
              *Address, llvmAccessSize(Load->getType()))) {
        if ((Type->Kind == NdTypeKind::Float) !=
            Load->getType()->isFloatingPointTy())
          throw std::runtime_error(
              "source object type changes floating-point bit interpretation");
        return Type;
      }
    if (const auto *Slot = asAllocaPointer(Load->getPointerOperand()))
      if (TypeRef Type = statedVariableType(Slot))
        return SourceVariableTypes::compatible(Type,
                                               llvmAccessSize(Load->getType()))
                   ? Type
                   : nullptr;
  }
  return CallType;
}

std::string LLVMCWriter::sourceVariableDeclaration(const llvm::Instruction &I,
                                                   llvm::StringRef Name) {
  if (auto View = PrintfLoadTypes.find(&I); View != PrintfLoadTypes.end())
    return declarationToC(View->second, Name.str()) + ";";
  if (auto Enum = argumentEnum(&I))
    return declarationToC(Enum, Name.str()) + ";";
  std::string Text = typeToCLLVM(I.getType()) + " " + Name.str() + ";";
  if (const TypeRef Type = statedVariableType(&I))
    Text += " /* source type: " + declarationToC(Type, "") + " */";
  return Text;
}

std::string LLVMCWriter::rawSourceName(const llvm::Value *V) {
  auto It = ValNames.find(V);
  if (It != ValNames.end())
    return It->second;

  // An object of the frame that stays in memory by itself.
  if (const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(V))
    if (const auto Disp = getFrameAllocationSlot(*Slot)) {
      const auto Known = debugFrameVariable(*Disp);
      const uint16_t Bytes = llvmAccessSize(Slot->getAllocatedType());
      const bool Holds =
          Known && Bytes && (!Known->Type || Known->Type->Size == Bytes);
      return ValNames[V] = frameObjectName(
                 *Disp, Holds ? llvm::StringRef(Known->Name) : "");
    }

  std::string Hint = "v";
  if (V->hasName()) {
    std::string Raw = nameBeforeSplit(*V).str();
    std::string Clean;
    for (char Ch : Raw) {
      if (std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_')
        Clean += Ch;
      else
        Clean += '_';
    }
    if (!Clean.empty() && !std::isdigit(static_cast<unsigned char>(Clean[0])))
      Hint = Clean;
  }
  auto Name = freshVar(Hint);
  ValNames[V] = Name;
  return Name;
}

const llvm::Constant *
LLVMCWriter::foldConstantExpr(const llvm::Constant *C) const {
  if (!CurMod || !llvm::isa<llvm::ConstantExpr>(C))
    return C;
  checkConstantFoldBudget(C);
  return llvm::ConstantFoldConstant(C, CurMod->getDataLayout());
}

std::string LLVMCWriter::constStr(const llvm::Constant *C,
                                  bool *PointerSpelling) {
  if (PointerSpelling)
    *PointerSpelling = false;
  auto AddressText = [&](std::string Text) {
    if (PointerSpelling)
      *PointerSpelling = true;
    return Text;
  };
  if (const auto *Vector =
          llvm::dyn_cast<llvm::FixedVectorType>(C->getType())) {
    if (!isCVectorType(C->getType()))
      throw std::runtime_error(
          "LLVM C constant has an unsupported vector type");
    std::string Text = "(" + typeToCLLVM(C->getType()) + "){";
    for (unsigned Lane = 0; Lane < Vector->getNumElements(); ++Lane) {
      if (Lane)
        Text += ", ";
      const auto *Element = C->getAggregateElement(Lane);
      if (!Element)
        throw std::runtime_error("LLVM C vector constant has no lane value");
      // Undefined lanes permit a stable zero choice, without observing or
      // inventing a value for any defined lane.
      if (const auto *FP = llvm::dyn_cast<llvm::ConstantFP>(Element)) {
        const auto Bits = FP->getValueAPF().bitcastToAPInt();
        auto *Integer =
            llvm::IntegerType::get(C->getContext(), Bits.getBitWidth());
        // C union member access preserves the representation, including NaN
        // payloads and signed zero, without compiler-specific bit-cast support.
        Text += "((union { " + typeToCLLVM(Integer) + " bits; " +
                typeToCLLVM(Element->getType()) + " value; }){ .bits = 0x" +
                llvm::utohexstr(Bits.getZExtValue()) + "ULL }).value";
      } else {
        Text += llvm::isa<llvm::UndefValue, llvm::PoisonValue>(Element)
                    ? "0"
                    : constStr(Element);
      }
    }
    return Text + "}";
  }
  if (auto *CI = llvm::dyn_cast<llvm::ConstantInt>(C)) {
    if (CI->getBitWidth() > 64) {
      if (CI->getBitWidth() > 128) {
        const std::string Type = typeToCLLVM(CI->getType());
        std::string Text = "(";
        const auto &Bits = CI->getValue();
        for (unsigned Offset = 0; Offset < Bits.getBitWidth(); Offset += 64) {
          if (Offset)
            Text += " | ";
          const unsigned Count = std::min(64U, Bits.getBitWidth() - Offset);
          Text += "((" + Type + ")0x" +
                  llvm::utohexstr(Bits.extractBitsAsZExtValue(Count, Offset)) +
                  "ULL << " + std::to_string(Offset) + ")";
        }
        return Text + ")";
      }
      auto Value = CI->getValue().zextOrTrunc(128);
      auto Low = Value.extractBitsAsZExtValue(64, 0);
      auto High = Value.extractBitsAsZExtValue(64, 64);
      return "(((__uint128_t)0x" + llvm::utohexstr(High) +
             "ULL << 64) | (__uint128_t)0x" + llvm::utohexstr(Low) + "ULL)";
    }
    return integerConstantText(CI->getValue());
  }

  if (auto *CF = llvm::dyn_cast<llvm::ConstantFP>(C)) {
    if ((C->getType()->isHalfTy() || C->getType()->isFloatTy() ||
         C->getType()->isDoubleTy()) &&
        !CF->getValueAPF().isFinite()) {
      // Decimal NaN/Inf spellings are not C literals, and a generic NAN
      // would discard payload and sign. This also covers aggregate members.
      const auto Bits = CF->getValueAPF().bitcastToAPInt();
      const auto Integer = "uint" + std::to_string(Bits.getBitWidth()) + "_t";
      return "__builtin_bit_cast(" + typeToCLLVM(C->getType()) + ", (" +
             Integer + ")0x" + llvm::utohexstr(Bits.getZExtValue()) + "ULL)";
    }
    llvm::SmallString<32> Buf;
    CF->getValueAPF().toString(Buf, 0, 0);
    auto S = std::string(Buf.str());
    if (C->getType()->isFloatTy())
      S += "f";
    else if (C->getType()->isHalfTy())
      // The literal has its own type: a type-generic builtin takes operands
      // of one type, and an unsuffixed literal is a double.
      S += "f16";
    else if (C->getType()->isX86_FP80Ty())
      // An unsuffixed literal rounds as binary64 before any surrounding
      // long-double expression can use its extra precision or exponent range.
      S += "L";
    return S;
  }

  if (llvm::isa<llvm::ConstantPointerNull>(C))
    return AddressText("((void*)0)");

  if (auto *CE = llvm::dyn_cast<llvm::ConstantExpr>(C)) {
    // IRBuilder can retain scalar constant expressions containing vector
    // bitcasts/extracts. Resolve their complete bit pattern through LLVM's
    // layout-aware folder before choosing a C spelling.
    if (const auto *Folded = foldConstantExpr(CE); Folded != CE)
      return constStr(Folded, PointerSpelling);
    if (CE->getOpcode() == llvm::Instruction::GetElementPtr) {
      std::string Image = imageDataCName(CE);
      if (!Image.empty())
        return AddressText("&" + Image);
      return AddressText(gepExpr(*llvm::cast<llvm::GEPOperator>(CE)));
    }
    if (CE->getOpcode() == llvm::Instruction::PtrToInt) {
      auto *Src = CE->getOperand(0);
      return castStr(CE->getOpcode(), "(void*)" + valueStr(Src), Src->getType(),
                     CE->getType());
    }
    if (CE->getOpcode() == llvm::Instruction::IntToPtr) {
      if (auto *CI = llvm::dyn_cast<llvm::ConstantInt>(CE->getOperand(0));
          CI && CI->getBitWidth() <= 64)
        if (auto Lit = stringLiteralAt(Img, Dbg, CI->getZExtValue(),
                                       /*AllowEmpty=*/true, Relocations,
                                       &SymbolSizes)) {
          const va_t Address = CI->getZExtValue();
          if (isImageDataAddress(Address) &&
              !SymbolSizes.identifiesLiteral(*Img, Dbg, Address)) {
            if (auto Storage = imageTextAddress(Address))
              return AddressText(*Storage);
            return AddressText("&" + namedImageObject(Address));
          }
          return AddressText(*Lit);
        }
    }
    if (CE->getOpcode() == llvm::Instruction::BitCast ||
        CE->getOpcode() == llvm::Instruction::IntToPtr) {
      if (PointerSpelling)
        *PointerSpelling = CE->getType()->isPointerTy();
      return castStr(CE->getOpcode(), valueStr(CE->getOperand(0)),
                     CE->getOperand(0)->getType(), CE->getType());
    }
    if (CE->getOpcode() == llvm::Instruction::Trunc)
      return castStr(CE->getOpcode(), constStr(CE->getOperand(0)),
                     CE->getOperand(0)->getType(), CE->getType());
    if ((CE->getOpcode() == llvm::Instruction::Add ||
         CE->getOpcode() == llvm::Instruction::Sub ||
         CE->getOpcode() == llvm::Instruction::Xor) &&
        CE->getType()->isIntegerTy() &&
        CE->getType()->getIntegerBitWidth() <= 128) {
      // Symbol-relative integer addresses remain relocatable in C too. Keep
      // each operand at the LLVM bit width and normalize the result after C's
      // integer promotions; do not evaluate a pointer using its old image VA.
      auto *Type = CE->getType();
      const auto Operand = [&](unsigned I) {
        return castStr(llvm::Instruction::Trunc, constStr(CE->getOperand(I)),
                       Type, Type);
      };
      return castStr(llvm::Instruction::Trunc,
                     binopStr(CE->getOpcode(), Operand(0), Operand(1), Type,
                              CE->getOperand(1)),
                     Type, Type);
    }
    std::string Detail;
    llvm::raw_string_ostream Stream(Detail);
    Stream << "LLVM C constant expression is not supported: " << *CE;
    throw std::runtime_error(Stream.str());
  }

  if (auto *GV = llvm::dyn_cast<llvm::GlobalValue>(C)) {
    if (PointerSpelling)
      *PointerSpelling = true;
    if (const auto *Fn = llvm::dyn_cast<llvm::Function>(GV)) {
      auto Name = functionIdentifier(*Fn);
      // Headers may overload an imported C symbol. An address expression
      // needs the same signed signature as its declaration to select it.
      if (Opts.PreserveLLVMFunctionTypes && Fn->isDeclaration())
        return "((" + sourceFunctionDeclaration(*Fn, "(*)") + ")" + Name + ")";
      return Name;
    }
    const std::string Name = globalNameStr(GV);
    // An LLVM global value is an address in initializers and expressions.
    // Only object declarations and direct loads/stores use the bare C name.
    if (const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(GV);
        Global && !ExternalDataIdentifiers.count(Global)) {
      // C gives the address the qualifiers of the storage. Represent
      // the opaque LLVM pointer value explicitly, including in aggregate
      // initializers. The object itself stays const at its declaration.
      const bool Array = Global->getValueType()->isArrayTy();
      if (Global->isConstant() && Global->getAddressSpace() == 0)
        return (Array ? "(void *)" : "(void *)&") + Name;
      if (!Array)
        return "&" + Name;
    }
    return Name;
  }

  // LLVM arrays are first-class values. Their C carrier is a record containing
  // an array, so copies, calls and PHIs keep value semantics instead of decay.
  if (C->getType()->isAggregateType()) {
    std::string Text = "(" + typeToCLLVM(C->getType()) + "){";
    const bool Array = C->getType()->isArrayTy();
    if (Array)
      Text += "{";
    if (llvm::isa<llvm::UndefValue, llvm::ConstantAggregateZero>(C)) {
      Text += "0";
    } else {
      const unsigned Count =
          Array ? llvm::cast<llvm::ArrayType>(C->getType())->getNumElements()
                : llvm::cast<llvm::StructType>(C->getType())->getNumElements();
      for (unsigned I = 0; I < Count; ++I) {
        if (I)
          Text += ", ";
        const auto *Element = C->getAggregateElement(I);
        // Aggregate integer elements are literal bits, never image addresses.
        // Low byte values can coincide with strings in a low-VA ELF header.
        Text += constStr(Element);
      }
    }
    return Text + (Array ? "}}" : "}");
  }

  if (llvm::isa<llvm::UndefValue>(C))
    return "0";

  if (auto *CA = llvm::dyn_cast<llvm::ConstantAggregate>(C)) {
    std::string S = "{";
    for (unsigned I = 0; I < CA->getNumOperands(); ++I) {
      if (I > 0)
        S += ", ";
      S += constStr(llvm::cast<llvm::Constant>(CA->getOperand(I)));
    }
    S += "}";
    return S;
  }

  if (auto *CDA = llvm::dyn_cast<llvm::ConstantDataSequential>(C)) {
    if (CDA->isString())
      return "\"" + escapeCString(CDA->getAsString()) + "\"";
    std::string S = "{";
    for (unsigned I = 0; I < CDA->getNumElements(); ++I) {
      if (I > 0)
        S += ", ";
      S += constStr(CDA->getElementAsConstant(I));
    }
    S += "}";
    return S;
  }

  if (llvm::isa<llvm::ConstantAggregateZero>(C))
    return "{0}";

  // A block's address is a label's, which C names inside the label's function
  // alone: in a label table that function defines (writeLabelTables).
  if (const auto *Address = llvm::dyn_cast<llvm::BlockAddress>(C);
      Address && LabelTableOwner && Address->getFunction() == LabelTableOwner) {
    ReferencedBlocks.insert(Address->getBasicBlock());
    AddressLabelBlocks.insert(Address->getBasicBlock());
    return "&&" + blockLabel(Address->getBasicBlock());
  }

  // Anywhere else a BlockAddress is a control destination that C cannot
  // carry without a separately proved continuation model. An unknown
  // constant is never authority to substitute a null pointer or integer zero.
  std::string Detail;
  llvm::raw_string_ostream Stream(Detail);
  Stream << "LLVM C constant is not supported: " << *C;
  throw std::runtime_error(Stream.str());
}

std::optional<std::string>
LLVMCWriter::foldImmediate(const llvm::Value *V) const {
  if (MaterializedExpressions.count(V))
    return std::nullopt;
  // The local expression walk can reenter through imageDataVA and alloca
  // store classification. A mutable loop may then revisit this same root
  // with a fresh local Seen set. No immediate is established by that cycle.
  if (ActiveImmediateFolds.empty())
    ImmediateFoldWork = ::neverd::limits::backend::
        kLLVMCExprWriterLLVMCWriterFoldImmediateImmediateFoldWork;
  if (ImmediateFoldWork == 0 || !ActiveImmediateFolds.insert(V).second)
    return std::nullopt;
  --ImmediateFoldWork;
  struct FoldGuard {
    std::set<const llvm::Value *> &Active;
    const llvm::Value *Value;
    ~FoldGuard() { Active.erase(Value); }
  } Guard{ActiveImmediateFolds, V};
  auto SupportsWidth = [](const llvm::Value *Value) {
    return Value && (!Value->getType()->isIntegerTy() ||
                     Value->getType()->getIntegerBitWidth() <= 64);
  };
  auto ParseInteger = [](llvm::StringRef Text,
                         unsigned Width) -> std::optional<llvm::APInt> {
    if (Text == "(-9223372036854775807LL - 1)")
      return llvm::APInt(64, UINT64_C(1) << 63).zextOrTrunc(Width);
    const bool Negative = Text.consume_front("-");
    llvm::APInt Bits;
    if (Text.getAsInteger(0, Bits))
      return std::nullopt;
    Bits = Bits.zextOrTrunc(Width);
    return Negative ? -Bits : Bits;
  };
  auto IntegerText = [](const llvm::APInt &Bits) {
    return integerConstantText(Bits);
  };
  // Wider values retain their full representation through
  // constStr/renderInline.
  if (!SupportsWidth(V) || llvm::isa<llvm::FreezeInst>(V))
    return std::nullopt;
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V))
    if (!Load->isSimple())
      return std::nullopt;
  if (CurMod) {
    if (const auto *C =
            foldLiteralInteger(V, CurMod->getDataLayout(), ImmediateFoldWork))
      return integerConstantText(C->getValue());
  }
  if (auto Known = KnownImmediates.find(V); Known != KnownImmediates.end())
    return Known->second;
  if (isUnknownPlaceholder(V))
    return std::nullopt;
  if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(V)) {
    if (CI->getBitWidth() > 64)
      return std::nullopt;
    return integerConstantText(CI->getValue());
  }

  llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
  auto Rec = [&](auto &&Self,
                 const llvm::Value *Cur) -> std::optional<std::string> {
    // Share this budget with reentrant image/alloca classification. A long
    // nonconstant SSA chain must not trigger an unbounded walk at every use.
    if (ImmediateFoldWork == 0)
      return std::nullopt;
    --ImmediateFoldWork;
    if (!SupportsWidth(Cur) || MaterializedExpressions.count(Cur) ||
        llvm::isa<llvm::FreezeInst>(Cur) || !Seen.insert(Cur).second)
      return std::nullopt;
    if (auto Known = KnownImmediates.find(Cur); Known != KnownImmediates.end())
      return Known->second;
    if (isUnknownPlaceholder(Cur))
      return std::nullopt;
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Cur)) {
      if (CI->getBitWidth() > 64)
        return std::nullopt;
      return integerConstantText(CI->getValue());
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur)) {
      if (!LI->isSimple())
        return std::nullopt;
      if (auto Fwd = Analysis.ForwardedLoads.find(LI);
          Fwd != Analysis.ForwardedLoads.end())
        return Self(Self, Fwd->second);
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const auto *Stored = allocaStoredValueBefore(LI))
          return Self(Self, Stored);
        // A block-local forwarding index cannot answer a cross-block load.
        // Only collapse such a load when every incoming path initialized the
        // exact slot and all of its stores establish the same bit pattern.
        if (allocaLoadHasReachingStore(LI)) {
          if (auto Known = OmittedAllocaImmediates.find(Slot);
              Known != OmittedAllocaImmediates.end())
            return Known->second;
          if (auto Common = uniqueAllocaImmediate(Slot))
            return Common;
        }
      }
      if (auto VA = imageDataVA(LI->getPointerOperand())) {
        const auto *Ty = LI->getType();
        const uint16_t Size =
            Ty && Ty->isIntegerTy()
                ? static_cast<uint16_t>(Ty->getIntegerBitWidth() / 8)
                : 0;
        if (auto Imm = foldReadonlyScalar(*VA, Size))
          return "0x" + llvm::utohexstr(*Imm);
      }
      return std::nullopt;
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Cur)) {
      if (!Cast->getSrcTy()->isIntegerTy() || !Cast->getDestTy()->isIntegerTy())
        return std::nullopt;
      auto Text = Self(Self, Cast->getOperand(0));
      if (!Text)
        return std::nullopt;
      auto Bits = ParseInteger(*Text, Cast->getSrcTy()->getIntegerBitWidth());
      if (!Bits)
        return std::nullopt;
      const unsigned Width = Cast->getDestTy()->getIntegerBitWidth();
      switch (Cast->getOpcode()) {
      case llvm::Instruction::Trunc:
        *Bits = Bits->trunc(Width);
        break;
      case llvm::Instruction::ZExt:
        *Bits = Bits->zext(Width);
        break;
      case llvm::Instruction::SExt:
        *Bits = Bits->sext(Width);
        break;
      case llvm::Instruction::BitCast:
        break;
      default:
        return std::nullopt;
      }
      llvm::StringRef OriginalText(*Text);
      const bool Negative = OriginalText.consume_front("-");
      llvm::APInt OriginalBits;
      if (OriginalText.getAsInteger(0, OriginalBits))
        return std::nullopt;
      llvm::SmallString<64> Original;
      OriginalBits.toString(Original, 10, false);
      if (Negative)
        Original.insert(Original.begin(), '-');
      llvm::SmallString<64> Folded;
      Bits->toString(Folded, 10, llvm::isa<llvm::SExtInst>(Cast));
      // Preserve hexadecimal constants when the cast kept their value.
      return Folded == Original ? Text : std::optional(Folded.str().str());
    }
    if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(Cur)) {
      if (Phi->getNumIncomingValues() == 0)
        return std::nullopt;
      std::optional<std::string> Common;
      for (const llvm::Value *Inc : Phi->incoming_values()) {
        auto Imm = Self(Self, Inc);
        if (!Imm)
          return std::nullopt;
        if (!Common)
          Common = std::move(Imm);
        else if (*Common != *Imm)
          return std::nullopt;
      }
      return Common;
    }
    // The unoptimized MedIR route also keeps constant counts in scalar homes.
    // Reuse only the existing proved immediate values, then restore the LLVM
    // operand width before comparing or taking an unsigned remainder.
    if (const auto *I = llvm::dyn_cast<llvm::Instruction>(Cur);
        I && !I->hasPoisonGeneratingFlags() &&
        (llvm::isa<llvm::ICmpInst>(I) ||
         I->getOpcode() == llvm::Instruction::URem)) {
      llvm::SmallVector<llvm::Constant *, 2> Operands;
      for (const llvm::Value *Operand : I->operands()) {
        auto *Ty = llvm::dyn_cast<llvm::IntegerType>(Operand->getType());
        if (!Ty || Ty->getBitWidth() > 64)
          return std::nullopt;
        auto Text = Self(Self, Operand);
        if (!Text)
          return std::nullopt;
        const auto Bits = ParseInteger(*Text, Ty->getBitWidth());
        if (!Bits)
          return std::nullopt;
        Operands.push_back(llvm::ConstantInt::get(Ty->getContext(), *Bits));
      }
      if (CurMod)
        if (const auto *C = llvm::dyn_cast_or_null<llvm::ConstantInt>(
                llvm::ConstantFoldInstOperands(
                    I, Operands, CurMod->getDataLayout(), nullptr, false)))
          return llvm::toString(C->getValue(), 10,
                                !C->getType()->isIntegerTy(1));
      return std::nullopt;
    }
    if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(Cur)) {
      if ((BO->getOpcode() == llvm::Instruction::Xor ||
           BO->getOpcode() == llvm::Instruction::Sub) &&
          BO->getOperand(0) == BO->getOperand(1))
        return std::string("0");
      if (BO->getOpcode() == llvm::Instruction::Add ||
          BO->getOpcode() == llvm::Instruction::Sub) {
        auto LHS = Self(Self, BO->getOperand(0));
        if (!LHS)
          return std::nullopt;
        auto RHS = Self(Self, BO->getOperand(1));
        if (!LHS || !RHS || !BO->getType()->isIntegerTy())
          return std::nullopt;
        const unsigned Width = BO->getType()->getIntegerBitWidth();
        auto A = ParseInteger(*LHS, Width);
        auto B = ParseInteger(*RHS, Width);
        if (!A || !B)
          return std::nullopt;
        const bool Add = BO->getOpcode() == llvm::Instruction::Add;
        bool Overflow = false;
        if (BO->hasNoUnsignedWrap()) {
          (void)(Add ? A->uadd_ov(*B, Overflow) : A->usub_ov(*B, Overflow));
          if (Overflow)
            return std::nullopt;
        }
        if (BO->hasNoSignedWrap()) {
          (void)(Add ? A->sadd_ov(*B, Overflow) : A->ssub_ov(*B, Overflow));
          if (Overflow)
            return std::nullopt;
        }
        return IntegerText(Add ? *A + *B : *A - *B);
      }
    }
    return std::nullopt;
  };
  return Rec(Rec, V);
}

void llvmc::completeDisplayRecord(DebugContext *Dbg, const TypeRef &Ty) {
  if (!Dbg || !Ty)
    return;
  TypeRef Cur = Ty;
  while (Cur && Cur->Kind == NdTypeKind::Ptr)
    Cur = Cur->Pointee;
  if (!Cur)
    return;
  Dbg->completeType(Cur);
  if (Cur->Kind != NdTypeKind::Struct || Cur->IsEnum)
    return;
  if (Cur->FieldDisplayTypes.size() != Cur->FieldDisplayOffsets.size())
    return;
  for (const auto &F : Cur->FieldDisplayTypes) {
    if (!F)
      continue;
    TypeRef Inner = F;
    while (Inner && Inner->Kind == NdTypeKind::Ptr)
      Inner = Inner->Pointee;
    if (Inner && Inner->Kind == NdTypeKind::Struct && !Inner->IsEnum)
      Dbg->completeType(Inner);
  }
}

uint16_t LLVMCWriter::llvmAccessSize(const llvm::Type *Ty) const {
  // Source-map discovery also visits EH tokens. They identify control-flow
  // state and have no storage extent for DataLayout to measure.
  if (!Ty || !Ty->isSized())
    return 0;
  if (CurMod) {
    const auto Size =
        CurMod->getDataLayout().getTypeStoreSize(const_cast<llvm::Type *>(Ty));
    if (!Size.isScalable() && Size.getFixedValue() <= UINT16_MAX)
      return static_cast<uint16_t>(Size.getFixedValue());
    return 0;
  }
  if (Ty->isIntegerTy())
    return static_cast<uint16_t>(Ty->getIntegerBitWidth() / 8);
  return 0;
}

int64_t LLVMCWriter::frameDisplacement(uint64_t Off) const {
  for (const FramePiece &Piece : FramePieces)
    if (Off >= Piece.Offset && Off - Piece.Offset < Piece.size())
      return Piece.Region.Begin + static_cast<int64_t>(Off - Piece.Offset);
  return static_cast<int64_t>(Off) - static_cast<int64_t>(FrameBaseOffset);
}

uint64_t LLVMCWriter::frameBytesFrom(uint64_t Off) const {
  for (const FramePiece &Piece : FramePieces)
    if (Off >= Piece.Offset && Off - Piece.Offset < Piece.size())
      return Piece.size() - (Off - Piece.Offset);
  const auto *Bytes =
      SyntheticFrame && FramePieces.empty()
          ? llvm::dyn_cast<llvm::ArrayType>(SyntheticFrame->getAllocatedType())
          : nullptr;
  return Bytes && Off < Bytes->getNumElements() ? Bytes->getNumElements() - Off
                                                : 0;
}

uint64_t LLVMCWriter::frameRegionAt(uint64_t Off) const {
  if (NamesRegionEnds)
    return 0;
  const auto At = llvm::find_if(FramePieces, [&](const FramePiece &Piece) {
    return Piece.Offset == Off;
  });
  return At == FramePieces.end() ? 0 : At->size();
}

void LLVMCWriter::discoverFrameAndCalls(
    llvm::Function &Fn, llvm::SmallVectorImpl<const llvm::CallBase *> &Calls) {
  const bool ProjectCalls =
      Opts.Format == BinaryFormat::COFF && !Opts.PreserveLLVMFunctionTypes;
  SyntheticFrame = nullptr;
  FrameBaseOffset = 0;
  FramePieces.clear();
  PartialAllocas.clear();
  NamesRegionEnds = false;
  const llvm::AllocaInst *Named = nullptr;
  const llvm::AllocaInst *Largest = nullptr;
  uint64_t LargestN = 0;
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst);
      if (!AI) {
        // SROA can leave a narrow store at the base of a larger alloca.
        // Classify the slot before forwarding, hiding stores or caching
        // scalar names. A later full-width read also needs the other bytes.
        if (const auto *Slot =
                asAllocaPointer(llvm::getLoadStorePointerOperand(&Inst))) {
          const auto *Type = llvm::getLoadStoreType(&Inst);
          if (Type != Slot->getAllocatedType() &&
              llvmAccessSize(Type) != llvmAccessSize(Slot->getAllocatedType()))
            PartialAllocas.insert(Slot);
        }
        if (ProjectCalls)
          if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
              Call && !Call->isInlineAsm() && !Call->arg_empty())
            Calls.push_back(Call);
        continue;
      }
      const auto *Arr = llvm::dyn_cast<llvm::ArrayType>(AI->getAllocatedType());
      if (!Arr || !Arr->getElementType()->isIntegerTy(8))
        continue;
      const uint64_t N = Arr->getNumElements();
      if (AI->getName().starts_with("frame"))
        Named = AI;
      // One object of a frame that was taken apart is not the frame.
      if (N > LargestN && !getFrameAllocationSlot(*AI)) {
        LargestN = N;
        Largest = AI;
      }
    }
  }
  SyntheticFrame = Named ? Named : (LargestN >= 16 ? Largest : nullptr);
  if (!SyntheticFrame)
    return;
  const llvm::Module *Mod = CurMod ? CurMod : Fn.getParent();
  if (!Mod)
    return;
  FrameBaseOffset =
      llvmc::syntheticFrameBaseOffset(*SyntheticFrame, Mod->getDataLayout())
          .value_or(0);
  if (auto Pieces = getFrameAllocationPieces(*SyntheticFrame)) {
    FramePieces = std::move(Pieces->Pieces);
    NamesRegionEnds = Pieces->NamesEnds;
  }
}

const char *argListStandardField(const TypeRef &Ty, uint64_t Rel,
                                 uint16_t AccessSize) {
  if (!Ty || Ty->SourceName != "ArgList" || Ty->IsEnum)
    return nullptr;
  if (AccessSize != 0 && AccessSize != 8)
    return nullptr;
  if (Rel == 0)
    return "types_";
  if (Rel == 8)
    return "values_";
  return nullptr;
}

std::string LLVMCWriter::slotText(const NamedFrameSlot &Slot) const {
  if (!FrameRecord)
    return Slot.Name;
  return FrameRecordName + (IndirectFrameRecord ? "->" : ".") + Slot.Name;
}

bool LLVMCWriter::slotReadAtUses(const llvm::LoadInst &Load) const {
  if (const auto Known = SlotReadAtUses.find(&Load);
      Known != SlotReadAtUses.end())
    return Known->second;
  auto Decide = [&] {
    if (!Load.isSimple())
      return false;
    unsigned Remaining = limits::backend::kLLVMCStorageUseQueryWork;
    const auto Charge = [&] {
      if (!Remaining)
        return false;
      --Remaining;
      return true;
    };
    // The statements that print the value: its users, through expressions
    // printed inside theirs. A call may later print inside its own user, and
    // so may an expression whose users are all printed inside theirs
    // (markComposedPrints). A copy stored to a scalar home can print again
    // where the home is read.
    const llvm::BasicBlock *Block = Load.getParent();
    const llvm::Instruction *Last = nullptr;
    llvm::SmallVector<const llvm::Instruction *, 8> Work{&Load};
    llvm::SmallPtrSet<const llvm::Instruction *, 16> Seen;
    while (!Work.empty()) {
      if (!Charge())
        return false;
      const llvm::Instruction *Value = Work.pop_back_val();
      for (const llvm::User *User : Value->users()) {
        if (!Charge())
          return false;
        const auto *Use = llvm::dyn_cast<llvm::Instruction>(User);
        if (!Use || Use->getParent() != Block || llvm::isa<llvm::PHINode>(Use))
          return false;
        // The home's reloads print the copy too: follow them.
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(Use);
            Store && Store->getValueOperand() == Value)
          if (const auto *Home = llvm::dyn_cast<llvm::AllocaInst>(
                  Store->getPointerOperand()->stripPointerCasts());
              Home && Home != SyntheticFrame) {
            const auto &Uses = allocaUseFacts(Home);
            if (!Uses.OnlyDirectMemoryUsers)
              return false;
            for (const auto *Reload : Uses.Loads) {
              if (!Charge() || Reload->getParent() != Block)
                return false;
              // An earlier reload reads an older value of the home.
              if (!Store->comesBefore(Reload))
                continue;
              if (Seen.insert(Reload).second) {
                if (!Last || Last->comesBefore(Reload))
                  Last = Reload;
                Work.push_back(Reload);
              }
            }
          }
        if (!Seen.insert(Use).second)
          continue;
        const bool Inline = Analysis.Inlinable.count(Use) != 0;
        if (!Inline && (!Last || Last->comesBefore(Use)))
          Last = Use;
        if (Inline || llvm::isa<llvm::CallBase>(Use) || mayPrintComposed(*Use))
          Work.push_back(Use);
      }
    }
    // A store to another local cannot change the frame bytes.
    auto WritesFrame = [&](const llvm::Instruction &I) {
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I))
        if (const auto *Local = llvm::dyn_cast<llvm::AllocaInst>(
                Store->getPointerOperand()->stripPointerCasts());
            Local && Local != SyntheticFrame && Store->isSimple())
          return false;
      return I.mayWriteToMemory();
    };
    size_t Scanned = 0;
    for (const llvm::Instruction *Between = Load.getNextNode();
         Last && Between != Last; Between = Between->getNextNode())
      if (!Between || ++Scanned > limits::kMaxLLVMCSlotReadScan ||
          WritesFrame(*Between))
        return false;
    return true;
  };
  return SlotReadAtUses[&Load] = Decide();
}

void LLVMCWriter::forgetReadCrossings() const {
  ReadCrossesItsStore.clear();
  ReadWritersOf.reset();
  LocalEscapes.clear();
}

bool LLVMCWriter::localEscapesBefore(const llvm::AllocaInst &Local,
                                     const llvm::Instruction &At) const {
  auto Found = LocalEscapes.find(&Local);
  if (Found == LocalEscapes.end()) {
    // The values computed from the local's address, and the users that let
    // one out: an access through one, a comparison and a value computed
    // from one keep it in.
    size_t Remaining = limits::backend::kLLVMCReadStoreCrossingWork;
    LocalAddressUses Uses;
    Uses.Derived.insert(&Local);
    llvm::SmallVector<const llvm::Value *, 16> Work{&Local};
    while (!Work.empty() && Uses.Complete) {
      const llvm::Value *Value = Work.pop_back_val();
      for (const llvm::Use &Use : Value->uses()) {
        const auto *User = llvm::dyn_cast<llvm::Instruction>(Use.getUser());
        if (!Remaining-- || !User) {
          Uses.Complete = false;
          break;
        }
        if (llvm::isa<llvm::LoadInst, llvm::ICmpInst>(User))
          continue;
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User)) {
          if (Store->getValueOperand() == Value)
            Uses.Escapes.push_back(Store);
          continue;
        }
        if (llvm::isa<llvm::GetElementPtrInst, llvm::CastInst,
                      llvm::BinaryOperator, llvm::SelectInst, llvm::PHINode,
                      llvm::FreezeInst>(User)) {
          if (Uses.Derived.insert(User).second)
            Work.push_back(User);
          continue;
        }
        if (const auto *Intrinsic = llvm::dyn_cast<llvm::IntrinsicInst>(User);
            Intrinsic && (Intrinsic->isAssumeLikeIntrinsic() ||
                          Intrinsic->isLifetimeStartOrEnd()))
          continue;
        Uses.Escapes.push_back(User);
      }
    }
    Found = LocalEscapes.emplace(&Local, std::move(Uses)).first;
  }
  const LocalAddressUses &Uses = Found->second;
  if (!Uses.Complete || Uses.Derived.contains(&At))
    return true;
  // An escape that runs before At: earlier in At's block, or in a block
  // from which control can reach At's block.
  size_t Remaining = limits::backend::kLLVMCReadStoreCrossingWork;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Reaching;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Pending(
      llvm::pred_begin(At.getParent()), llvm::pred_end(At.getParent()));
  while (!Pending.empty()) {
    if (!Remaining--)
      return true;
    const llvm::BasicBlock *Block = Pending.pop_back_val();
    if (Reaching.insert(Block).second)
      Pending.append(llvm::pred_begin(Block), llvm::pred_end(Block));
  }
  return llvm::any_of(Uses.Escapes, [&](const llvm::Instruction *Escape) {
    return Reaching.contains(Escape->getParent()) ||
           (Escape->getParent() == At.getParent() &&
            (Escape == &At || Escape->comesBefore(&At)));
  });
}

const LLVMCWriter::ReadWriters &
LLVMCWriter::functionWriters(const llvm::Function &Fn) const {
  if (ReadWritersOf && ReadWritersOf->first == &Fn)
    return ReadWritersOf->second;
  ReadWriters Writers;
  for (const llvm::BasicBlock &Block : Fn)
    for (const llvm::Instruction &I : Block) {
      ReadWriter W{&I};
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I)) {
        if (const auto To = peelPointerOffset(Store->getPointerOperand())) {
          W.Base = To->first;
          W.Off = To->second;
          W.Bytes = llvmAccessSize(Store->getValueOperand()->getType());
        } else if (const auto *Local = llvm::dyn_cast<llvm::AllocaInst>(
                       Store->getPointerOperand()->stripPointerCasts())) {
          // A local at an offset that does not peel: any of its bytes.
          W.Base = Local;
          W.Off = 0;
          W.Bytes = 0;
        }
      } else if (const auto *Intrinsic =
                     llvm::dyn_cast<llvm::IntrinsicInst>(&I);
                 Intrinsic && (Intrinsic->isAssumeLikeIntrinsic() ||
                               Intrinsic->isLifetimeStartOrEnd())) {
        continue;
      } else if (llvm::isa<llvm::LoadInst>(I) || !I.mayWriteToMemory()) {
        // A volatile or atomic load orders memory but changes none of it.
        continue;
      }
      Writers.ByBlock[&Block].push_back(
          static_cast<unsigned>(Writers.All.size()));
      Writers.All.push_back(W);
    }
  ReadWritersOf.emplace(&Fn, std::move(Writers));
  return ReadWritersOf->second;
}

bool LLVMCWriter::readCrossesItsStore(const llvm::LoadInst &Load) const {
  if (const auto Known = ReadCrossesItsStore.find(&Load);
      Known != ReadCrossesItsStore.end())
    return Known->second;
  auto Decide = [&] {
    // Original-image reads can be volatile. Their captured value still
    // belongs to the read before an intervening write.
    if (Load.isAtomic() || !Load.getFunction())
      return false;
    const auto At = peelPointerOffset(Load.getPointerOperand());
    // A local's bytes have their own rule (slotReadAtUses).
    if (!At || llvm::isa<llvm::AllocaInst>(At->first->stripPointerCasts()))
      return false;
    const ReadWriters &Writers = functionWriters(*Load.getFunction());
    if (Writers.All.empty())
      return false;
    const uint64_t Bytes = llvmAccessSize(Load.getType());
    // An argument or a global the load reads through cannot point into one
    // of the function's locals: those exist only from its entry on.
    const bool FromOutside = llvm::isa<llvm::Argument, llvm::GlobalVariable>(
        At->first->stripPointerCasts());
    // The instruction that produced the pointer the load reads through.
    const auto *Defined =
        llvm::dyn_cast<llvm::Instruction>(At->first->stripPointerCasts());
    // Whether \p W may write a byte the load read.
    const auto MayWrite = [&](const ReadWriter &W) {
      if (!W.Base)
        return true;
      if (W.Base == At->first)
        return !Bytes || !W.Bytes || At->second - W.Off < W.Bytes ||
               W.Off - At->second < Bytes;
      const auto *Local = llvm::dyn_cast<llvm::AllocaInst>(W.Base);
      if (Local && (FromOutside ||
                    (Local != SyntheticFrame && !allocaAddressTaken(Local)) ||
                    (Defined && !localEscapesBefore(*Local, *Defined))))
        return false;
      // Two objects the program names apart do not overlap.
      return !(llvm::isa<llvm::GlobalVariable>(W.Base) &&
               llvm::isa<llvm::GlobalVariable>(At->first->stripPointerCasts()));
    };

    size_t Remaining = limits::backend::kLLVMCReadStoreCrossingWork;
    // Whether \p Value reads the member the load reads, through casts.
    const auto ReadsItToo = [&](const llvm::Value *Value) {
      while (llvm::isa<llvm::CastInst, llvm::FreezeInst>(Value))
        Value = llvm::cast<llvm::Instruction>(Value)->getOperand(0);
      if (llvm::isa<llvm::PHINode>(Value))
        return true;
      const auto *Read = llvm::dyn_cast<llvm::LoadInst>(Value);
      if (!Read || Read->getType() != Load.getType())
        return false;
      const auto From = peelPointerOffset(Read->getPointerOperand());
      return From && *From == *At;
    };
    // The statements that evaluate the read where it prints at its uses:
    // the users of its value, through the values computed from it. A PHI's
    // copy runs where its incoming block ends; a PHI whose every incoming
    // value reads the member prints as the read too
    // (markRedundantPhiCopies). A value stored to a local home prints again
    // where the home is read later in the block (allocaStoredValueBefore).
    llvm::SmallVector<const llvm::Instruction *, 16> Uses;
    llvm::SmallVector<const llvm::Instruction *, 16> Work{&Load};
    llvm::SmallPtrSet<const llvm::Instruction *, 16> Seen;
    while (!Work.empty()) {
      const llvm::Instruction *Value = Work.pop_back_val();
      for (const llvm::Use &Use : Value->uses()) {
        if (!Remaining--)
          return true;
        const auto *User = llvm::dyn_cast<llvm::Instruction>(Use.getUser());
        if (!User)
          return true;
        if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(User)) {
          Uses.push_back(Phi->getIncomingBlock(Use)->getTerminator());
          if (llvm::all_of(Phi->incoming_values(), ReadsItToo) &&
              Seen.insert(Phi).second)
            Work.push_back(Phi);
          continue;
        }
        Uses.push_back(User);
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User)) {
          const llvm::AllocaInst *Home =
              Store->getValueOperand() == Value
                  ? asAllocaPointer(Store->getPointerOperand())
                  : nullptr;
          if (!Home)
            continue;
          // The home of the read itself prints as the member wherever it is
          // read (isThisFieldValueHome, noteAllocaStore): that form has no
          // temporary to name.
          const llvm::Value *Kept = Value;
          while (llvm::isa<llvm::CastInst, llvm::FreezeInst>(Kept))
            Kept = llvm::cast<llvm::Instruction>(Kept)->getOperand(0);
          if (Kept == &Load)
            return false;
          for (const llvm::User *Reader : Home->users())
            if (const auto *Reload = llvm::dyn_cast<llvm::LoadInst>(Reader);
                Reload && Reload->getParent() == Store->getParent() &&
                Store->comesBefore(Reload) && Seen.insert(Reload).second)
              Work.push_back(Reload);
          continue;
        }
        if (User->getType()->isVoidTy() || User->isTerminator())
          continue;
        // A call, or anything else with an effect, is a statement where it
        // stands: the read is evaluated there, not where its result is used.
        if (User->mayHaveSideEffects())
          continue;
        if (Seen.insert(User).second)
          Work.push_back(User);
      }
    }

    // Blocks control enters after leaving the load's block without running
    // the load again: that block itself is entered at its start.
    const llvm::BasicBlock *Own = Load.getParent();
    using BlockSet = llvm::SmallPtrSet<const llvm::BasicBlock *, 32>;
    BlockSet AfterLoad;
    {
      llvm::SmallVector<const llvm::BasicBlock *, 16> Pending(
          llvm::succ_begin(Own), llvm::succ_end(Own));
      while (!Pending.empty()) {
        if (!Remaining--)
          return true;
        const llvm::BasicBlock *Block = Pending.pop_back_val();
        if (AfterLoad.insert(Block).second && Block != Own)
          Pending.append(llvm::succ_begin(Block), llvm::succ_end(Block));
      }
    }
    // Whether a writer that may change the read runs in \p Block after
    // \p From and before \p To (the block's start and end where null).
    const auto WritesIn = [&](const llvm::BasicBlock *Block,
                              const llvm::Instruction *From,
                              const llvm::Instruction *To) {
      const auto Found = Writers.ByBlock.find(Block);
      if (Found == Writers.ByBlock.end())
        return false;
      for (const unsigned Index : Found->second) {
        const ReadWriter &W = Writers.All[Index];
        if ((!From || From->comesBefore(W.Inst)) &&
            (!To || W.Inst->comesBefore(To)) && MayWrite(W))
          return true;
      }
      return false;
    };
    bool TailWrites = false, TailKnown = false;
    for (const llvm::Instruction *Use : Uses) {
      const llvm::BasicBlock *Where = Use->getParent();
      // Later in the load's block, past nothing but that block.
      if (Where == Own && Load.comesBefore(Use)) {
        if (WritesIn(Own, &Load, Use))
          return true;
        continue;
      }
      // A use control cannot reach after the load reads nothing it read.
      if (!AfterLoad.count(Where))
        continue;
      if (!TailKnown) {
        TailWrites = WritesIn(Own, &Load, nullptr);
        TailKnown = true;
      }
      if (TailWrites)
        return true;
      // The blocks between: those after the load that reach the use's block
      // without running the load again, the use's block among them when a
      // cycle that avoids the load returns to it.
      BlockSet Between;
      llvm::SmallVector<const llvm::BasicBlock *, 16> Pending(
          llvm::pred_begin(Where), llvm::pred_end(Where));
      while (!Pending.empty()) {
        if (!Remaining--)
          return true;
        const llvm::BasicBlock *Block = Pending.pop_back_val();
        if (Block == Own || !AfterLoad.count(Block) ||
            !Between.insert(Block).second)
          continue;
        Pending.append(llvm::pred_begin(Block), llvm::pred_end(Block));
      }
      for (const llvm::BasicBlock *Block : Between)
        if (Block != Where && WritesIn(Block, nullptr, nullptr))
          return true;
      if (WritesIn(Where, nullptr, Use))
        return true;
      if (Where != Own && Between.count(Where) && WritesIn(Where, Use, nullptr))
        return true;
    }
    return false;
  };
  return ReadCrossesItsStore[&Load] = Decide();
}

const LLVMCWriter::NamedFrameSlot &
LLVMCWriter::accessedSlot(uint64_t Off, const TypeRef &Type) const {
  NamedFrameSlot &Slot = FrameSlots[Off];
  if (!Slot.Name.empty())
    return Slot;
  const int64_t Disp = frameDisplacement(Off);
  auto Known = debugFrameVariable(Disp);
  if (Opts.FrameVariables)
    if (const auto Edit = Opts.FrameVariables->find(Disp);
        Edit != Opts.FrameVariables->end())
      Known = VariableSym{Edit->second.Name};
  Slot.Off = Off;
  Slot.Name = frameObjectName(Disp, Known ? llvm::StringRef(Known->Name) : "");
  Slot.Type = declarableType(Type);
  if (FrameRecord)
    Slot.MemberType = Slot.Type;
  return Slot;
}

namespace {
/// The class of an access of LLVM type \p Ty: a floating value's, a
/// pointer's or an integer's.
NdAccessClass accessClassOf(const llvm::Type *Ty) {
  if (!Ty)
    return NdAccessClass::Unknown;
  if (Ty->isFloatingPointTy())
    return NdAccessClass::Floating;
  if (Ty->isPointerTy())
    return NdAccessClass::Pointer;
  if (Ty->isIntegerTy())
    return NdAccessClass::Integer;
  return NdAccessClass::Unknown;
}

/// The type of an access of \p Class and \p Bytes to bytes that no member
/// names.
TypeRef viewType(NdAccessClass Class, uint16_t Bytes) {
  return Class == NdAccessClass::Floating ? NdType::makeFloat(Bytes)
                                          : NdType::makeInt(Bytes, false);
}

/// \p Object as an access of \p Class and \p Bytes reads or writes it. One
/// that moves a number's bits as an integer, or an integer's as a number, is
/// of a view of that type: C converts a value it assigns from one to the other.
LLVMCWriter::TypedAccess accessedAs(LLVMCWriter::TypedAccess Object,
                                    NdAccessClass Class, uint16_t Bytes) {
  const NdAccessClass Held =
      Object.Type ? Object.Type->accessClass() : NdAccessClass::Unknown;
  const bool ToNumber = Class == NdAccessClass::Floating;
  if (!Bytes || Class == NdAccessClass::Unknown ||
      Held == NdAccessClass::Unknown ||
      (Held == NdAccessClass::Floating) == ToNumber)
    return Object;
  const TypeRef View = viewType(Class, Bytes);
  return {"*(" + typeToC(View) + " *)&" + Object.Text, View,
          ToNumber ? std::string() : std::move(Object.Text)};
}
} // namespace

std::optional<std::string>
LLVMCWriter::storedNumber(const TypedAccess &Access,
                          const llvm::Value *Stored) {
  const auto *Bits = llvm::dyn_cast<llvm::ConstantInt>(Stored);
  if (Access.Number.empty() || !Bits || Bits->getBitWidth() > 64)
    return std::nullopt;
  const auto Number =
      cFloatConstant(Bits->getZExtValue(), Bits->getBitWidth() / 8);
  if (!Number)
    return std::nullopt;
  return Access.Number + " = " + *Number;
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::frameSlotAccess(const llvm::Value *Ptr, uint16_t AccessSize,
                             bool AddressOf, bool Synthesize, bool Overlay,
                             const llvm::Type *ValueType) const {
  auto Object = frameSlotObject(Ptr, AccessSize, AddressOf, Synthesize, Overlay,
                                ValueType);
  if (Object && !AddressOf)
    return accessedAs(std::move(*Object), accessClassOf(ValueType), AccessSize);
  return Object;
}

bool LLVMCWriter::holdsAlignment(const llvm::Value &Address, uint16_t Bytes,
                                 llvm::Align Stated) const {
  if (Stated.value() < Bytes)
    return false;
  const auto Place = peelPointerOffset(&Address);
  return !Place || Place->first != SyntheticFrame ||
         Analysis.RawFrameAllocas.count(SyntheticFrame) ||
         frameSlotAccess(&Address, Bytes, /*AddressOf=*/false).has_value();
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::frameSlotObject(const llvm::Value *Ptr, uint16_t AccessSize,
                             bool AddressOf, bool Synthesize, bool Overlay,
                             const llvm::Type *ValueType) const {
  if (!Ptr || !SyntheticFrame ||
      (Analysis.RawFrameAllocas.count(SyntheticFrame) && !FrameRecord))
    return std::nullopt;
  // An integer member cannot hold a floating-point, vector or pointer value
  // without converting it: such an access stays on the frame bytes.
  if (FrameRecord && !AddressOf && !(ValueType && ValueType->isIntegerTy()))
    return std::nullopt;
  const auto Peeled = peelPointerOffset(Ptr);
  if (!Peeled || Peeled->first != SyntheticFrame)
    return std::nullopt;
  const uint64_t Off = Peeled->second;
  if (FrameRecordBounds) {
    if (!FrameScalarWidths.count(Off))
      return std::nullopt;
    Synthesize = true;
  }
  if (!FrameRecord && FrameScalarWidths.count(Off))
    Synthesize = true;
  // Whether [Begin, Begin + Size) shares a byte with those an ambiguous
  // access covers from a raw location. A frame record's members lie where
  // the frame's bytes do, so there only the place a read through the pointer
  // starts at stays unnamed.
  auto RawTouches = [&](uint64_t Begin, uint64_t Size) {
    for (const auto &Location : Analysis.RawFrameLocations) {
      const auto &[Frame, Offset] = Location;
      if (Frame != SyntheticFrame || Offset < 0 ||
          (FrameRecord && !Analysis.RawFrameLocationsInRecord.count(Location)))
        continue;
      const uint64_t Raw = static_cast<uint64_t>(Offset);
      const auto Covered = Analysis.RawFrameExtents.find(Location);
      const uint64_t Extent =
          FrameRecord || Covered == Analysis.RawFrameExtents.end()
              ? 1
              : Covered->second;
      if (Raw >= Begin ? Raw - Begin < Size : Begin - Raw < Extent)
        return true;
    }
    return false;
  };
  // Projecting only one side of an ambiguous frame-pointer join to a named
  // local would separate its store from the later pointer read. Keep the
  // affected record in the original backing array.
  if (RawTouches(Off, 1))
    return std::nullopt;
  const int64_t Disp = frameDisplacement(Off);
  // Of a union's members of one width, the one the access is of.
  const NdAccessClass Class = accessClassOf(ValueType);
  // The bytes at \p Address, a multiple of \p Alignment, as the access reads
  // or writes them. A 16-byte view asks the alignment C gives its integer:
  // bytes that do not have it take a copy (writeRawMemoryCopy), as an optimized
  // store of the view may need it.
  const auto ViewOf = [&](const std::string &Address,
                          uint64_t Alignment) -> std::optional<TypedAccess> {
    if (c_memory::assumesAlignment(AccessSize) && Alignment < AccessSize)
      return std::nullopt;
    const TypeRef Type = viewType(Class, AccessSize);
    return TypedAccess{"*(" + typeToC(Type) + " *)" + Address, Type, {}};
  };

  auto Remember = [&](uint64_t SlotOff, const VariableSym &Var) {
    // A frame record member keeps the name, place and extent the body
    // already spells it with.
    if (FrameRecord) {
      const auto Known = FrameSlots.find(SlotOff);
      if (Known != FrameSlots.end() && !Known->second.Name.empty())
        return true;
      if (!frameRecordAdmits(SlotOff, Var.Type))
        return false;
    }
    NamedFrameSlot &Slot = FrameSlots[SlotOff];
    Slot.Off = SlotOff;
    Slot.Name =
        frameObjectName(frameDisplacement(SlotOff), Var.Name, Slot.Name);
    // A whole unit without the program's record definitions declares a
    // record incomplete, which no object or member access can use: a record,
    // or an array of them, is its bytes there. One function shown alone
    // keeps the record's name and members, as the record's definition comes
    // with the unit it is read beside.
    // A separate local is declared as such bytes with its type at hand.
    TypeRef Type = declarableType(Var.Type);
    if (FrameRecord && localRecordIsBytes(Type))
      Type =
          NdType::makeArray(NdType::makeInt(1, false), Type->Size, Type->Size);
    if (Type && (!Slot.Type || Type->FieldDisplayNames.size() >
                                   Slot.Type->FieldDisplayNames.size())) {
      Slot.Type = Type;
      Slot.DebugType = true;
    }
    if (FrameRecord)
      Slot.MemberType = Type;
    return true;
  };

  const NamedFrameSlot *Owner = nullptr;
  if (Opts.FrameVariables &&
      llvmc::syntheticFrameBaseOffset(
          *SyntheticFrame, SyntheticFrame->getModule()->getDataLayout()))
    if (const auto It = Opts.FrameVariables->find(Disp);
        It != Opts.FrameVariables->end()) {
      if (AccessSize && AccessSize != It->second.Type->Size)
        throw std::runtime_error(
            "The named stack slot has an incompatible access width in LLVM C");
      if (!Remember(Off, VariableSym{It->second.Name, It->second.Type}))
        throw std::runtime_error(
            "The named stack slot cannot preserve its storage identity");
      Owner = &FrameSlots[Off];
    }
  uint64_t Rel = 0;
  // What a callee gets is the object there, known by now, whatever another
  // scope of the function keeps in some of its bytes.
  auto Exact = Owner || inHandedObject(Off) ? std::optional<VariableSym>()
                                            : debugFrameVariable(Disp);
  // One of unknown extent is as long as the access to it.
  if (Exact && !Exact->Type) {
    Synthesize = true;
  } else if (Exact) {
    // What is described there is one object, whichever of its bytes an access
    // takes.
    if (!Remember(Off, *Exact))
      return std::nullopt;
    Owner = &FrameSlots[Off];
  }
  // An object that holds the access without a field naming it, a debug
  // symbol's or the record a callee's parameter says lies there: the access
  // stays a view of that object, never a local of its own.
  const NamedFrameSlot *Container = nullptr;
  uint64_t ContainerRel = 0;
  if (!Owner) {
    for (const auto &[SlotOff, Slot] : FrameSlots) {
      if (SlotOff > Off)
        continue;
      const uint64_t Candidate = Off - SlotOff;
      uint16_t Cover = Slot.Type && Slot.Type->Size ? Slot.Type->Size : 0;
      if (Slot.Type && Slot.Type->SourceName == "ArgList" && Cover < 16)
        Cover = 16;
      if (Cover && Candidate >= Cover)
        continue;
      // A member of a frame record holds what it was laid out with.
      if (FrameRecord && Candidate &&
          (!Slot.MemberType || Candidate >= Slot.MemberType->Size))
        continue;
      llvmc::completeDisplayRecord(Dbg, Slot.Type);
      // An array's display fields name its first element only. A frame record
      // names what its members hold itself.
      const bool Array = Slot.Type && Slot.Type->Kind == NdTypeKind::Array;
      const bool Hit =
          Candidate == 0 || FrameRecord ||
          (!Array && (argListStandardField(Slot.Type, Candidate, AccessSize) ||
                      (Slot.Type && Slot.Type->displayFieldPathAt(
                                        Candidate, AccessSize,
                                        /*EnterNestedAtZero=*/true,
                                        /*ArrayElements=*/false, Class))));
      if (!Hit) {
        if (Cover && !Slot.Name.empty() && !Container &&
            (Slot.DebugType ||
             (Slot.Type->Kind == NdTypeKind::Struct && !Slot.Type->IsEnum))) {
          Container = &Slot;
          ContainerRel = Candidate;
        }
        continue;
      }
      if (Owner && Owner->Off != SlotOff)
        return std::nullopt;
      Owner = &Slot;
      Rel = Candidate;
    }
  }
  if (!Owner && !Container && Dbg && FunctionEntry) {
    // What the analyst declares at a place stands for what is described there.
    const auto ObjectAt = [&](int64_t Begin) -> std::optional<VariableSym> {
      if (Opts.FrameVariables)
        if (const auto It = Opts.FrameVariables->find(Begin);
            It != Opts.FrameVariables->end())
          return VariableSym{It->second.Name, It->second.Type};
      return debugFrameVariable(Begin);
    };
    for (uint64_t Candidate = 1;
         Candidate <= ::neverd::limits::backend::kLLVMCExprWriterMaxInterior;
         ++Candidate) {
      if (Candidate > Off || Candidate >= frameBytesFrom(Off - Candidate))
        break;
      auto Var = ObjectAt(Disp - static_cast<int64_t>(Candidate));
      if (!Var)
        continue;
      llvmc::completeDisplayRecord(Dbg, Var->Type);
      if (!Var->Type || (Var->Type->Size && Candidate >= Var->Type->Size))
        continue;
      if (!FrameRecord &&
          (Var->Type->Kind == NdTypeKind::Array ||
           (!Var->Type->displayFieldPathAt(Candidate, AccessSize,
                                           /*EnterNestedAtZero=*/true,
                                           /*ArrayElements=*/false, Class) &&
            !(AccessSize == 0 &&
              Var->Type->displayFieldPathAt(Candidate, 0,
                                            /*EnterNestedAtZero=*/true,
                                            /*ArrayElements=*/false))))) {
        if (Var->Type->Size && Remember(Off - Candidate, *Var)) {
          Container = &FrameSlots[Off - Candidate];
          ContainerRel = Candidate;
        }
        break;
      }
      if (!Remember(Off - Candidate, *Var))
        return std::nullopt;
      Owner = &FrameSlots[Off - Candidate];
      Rel = Candidate;
      break;
    }
  }
  // The record a callee takes the address of names the bytes there.
  if (!Owner && !Container && FrameRecord && FrameBaseOffset != 0)
    if (const auto After = FrameArgumentRecords.upper_bound(Off);
        After != FrameArgumentRecords.begin()) {
      const auto &[Begin, Record] = *std::prev(After);
      if (Off - Begin < Record->Size && frameRecordAdmits(Begin, Record)) {
        Owner = &accessedSlot(Begin, Record);
        Rel = Off - Begin;
      }
    }
  // A record this unit declares as its bytes, as a callee's parameter types
  // a local (applyCallSlotType), names no member: an access inside it is a
  // view of its bytes, as one no member names is.
  if (Owner && Rel != 0 && !FrameRecord && localRecordIsBytes(Owner->Type)) {
    Container = Owner;
    ContainerRel = Rel;
    Owner = nullptr;
  }
  if (!Owner && Container) {
    // A frame record keeps such bytes raw; a separate local holds them.
    if (FrameRecord || Container->Name.empty())
      return std::nullopt;
    const std::string Bytes = "((char *)&" + Container->Name + " + " +
                              std::to_string(ContainerRel) + ")";
    TypedAccess Out;
    if (AddressOf) {
      Out.Text = Bytes;
      Out.Type = NdType::makePtr(NdType::makeInt(1, false));
      return Out;
    }
    if (AccessSize != 1 && AccessSize != 2 && AccessSize != 4 &&
        AccessSize != 8 && AccessSize != 16)
      return std::nullopt;
    return ViewOf(
        Bytes, llvm::MinAlign(localAlignment(Container->Type), ContainerRel));
  }
  if (!Owner && Synthesize && FrameBaseOffset != 0) {
    if (OverlappingFrameAccessOffsets.count(Off))
      return std::nullopt;
    // A slot stands apart from the frame's bytes only where no access runs
    // across its start: a wider store over it and the bytes below, as LLVM
    // merges the store of an alignment push's slot with a local's beside it,
    // writes both, and a separate local would never see it.
    if (llvm::any_of(FrameAccessExtents, [&](const auto &Extent) {
          return Extent.first < Off && Extent.second > Off;
        }))
      return std::nullopt;
    // An integer SIMD spill owns all sixteen bytes even when later reads
    // select only one word. Leaving its type unknown declares an eight-byte
    // local and truncates the store before that selection.
    uint16_t Width = AccessSize;
    if (!FrameRecord || FrameRecordBounds)
      if (auto It = FrameScalarWidths.find(Off); It != FrameScalarWidths.end())
        Width = It->second;
    const TypeRef SynType =
        Width && Width <= 16 ? NdType::makeInt(Width, false) : nullptr;
    if (const auto Known = FrameSlots.find(Off);
        FrameRecord &&
        (Known == FrameSlots.end() || Known->second.Name.empty()) &&
        !frameRecordAdmits(Off, SynType))
      return std::nullopt;
    Owner = &accessedSlot(Off, SynType);
    Rel = 0;
  }
  if (!Owner || Owner->Name.empty())
    return std::nullopt;
  const std::string OwnerText = slotText(*Owner);
  if (Opts.SourceMap && FunctionEntry && !FrameRecord && Rel == 0 &&
      Owner->Type && SourceVariableTypes::compatible(Owner->Type, AccessSize)) {
    SourceVariable Variable;
    Variable.Function = *FunctionEntry;
    Variable.Id = llvmc::sourceStorageId(Ptr, AccessSize);
    Variable.StackOffset = Disp;
    Variable.Name = Owner->Name;
    Variable.Bytes = AccessSize;
    Variable.Type = Owner->Type;
    if (!Variable.Id.empty())
      recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
  }
  // A frame record member names only its own bytes, as the type it was laid
  // out with: the whole member, a field or an element of it, its address, or a
  // narrower view of its start.
  if (FrameRecord) {
    const TypeRef Member =
        Owner->MemberType ? Owner->MemberType : NdType::makeInt(8, false);
    const uint64_t Extent = llvmc::frameMemberSize(Member);
    if (AccessSize > Extent || Rel > Extent - AccessSize)
      return std::nullopt;
    if (Rel != 0 || (AccessSize && !AddressOf))
      if (auto Field = frameRecordField(*Owner, Rel, AccessSize, AddressOf))
        return Field;
    if (Rel != 0 || !Extent)
      return std::nullopt;
    TypedAccess Out;
    if (AddressOf) {
      if (FrameRecordBounds) {
        Out.Text = frameRecordByteAddress(Off);
        Out.Type = NdType::makePtr(NdType::makeInt(1, false));
      } else {
        Out.Text = "&" + OwnerText;
        Out.Type = NdType::makePtr(Member);
      }
      return Out;
    }
    // The LLVM operation reads or writes an integer. A record of exactly
    // that width still needs a view of its bytes.
    if (Member->Kind == NdTypeKind::Int &&
        (AccessSize == 0 || AccessSize == Extent)) {
      Out.Text = OwnerText;
      Out.Type = Member;
      return Out;
    }
    if (AccessSize != 1 && AccessSize != 2 && AccessSize != 4 &&
        AccessSize != 8)
      return std::nullopt;
    return ViewOf("&" + OwnerText, llvmc::frameMemberAlignment(Member));
  }
  const uint64_t Alignment = localAlignment(Owner->Type);
  uint64_t Cover = Owner->Type && Owner->Type->Size ? Owner->Type->Size : 8;
  if (Owner->Type && Owner->Type->SourceName == "ArgList" && Cover < 16)
    Cover = 16;
  if (RawTouches(Owner->Off, Cover))
    return std::nullopt;
  if (AddressOf)
    FrameSlots[Owner->Off].AddressTaken = true;
  llvmc::completeDisplayRecord(Dbg, Owner->Type);
  if (Overlay)
    llvmc::completeDisplayRecord(Dbg, Owner->CallType);
  const TypeRef Display =
      Overlay && Owner->CallType ? Owner->CallType : Owner->Type;
  const bool ReinterpretRecord =
      Overlay && Owner->CallType && Owner->Type &&
      Display->Kind == NdTypeKind::Struct && !Display->IsEnum &&
      Owner->Type->Kind == NdTypeKind::Struct && !Owner->Type->IsEnum &&
      !Display->SourceName.empty() && !Owner->Type->SourceName.empty() &&
      cNamedTypeSpelling(Display->SourceName) !=
          cNamedTypeSpelling(Owner->Type->SourceName);
  const std::string ViewTag = ReinterpretRecord
                                  ? cNamedTypeSpelling(Display->SourceName)
                                  : std::string();
  auto FieldText = [&](llvm::StringRef Field) {
    if (ReinterpretRecord)
      return "((" + ViewTag + " *)&" + OwnerText + ")->" + Field.str();
    return OwnerText + "." + Field.str();
  };
  TypedAccess Out;
  if (Rel == 0) {
    if (AddressOf) {
      Out.Text = "&" + OwnerText;
      if (Owner->Type)
        Out.Type = NdType::makePtr(
            lacksTag(Owner->Type) ? NdType::makeInt(1, false) : Owner->Type);
      return Out;
    }
    // A short store updates the bytes at this address, not the complete
    // wider scalar. A memory view also preserves the target's byte order.
    if (AccessSize && Owner->Type &&
        Owner->Type->accessClass() != NdAccessClass::Unknown &&
        AccessSize < Owner->Type->Size) {
      if (!llvm::isPowerOf2_32(AccessSize))
        return std::nullopt;
      return ViewOf("&" + OwnerText, Alignment);
    }
    // A value access to an array, or to a record this unit declares as its
    // bytes, reads its leading bytes.
    if (Owner->Type && (Owner->Type->Kind == NdTypeKind::Array ||
                        localRecordIsBytes(Owner->Type))) {
      if (AccessSize != 1 && AccessSize != 2 && AccessSize != 4 &&
          AccessSize != 8 && AccessSize != 16)
        return std::nullopt;
      return ViewOf("&" + OwnerText, Alignment);
    }
    if (AccessSize && Owner->Type && Owner->Type->Size &&
        Owner->Type->Size < AccessSize &&
        (!Display || !Display->Size || Display->Size < AccessSize) &&
        (AccessSize == 2 || AccessSize == 4 || AccessSize == 8 ||
         AccessSize == 16)) {
      return ViewOf("&" + OwnerText, Alignment);
    }
    if (AccessSize && Display) {
      if (auto Field = Display->displayFieldPathAt(
              0, AccessSize, /*EnterNestedAtZero=*/true,
              /*ArrayElements=*/false, Class)) {
        if (auto Path = canonicalizeDisplayPath(*Field)) {
          Out.Text = FieldText(*Path);
          Out.Type = Display->displayFieldTypeAt(
              0, AccessSize, /*ArrayElements=*/false, Class);
          return Out;
        }
      }
    }
    // C assigns the whole member: one of another width takes the access's
    // bytes below.
    if (Overlay && Display && AccessSize && AccessSize < 16) {
      const TypeRef Member =
          Display->displayFieldTypeAt(0, 0, /*ArrayElements=*/false);
      if (auto Field = Display->displayFieldNameAt(0);
          Field && (!Member || !Member->Size || Member->Size == AccessSize)) {
        if (auto Path = canonicalizeDisplayPath(*Field)) {
          Out.Text = FieldText(*Path);
          Out.Type = Member;
          return Out;
        }
      }
    }
    if (const char *Std = argListStandardField(Display ? Display : Owner->Type,
                                               /*Rel=*/0, AccessSize)) {
      Out.Text = FieldText(Std);
      Out.Type = NdType::makeInt(8, false);
      return Out;
    }
    if (ReinterpretRecord && Display->Size == AccessSize) {
      Out.Text = "*((" + ViewTag + " *)&" + OwnerText + ")";
      Out.Type = Display;
      return Out;
    }
    // A narrow access to a named record is a partial memory operation, not
    // an assignment of the scalar to the whole record. Keep its exact width
    // when debug info does not identify a field of that width.
    if (Owner->Type && Owner->Type->Kind == NdTypeKind::Struct &&
        !Owner->Type->IsEnum && AccessSize && Owner->Type->Size > AccessSize) {
      if (AccessSize == 1 || AccessSize == 2 || AccessSize == 4 ||
          AccessSize == 8)
        return ViewOf("&" + OwnerText, Alignment);
      // A wider one, as a 16-byte store clearing the first two words of
      // Go's addrRanges, has no scalar of the record's alignment to view
      // it: its bytes are copied (writeRawMemoryCopy).
      return std::nullopt;
    }
    Out.Text = OwnerText;
    Out.Type = Owner->Type;
    return Out;
  }
  const bool EnterNested = !AddressOf;
  auto Field = Display
                   ? Display->displayFieldPathAt(Rel, AccessSize, EnterNested,
                                                 /*ArrayElements=*/false, Class)
                   : std::nullopt;
  if (!Field && AccessSize == 0 && Display)
    Field = Display->displayFieldPathAt(Rel, 0, EnterNested,
                                        /*ArrayElements=*/false);
  auto Path = Field ? canonicalizeDisplayPath(*Field) : std::nullopt;
  if (!Path && Owner->Type && Display.get() != Owner->Type.get()) {
    Field = Owner->Type->displayFieldPathAt(Rel, AccessSize, EnterNested,
                                            /*ArrayElements=*/false, Class);
    Path = Field ? canonicalizeDisplayPath(*Field) : std::nullopt;
    if (Path) {
      Out.Text = OwnerText + "." + *Path;
      Out.Type = Owner->Type->displayFieldTypeAt(
          Rel, AccessSize, /*ArrayElements=*/false, Class);
      if (AddressOf)
        Out.Text = "&" + Out.Text;
      return Out;
    }
  }
  if (!Path) {
    if (const char *Std = argListStandardField(Display ? Display : Owner->Type,
                                               Rel, AccessSize)) {
      Out.Text = FieldText(Std);
      Out.Type = Rel == 8 ? NdType::makePtr(NdType::makeInt(8))
                          : NdType::makeInt(8, false);
      if (AddressOf)
        Out.Text = "&" + Out.Text;
      return Out;
    }
    return std::nullopt;
  }
  Out.Text = FieldText(*Path);
  Out.Type = Display ? Display->displayFieldTypeAt(
                           Rel, AccessSize, /*ArrayElements=*/false, Class)
                     : nullptr;
  if (AddressOf)
    Out.Text = "&" + Out.Text;
  return Out;
}

uint64_t LLVMCWriter::localRecordBytesAlignment(const TypeRef &Type) const {
  const NdType *Element = Type.get();
  while (Element && Element->Kind == NdTypeKind::Array)
    Element = Element->ElemType.get();
  return Element && Element->Alignment ? Element->Alignment
                                       : kSyntheticStackAlignment;
}

uint64_t LLVMCWriter::localAlignment(const TypeRef &Type) const {
  if (!Type)
    return 8;
  if (localRecordIsBytes(Type))
    return localRecordBytesAlignment(Type);
  // The x86-64 ABI asks sixteen for a local array of as many bytes.
  if (Opts.TheArch == Arch::X64 && Type->Kind == NdTypeKind::Array &&
      Type->Size >= kSyntheticStackAlignment)
    return kSyntheticStackAlignment;
  return std::max<uint64_t>(llvmc::frameMemberAlignment(Type), 1);
}

/// The record \p Type is, or is an array of; null where it is neither.
static const TypeRef *recordOf(const TypeRef &Type) {
  const TypeRef *Element = &Type;
  while (*Element && (*Element)->Kind == NdTypeKind::Array)
    Element = &(*Element)->ElemType;
  return *Element && (*Element)->Kind == NdTypeKind::Struct &&
                 !(*Element)->IsEnum
             ? Element
             : nullptr;
}

bool LLVMCWriter::lacksTag(const TypeRef &Type) {
  const TypeRef *Record = recordOf(Type);
  return Record && (*Record)->SourceName.empty() &&
         !sourceComplexComponentBytes(*Record);
}

bool LLVMCWriter::localRecordIsBytes(const TypeRef &Type) const {
  return recordOf(Type) && Type->Size &&
         ((!Opts.RecordDefinitions && !OnlyFunction) || lacksTag(Type));
}

TypeRef LLVMCWriter::declarableType(const TypeRef &Type) {
  if (!Type || (Type->Kind != NdTypeKind::Array &&
                (Type->Kind != NdTypeKind::Ptr || hasCSpelling(Type))))
    return Type;
  const bool Array = Type->Kind == NdTypeKind::Array;
  const TypeRef &Held = Array ? Type->ElemType : Type->Pointee;
  const TypeRef Written = Array ? declarableType(Held) : NdType::makeVoid();
  if (Written == Held)
    return Type;
  auto Declared = std::make_shared<NdType>(*Type);
  (Array ? Declared->ElemType : Declared->Pointee) = Written;
  return Declared;
}

std::optional<std::pair<const llvm::Value *, uint64_t>>
LLVMCWriter::peelPointerOffset(const llvm::Value *V) const {
  if (auto It = Analysis.FramePointerLocations.find(V);
      It != Analysis.FramePointerLocations.end())
    return std::make_pair(It->second.first,
                          static_cast<uint64_t>(It->second.second));
  uint64_t Off = 0;
  llvm::SmallPtrSet<const llvm::Value *, 32> Seen;
  static thread_local int PeelDepth = 0;
  struct DepthGuard {
    int &D;
    explicit DepthGuard(int &D) : D(D) { ++D; }
    ~DepthGuard() { --D; }
  } Guard(PeelDepth);
  const bool Nested = PeelDepth > 1;
  while (V &&
         Seen.size() <
             ::neverd::limits::backend::
                 kLLVMCExprWriterLLVMCWriterPeelPointerOffsetSeenSizeLimit &&
         Seen.insert(V).second) {
    if (statedVariableType(V))
      break;
    if (const auto *I2P = llvm::dyn_cast<llvm::IntToPtrInst>(V)) {
      V = I2P->getOperand(0);
      continue;
    }
    if (const auto *P2I = llvm::dyn_cast<llvm::PtrToIntInst>(V)) {
      V = P2I->getOperand(0);
      continue;
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      V = Cast->getOperand(0);
      continue;
    }
    if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V)) {
      if (BO->getOpcode() == llvm::Instruction::Add ||
          BO->getOpcode() == llvm::Instruction::Or) {
        const llvm::Value *Base = BO->getOperand(0);
        const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(1));
        if (!CI) {
          CI = llvm::dyn_cast<llvm::ConstantInt>(Base);
          Base = BO->getOperand(1);
        }
        if (CI && CI->getValue().getActiveBits() <= 64 &&
            (BO->getOpcode() == llvm::Instruction::Add ||
             orCanPeelAsAdd(Base, CI))) {
          // A narrow address add uses modular source-width arithmetic. A
          // negative displacement (for example, a 32-bit stack push) must be
          // sign-extended while peeling it back to the host-width alloca;
          // zero extension would move the access several gigabytes away.
          Off += static_cast<uint64_t>(CI->getSExtValue());
          V = Base;
          continue;
        }
      }
      if (BO->getOpcode() == llvm::Instruction::Sub) {
        if (const auto *CI =
                llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(1))) {
          Off -= static_cast<uint64_t>(CI->getSExtValue());
          V = BO->getOperand(0);
          continue;
        }
      }
    }
    if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(V)) {
      llvm::APInt Acc(CurMod ? CurMod->getDataLayout().getIndexSizeInBits(
                                   GEP->getPointerAddressSpace())
                             : 64,
                      0);
      if (CurMod &&
          GEP->accumulateConstantOffset(CurMod->getDataLayout(), Acc) &&
          Acc.isSignedIntN(64)) {
        // A negative target-width displacement stays negative when the
        // synthetic frame offset uses the host-width unsigned carrier.
        Off += static_cast<uint64_t>(Acc.getSExtValue());
        V = GEP->getPointerOperand();
        continue;
      }
      if (GEP->getNumOperands() == 2) {
        if (const auto *CI =
                llvm::dyn_cast<llvm::ConstantInt>(GEP->getOperand(1))) {
          Off += static_cast<uint64_t>(CI->getSExtValue());
          V = GEP->getPointerOperand();
          continue;
        }
      }
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
      if (Slot) {
        // A typed record pointer (CNode* cursor) is the field base. Do not
        // walk through it to the bins load that defined it.
        if (isTypedRecordCursorSlot(Slot))
          break;
        // Nested peels come from isThisFieldAddress / isFrameFieldValueHome.
        // Calling those again here recurses on cursor `m_pNext` homes.
        if (!Nested) {
          // A loaded this-field pointer (`this->m_pData.p`) plus a
          // nonzero offset is a nested record access.  Walking through
          // it would add that offset onto `this`.
          if (Off != 0 && isThisFieldValueHome(Slot))
            break;
          if (Off != 0 && isFrameFieldValueHome(Slot))
            break;
        }
        if (const llvm::Value *Stored =
                allocaStoredValueBefore(LI, /*BoundExpansion=*/false);
            Stored && Stored != V) {
          V = Stored;
          continue;
        }
        if (ThisHomes.count(Slot) && DebugThisArg) {
          V = DebugThisArg;
          continue;
        }
      }
      if (Off != 0) {
        if (auto Text = ValueTexts.find(LI);
            Text != ValueTexts.end() && !Text->second.empty()) {
          if (auto Ty = ValueTypes.find(LI);
              Ty != ValueTypes.end() && Ty->second &&
              Ty->second->Kind == NdTypeKind::Ptr && Ty->second->Pointee &&
              Ty->second->Pointee->Kind == NdTypeKind::Struct)
            break;
        }
      }
    }
    break;
  }
  if (!V)
    return std::nullopt;
  return std::make_pair(V, Off);
}

TypeRef LLVMCWriter::typeOfValue(const llvm::Value *V) const {
  if (!V)
    return nullptr;
  if (TypeRef Type = statedVariableType(V))
    return Type;
  if (auto It = ValueTypes.find(V); It != ValueTypes.end())
    return It->second;
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand()))
      if (auto It = AllocaTypes.find(Slot); It != AllocaTypes.end())
        return It->second;
  }
  const auto Peeled = peelPointerOffset(V);
  if (!Peeled || Peeled->first != DebugThisArg || !DebugThisRecord)
    return nullptr;
  if (Peeled->second == 0 && DebugFn && !DebugFn->Params.empty())
    return DebugFn->Params[0].second;
  llvmc::completeDisplayRecord(Dbg, DebugThisRecord);
  return DebugThisRecord->displayFieldTypeAt(Peeled->second, 0,
                                             /*ArrayElements=*/false);
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::typedLoadAccess(const llvm::LoadInst &LI) const {
  auto Access = typedRecordAccess(
      LI.getPointerOperand(), llvmAccessSize(LI.getType()),
      /*EnterNestedAtZero=*/true, accessClassOf(LI.getType()));
  // C reads no array as one value, as a load of all a byte array's bytes
  // would: they read as the machine's value instead.
  if (Access && Access->Type && Access->Type->Kind == NdTypeKind::Array)
    return std::nullopt;
  return Access;
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::typedStoreAccess(const llvm::StoreInst &SI) const {
  const llvm::Type *Value = SI.getValueOperand()->getType();
  auto Access =
      typedRecordAccess(SI.getPointerOperand(), llvmAccessSize(Value),
                        /*EnterNestedAtZero=*/true, accessClassOf(Value),
                        /*Store=*/true);
  // Nor does C assign an array as one value.
  if (Access && Access->Type && Access->Type->Kind == NdTypeKind::Array)
    return std::nullopt;
  return Access;
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::addressedRecordMember(const llvm::Value *Ptr) const {
  // Computing an address alone need not touch an object. A plain GEP
  // and a pointer reconstructed from integer arithmetic can both wrap.
  // Keep the field view at a memory access or a call using that address.
  if (!Ptr->getType()->isPointerTy() || llvm::isa<llvm::Argument>(Ptr))
    return std::nullopt;
  const auto *Load =
      llvm::dyn_cast_or_null<llvm::LoadInst>(EmittingInstruction);
  const auto *Store =
      llvm::dyn_cast_or_null<llvm::StoreInst>(EmittingInstruction);
  const auto *Call =
      llvm::dyn_cast_or_null<llvm::CallBase>(EmittingInstruction);
  if ((!Load || Load->getPointerOperand() != Ptr) &&
      (!Store || Store->getPointerOperand() != Ptr) &&
      (!Call || Call->getCalledOperand() == Ptr))
    return std::nullopt;
  // Match the wider view first, keeping a nested record at its own start.
  if (auto Member = typedRecordAccess(Ptr, sizeof(uint64_t),
                                      /*EnterNestedAtZero=*/false))
    return Member;
  return typedRecordAccess(Ptr, sizeof(uint32_t), /*EnterNestedAtZero=*/false);
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::typedRecordAccess(const llvm::Value *Ptr, uint16_t AccessSize,
                               bool EnterNestedAtZero, NdAccessClass Class,
                               bool Store) const {
  if (!Ptr)
    return std::nullopt;
  const auto Peeled = peelPointerOffset(Ptr);
  if (!Peeled)
    return std::nullopt;
  TypeRef Rec;
  std::string BaseName;
  if (TypeRef Type = statedVariableType(Peeled->first);
      Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
      Type->Pointee->Kind == NdTypeKind::Struct && !Type->Pointee->IsEnum) {
    std::string Value;
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Peeled->first)) {
      if (imageDataVA(Load->getPointerOperand())) {
        if (const auto Name = ValNames.find(Load); Name != ValNames.end())
          Value = Name->second;
      } else if (const auto *Slot = asAllocaPointer(Load->getPointerOperand()))
        if (const auto Name = ValNames.find(Slot); Name != ValNames.end())
          Value = Name->second;
    }
    if (Value.empty()) {
      const auto Name = ValNames.find(Peeled->first);
      if (Name == ValNames.end())
        return std::nullopt;
      Value = Name->second;
    }
    Rec = Type->Pointee;
    // Keep the LLVM scalar carrier for arithmetic and PHI copies. Only the
    // typed memory view casts it, preserving byte offsets and access width.
    BaseName = "((" + declarationToC(Type, "") + ")(uintptr_t)" + Value + ")";
  } else if (Peeled->first == DebugThisArg && DebugThisRecord) {
    Rec = DebugThisRecord;
    auto Name = ValNames.find(DebugThisArg);
    if (Name == ValNames.end() || Name->second.empty())
      return std::nullopt;
    BaseName = Name->second;
  } else if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Peeled->first)) {
    const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
    if (Slot) {
      auto TyIt = AllocaTypes.find(Slot);
      if (TyIt == AllocaTypes.end() || !TyIt->second ||
          TyIt->second->Kind != NdTypeKind::Ptr || !TyIt->second->Pointee ||
          TyIt->second->Pointee->Kind != NdTypeKind::Struct ||
          TyIt->second->Pointee->SourceName.empty())
        return std::nullopt;
      Rec = TyIt->second->Pointee;
      if (isThisFieldValueHome(Slot) || isFrameFieldValueHome(Slot)) {
        if (auto Text = AllocaTexts.find(Slot);
            Text != AllocaTexts.end() && !Text->second.empty())
          BaseName = Text->second;
      }
      if (BaseName.empty()) {
        auto Name = ValNames.find(Slot);
        if (Name == ValNames.end() || Name->second.empty())
          return std::nullopt;
        BaseName = Name->second;
      }
    } else {
      auto TyIt = ValueTypes.find(LI);
      auto Text = ValueTexts.find(LI);
      if (TyIt == ValueTypes.end() || !TyIt->second ||
          TyIt->second->Kind != NdTypeKind::Ptr || !TyIt->second->Pointee ||
          TyIt->second->Pointee->Kind != NdTypeKind::Struct ||
          TyIt->second->Pointee->SourceName.empty())
        return std::nullopt;
      Rec = TyIt->second->Pointee;
      if (Text != ValueTexts.end() && !Text->second.empty()) {
        BaseName = Store ? writableDisplayBase(Text->second, TyIt->second)
                         : Text->second;
      } else {
        // A member read into its temporary (readCrossesItsStore). The
        // temporary keeps the scalar carrier; the typed view of what it
        // points to casts it, as a variable of a stated type is cast above.
        const auto Name = ValNames.find(LI);
        if (!readCrossesItsStore(*LI) || Name == ValNames.end() ||
            Name->second.empty())
          return std::nullopt;
        BaseName = "((" + declarationToC(TyIt->second, "") + ")(uintptr_t)" +
                   Name->second + ")";
      }
    }
  } else if (const auto *Arg = llvm::dyn_cast<llvm::Argument>(Peeled->first)) {
    // A parameter the signature types as a record's address, in a unit
    // that defines the program's records.
    const auto Type = ParamDebugTypes.find(Arg);
    const auto Name = ValNames.find(Arg);
    if (!Opts.RecordDefinitions || Opts.PreserveLLVMFunctionTypes ||
        Type == ParamDebugTypes.end() || !Type->second ||
        Type->second->Kind != NdTypeKind::Ptr || !Type->second->Pointee ||
        Type->second->Pointee->Kind != NdTypeKind::Struct ||
        Type->second->Pointee->IsEnum ||
        cNamedTypeSpelling(Type->second->Pointee->SourceName).empty() ||
        Name == ValNames.end() || Name->second.empty())
      return std::nullopt;
    Rec = Type->second->Pointee;
    BaseName = Name->second;
  } else
    return std::nullopt;
  llvmc::completeDisplayRecord(Dbg, Rec);
  auto Field =
      Rec->displayFieldPathAt(Peeled->second, AccessSize, EnterNestedAtZero,
                              /*ArrayElements=*/true, Class);
  if (!Field)
    return std::nullopt;
  auto Path = canonicalizeDisplayPath(*Field);
  if (!Path)
    return std::nullopt;
  TypedAccess Out;
  Out.Text = BaseName + "->" + *Path;
  Out.Type =
      Rec->displayFieldTypeAt(Peeled->second, AccessSize,
                              /*ArrayElements=*/true, Class, EnterNestedAtZero);
  // A value of a size is no whole record no member of which holds it, as a
  // union whose alternatives are all that wide is; the address of one is.
  if (EnterNestedAtZero && AccessSize && Out.Type &&
      Out.Type->Kind == NdTypeKind::Struct && !Out.Type->IsEnum &&
      !Out.Type->displayFieldPathAt(0, AccessSize, /*EnterNestedAtZero=*/true,
                                    /*ArrayElements=*/true, Class))
    return std::nullopt;
  if (Opts.EmitIncludes && Opts.RecordDefinitions) {
    if (AllowedAccessedRecords &&
        !AllowedAccessedRecords->count(Rec->SourceName))
      return std::nullopt;
    AccessedRecords.try_emplace(Rec->SourceName, Rec);
  }
  MemberRecords.insert(Rec->SourceName);
  return accessedAs(std::move(Out), Class, AccessSize);
}

namespace {
const llvm::Value *peelMulScale(
    const llvm::Value *V, uint64_t Scale,
    const std::function<const llvm::Value *(const llvm::LoadInst *)> &StoredOf,
    const std::function<const llvm::AllocaInst *(const llvm::Value *)> &AsSlot,
    const std::function<bool(const llvm::Value *)> &NormalizedBoolean) {
  if (!V || !Scale)
    return nullptr;
  std::set<const llvm::Value *> Seen;
  while (V &&
         Seen.size() < ::neverd::limits::backend::
                           kLLVMCExprWriterPeelMulScaleSeenSizeLimit &&
         Seen.insert(V).second) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (const llvm::Value *Inner = losslessIntegerView(
              Cast, NormalizedBoolean(Cast->getOperand(0)))) {
        V = Inner;
        continue;
      }
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Slot = AsSlot(LI->getPointerOperand())) {
        if (const llvm::Value *Stored = StoredOf(LI); Stored && Stored != V) {
          V = Stored;
          continue;
        }
      }
    }
    break;
  }
  const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V);
  if (!BO)
    return nullptr;
  if (BO->getOpcode() == llvm::Instruction::Mul) {
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(1)))
      if (CI->getZExtValue() == Scale)
        return BO->getOperand(0);
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(0)))
      if (CI->getZExtValue() == Scale)
        return BO->getOperand(1);
  }
  if (BO->getOpcode() == llvm::Instruction::Shl)
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(1)))
      if (CI->getZExtValue() < 64 && (1ull << CI->getZExtValue()) == Scale)
        return BO->getOperand(0);
  return nullptr;
}
} // namespace

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::typedIndexAccess(const llvm::Value *Ptr) {
  if (!Ptr)
    return std::nullopt;
  const llvm::Value *Addr = Ptr;
  std::set<const llvm::Value *> Seen;
  while (Addr &&
         Seen.size() <
             ::neverd::limits::backend::
                 kLLVMCExprWriterLLVMCWriterTypedIndexAccessSeenSizeLimit &&
         Seen.insert(Addr).second) {
    if (const auto *I2P = llvm::dyn_cast<llvm::IntToPtrInst>(Addr)) {
      Addr = I2P->getOperand(0);
      continue;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Addr)) {
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const auto *Stored =
                allocaStoredValueBefore(LI, /*BoundExpansion=*/false);
            Stored && Stored != Addr) {
          Addr = Stored;
          continue;
        }
      }
    }
    break;
  }
  const auto *Add = llvm::dyn_cast<llvm::BinaryOperator>(Addr);
  if (!Add || Add->getOpcode() != llvm::Instruction::Add)
    return std::nullopt;
  const llvm::Value *Base = nullptr;
  const llvm::Value *Index = nullptr;
  auto AsSlot = [this](const llvm::Value *V) { return asAllocaPointer(V); };
  auto StoredOf = [this](const llvm::LoadInst *LI) {
    return allocaStoredValueBefore(LI, /*BoundExpansion=*/false);
  };
  auto NormalizedBoolean = [this](const llvm::Value *V) {
    return isNormalizedBoolean(V);
  };
  if ((Index = peelMulScale(Add->getOperand(1), 8, StoredOf, AsSlot,
                            NormalizedBoolean)))
    Base = Add->getOperand(0);
  else if ((Index = peelMulScale(Add->getOperand(0), 8, StoredOf, AsSlot,
                                 NormalizedBoolean)))
    Base = Add->getOperand(1);
  if (!Base || !Index)
    return std::nullopt;
  TypeRef BaseTy = typeOfValue(Base);
  if (!BaseTy || BaseTy->Kind != NdTypeKind::Ptr || !BaseTy->Pointee ||
      BaseTy->Pointee->Kind != NdTypeKind::Ptr)
    return std::nullopt;
  TypeRef Elem = BaseTy->Pointee;
  if (!Elem->Pointee || Elem->Pointee->Kind != NdTypeKind::Struct ||
      Elem->Pointee->SourceName.empty())
    return std::nullopt;
  llvmc::completeDisplayRecord(Dbg, Elem);
  llvmc::completeDisplayRecord(Dbg, Elem->Pointee);
  std::string BaseName;
  if (auto Acc = typedRecordAccess(Base, 8))
    BaseName = Acc->Text;
  else if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Base)) {
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(LI->getPointerOperand())) {
      if (auto Text = AllocaTexts.find(Slot); Text != AllocaTexts.end())
        BaseName = Text->second;
      else if (auto Name = ValNames.find(Slot); Name != ValNames.end())
        BaseName = Name->second;
    }
  }
  if (BaseName.empty())
    return std::nullopt;
  std::string Idx = indexExprStr(Index);
  if (Idx.empty())
    return std::nullopt;
  TypedAccess Out;
  Out.Text = BaseName + "[" + Idx + "]";
  Out.Type = std::move(Elem);
  return Out;
}

std::string LLVMCWriter::indexExprStr(const llvm::Value *V) {
  if (!V)
    return {};
  if (auto Imm = foldImmediate(V))
    return *Imm;
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V))
      if (!Load->isSimple())
        return getName(Load);
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (const llvm::Value *Inner = peelIntegerView(Cast); Inner != Cast) {
        V = Inner;
        continue;
      }
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
            Stored && Stored != V) {
          V = Stored;
          continue;
        }
        if (auto Text = AllocaTexts.find(Slot);
            Text != AllocaTexts.end() && !Text->second.empty())
          return Text->second;
      }
    }
    break;
  }
  if (!V)
    return {};
  if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
    if (llvm::isa<llvm::TruncInst, llvm::ZExtInst, llvm::SExtInst>(Cast)) {
      const std::string Inner = indexExprStr(Cast->getOperand(0));
      if (!Inner.empty())
        return castStr(Cast->getOpcode(), Inner, Cast->getSrcTy(),
                       Cast->getDestTy());
    }
  }
  if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V)) {
    if (BO->getOpcode() == llvm::Instruction::URem ||
        BO->getOpcode() == llvm::Instruction::SRem) {
      const std::string LHS = indexExprStr(BO->getOperand(0));
      const std::string RHS = indexExprStr(BO->getOperand(1));
      if (!LHS.empty() && !RHS.empty()) {
        if (BO->getOpcode() == llvm::Instruction::URem) {
          const std::string Type = typeToCLLVM(BO->getType());
          return "((" + Type + ")(" + LHS + ") % (" + Type + ")(" + RHS + "))";
        }
        return "(" + signedIntegerOperand(BO->getOperand(0), LHS) + " % " +
               signedIntegerOperand(BO->getOperand(1), RHS) + ")";
      }
      // A composed remainder must contain both operands. Returning its own
      // local name here would turn its defining statement into x = x and
      // incorrectly classify it as a reprintable expression.
      return {};
    }
  }
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (auto Acc = typedLoadAccess(*LI); Acc && !readCrossesItsStore(*LI))
      return Acc->Text;
  }
  if (auto Acc = typedRecordAccess(V, 4))
    return Acc->Text;
  if (const auto *Arg = llvm::dyn_cast<llvm::Argument>(V)) {
    if (auto Name = ValNames.find(Arg); Name != ValNames.end())
      return Name->second;
    return "arg" + std::to_string(Arg->getArgNo());
  }
  if (const auto *I = llvm::dyn_cast<llvm::Instruction>(V)) {
    if (!Analysis.Inlinable.count(I)) {
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(I)) {
        // A load replaced by a frame member or a forwarded value has no
        // assigned temporary. Let ordinary operand rendering read it at
        // the remainder, not a second time after the slot may change.
        const auto Text = ValueTexts.find(LI);
        if (computedAllocaLoadIsForwarded(LI) ||
            Analysis.ForwardedLoads.count(LI) ||
            (Text != ValueTexts.end() && !Text->second.empty()))
          return {};
      }
      if (auto Name = ValNames.find(V); Name != ValNames.end())
        return Name->second;
    }
  }
  return {};
}

std::string LLVMCWriter::ultimateComposedText(const llvm::Value *V,
                                              TypeRef *Type) {
  const auto Field = [&](const TypeRef &Declared, const std::string &Text) {
    if (Type)
      *Type = Declared;
    return Text;
  };
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V))
      if (!Load->isSimple())
        return getName(Load);
    if (auto Text = ValueTexts.find(V);
        Text != ValueTexts.end() && !Text->second.empty())
      return Field(typeOfValue(V), Text->second);
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (auto Acc = typedLoadAccess(*LI))
        return Field(Acc->Type, Acc->Text);
      if (auto Acc = typedIndexAccess(LI->getPointerOperand()))
        return Field(Acc->Type, Acc->Text);
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V) {
        V = Stored;
        continue;
      }
    }
    if (isComposedRemValue(V))
      return indexExprStr(V);
    break;
  }
  return {};
}

const llvm::Value *LLVMCWriter::jleZeroCore(const llvm::BinaryOperator *BO) {
  if (!BO || BO->getOpcode() != llvm::Instruction::Or)
    return nullptr;
  const llvm::Value *LHS = peelIntegerView(BO->getOperand(0));
  const llvm::Value *RHS = peelIntegerView(BO->getOperand(1));
  const auto *LCmp = llvm::dyn_cast<llvm::ICmpInst>(LHS);
  const auto *RCmp = llvm::dyn_cast<llvm::ICmpInst>(RHS);
  if (!LCmp || !RCmp)
    return nullptr;
  auto zeroSide = [](const llvm::ICmpInst *Cmp) -> const llvm::Value * {
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(1));
        CI && CI->isZero())
      return Cmp->getOperand(0);
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(0));
        CI && CI->isZero())
      return Cmp->getOperand(1);
    return nullptr;
  };
  auto unwrapFlag = [&](const llvm::ICmpInst *Cmp) -> const llvm::ICmpInst * {
    if (Cmp->getPredicate() != llvm::CmpInst::ICMP_NE &&
        Cmp->getPredicate() != llvm::CmpInst::ICMP_EQ)
      return Cmp;
    const llvm::Value *Tested = zeroSide(Cmp);
    if (!Tested)
      return Cmp;
    if (const auto *Inner =
            llvm::dyn_cast<llvm::ICmpInst>(peelIntegerView(Tested)))
      // NE zero preserves a Boolean flag; EQ zero negates it. This matcher
      // recognizes the positive equality/sign disjunction only.
      return Cmp->getPredicate() == llvm::CmpInst::ICMP_NE ? Inner : nullptr;
    return Cmp;
  };
  const llvm::ICmpInst *Eq = nullptr;
  const llvm::ICmpInst *Slt = nullptr;
  auto Take = [&](const llvm::ICmpInst *Cmp) {
    Cmp = unwrapFlag(Cmp);
    if (!Cmp)
      return;
    if (Cmp->getPredicate() == llvm::CmpInst::ICMP_EQ)
      Eq = Cmp;
    else if (Cmp->getPredicate() == llvm::CmpInst::ICMP_SLT)
      Slt = Cmp;
  };
  Take(LCmp);
  Take(RCmp);
  if (!Eq || !Slt)
    return nullptr;
  auto core = [&](const llvm::Value *Val) -> const llvm::Value * {
    Val = peelIntegerView(Val);
    if (const auto *And = llvm::dyn_cast<llvm::BinaryOperator>(Val);
        And && And->getOpcode() == llvm::Instruction::And) {
      const llvm::Value *A = peelIntegerView(And->getOperand(0));
      const llvm::Value *B = peelIntegerView(And->getOperand(1));
      if (A && A == B)
        return A;
    }
    return Val;
  };
  const llvm::Value *L = zeroSide(Eq);
  const llvm::Value *R = zeroSide(Slt);
  if (!L || !R || Slt->getOperand(0) != R)
    return nullptr;
  const llvm::Value *Core = core(L);
  // A zero-extended Boolean is nonnegative in its comparison width, even
  // though interpreting its original i1 as signed makes true equal -1.
  // The compact signed comparison must keep both original operand widths.
  if (!Core || Core != core(R) || Core->getType() != L->getType() ||
      Core->getType() != R->getType())
    return nullptr;
  return Core;
}

std::optional<std::string>
LLVMCWriter::invertedRelationalText(const llvm::Value *V) {
  auto Text = invertedRelationalTextImpl(V);
  const auto *I = llvm::dyn_cast_or_null<llvm::Instruction>(V);
  if (Text && SourceRecorder && I)
    *Text = SourceRecorder->expression(*I, std::move(*Text));
  return Text;
}

std::optional<std::string>
LLVMCWriter::invertedRelationalTextImpl(const llvm::Value *V) {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V) {
        V = Stored;
        continue;
      }
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (const llvm::Value *Inner = peelIntegerView(Cast); Inner != Cast) {
        V = Inner;
        continue;
      }
    }
    if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V)) {
      if (BO->getOpcode() == llvm::Instruction::Or)
        if (const llvm::Value *Core = jleZeroCore(BO))
          return signedIntegerOperand(Core, valueStr(Core)) + " > 0";
      return std::nullopt;
    }
    if (const auto *ICmp = llvm::dyn_cast<llvm::ICmpInst>(V)) {
      const llvm::Value *LHS = ICmp->getOperand(0);
      const llvm::Value *RHS = ICmp->getOperand(1);
      const auto *RC = llvm::dyn_cast<llvm::ConstantInt>(RHS);
      const auto *LC = llvm::dyn_cast<llvm::ConstantInt>(LHS);
      const llvm::Value *Inner = nullptr;
      const bool Ne = ICmp->getPredicate() == llvm::CmpInst::ICMP_NE;
      const bool Eq = ICmp->getPredicate() == llvm::CmpInst::ICMP_EQ;
      if (RC && RC->isZero())
        Inner = LHS;
      else if (LC && LC->isZero())
        Inner = RHS;
      if (Inner && (Ne || Eq)) {
        if ((!ArgumentFlow.empty() && !testConstant(Inner, 0).empty()) ||
            (integerComparisonNeedsNormalization(Inner->getType()) &&
             !isNormalizedBoolean(Inner)))
          return icmpInlineText(*ICmp, /*Invert=*/true);
        const llvm::Value *Shown = peelIntegerView(Inner);
        if (!Shown)
          Shown = Inner;
        if (Ne) {
          V = Shown;
          continue;
        }
        return std::nullopt;
      }
      return icmpInlineText(*ICmp, /*Invert=*/true);
    }
    break;
  }
  return std::nullopt;
}

std::string LLVMCWriter::condStr(const llvm::Value *V) {
  auto Text = condStrImpl(V);
  const auto *I = llvm::dyn_cast_or_null<llvm::Instruction>(V);
  // Branch structuring can remove an outer Boolean negation. Leave its
  // delimiters outside the event so that private markers do not change the
  // ordinary simplification or get sliced by it.
  if (SourceRecorder && I && llvm::StringRef(Text).starts_with("!(") &&
      Text.back() == ')')
    return "!(" +
           SourceRecorder->expression(*I, Text.substr(2, Text.size() - 3)) +
           ")";
  return SourceRecorder && I ? SourceRecorder->expression(*I, std::move(Text))
                             : Text;
}

std::string LLVMCWriter::condStrImpl(const llvm::Value *V) {
  if (auto Text = scalarConditionText(V))
    return *Text;
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V) {
        V = Stored;
        continue;
      }
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (const llvm::Value *Inner = peelIntegerView(Cast); Inner != Cast) {
        V = Inner;
        continue;
      }
    }
    if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V)) {
      if (BO->getOpcode() == llvm::Instruction::Or ||
          BO->getOpcode() == llvm::Instruction::And) {
        const llvm::Value *LHS = peelIntegerView(BO->getOperand(0));
        const llvm::Value *RHS = peelIntegerView(BO->getOperand(1));
        if (BO->getOpcode() == llvm::Instruction::And) {
          auto NegatedCompare = [&](const llvm::Value *Value) {
            const auto *Outer = llvm::dyn_cast<llvm::ICmpInst>(Value);
            if (!Outer || Outer->getPredicate() != llvm::CmpInst::ICMP_EQ)
              return static_cast<const llvm::ICmpInst *>(nullptr);
            for (unsigned I = 0; I != 2; ++I)
              if (const auto *Zero =
                      llvm::dyn_cast<llvm::ConstantInt>(Outer->getOperand(I));
                  Zero && Zero->isZero() &&
                  isNormalizedBoolean(Outer->getOperand(1 - I)))
                return llvm::dyn_cast<llvm::ICmpInst>(
                    peelIntegerView(Outer->getOperand(1 - I)));
            return static_cast<const llvm::ICmpInst *>(nullptr);
          };
          const auto *Less = NegatedCompare(LHS);
          const auto *Equal = NegatedCompare(RHS);
          if (Less && Equal && Less->getPredicate() == llvm::CmpInst::ICMP_EQ)
            std::swap(Less, Equal);
          if (Less && Equal &&
              Less->getPredicate() == llvm::CmpInst::ICMP_ULT &&
              Equal->getPredicate() == llvm::CmpInst::ICMP_EQ &&
              Less->getOperand(0)->getType()->isIntegerTy()) {
            const auto *A = Less->getOperand(0);
            const auto *B = Less->getOperand(1);
            bool SameOperands =
                (Equal->getOperand(0) == A && Equal->getOperand(1) == B) ||
                (Equal->getOperand(0) == B && Equal->getOperand(1) == A);
            for (unsigned I = 0; I != 2; ++I) {
              const auto *Zero =
                  llvm::dyn_cast<llvm::ConstantInt>(Equal->getOperand(I));
              const auto *Sub = llvm::dyn_cast<llvm::BinaryOperator>(
                  Equal->getOperand(1 - I));
              if (Zero && Zero->isZero() && Sub &&
                  Sub->getOpcode() == llvm::Instruction::Sub &&
                  Sub->getType() == A->getType())
                SameOperands |=
                    (Sub->getOperand(0) == A && Sub->getOperand(1) == B) ||
                    (Sub->getOperand(0) == B && Sub->getOperand(1) == A);
            }
            // Only !ULT && !EQ over the same-width values proves UGT. In
            // particular, ULT && !EQ and mixed-width subtractions do not.
            if (SameOperands)
              return unsignedCompareOperand(A, valueStr(A)) + " > " +
                     unsignedCompareOperand(B, valueStr(B));
          }
        }
        // Keep the Boolean operands' actual polarity. Recognizing only the
        // underlying ULT and subtraction loses negations and can turn an
        // impossible conjunction into a greater-than comparison.
        if (BO->getOpcode() == llvm::Instruction::Or)
          if (const llvm::Value *Core = jleZeroCore(BO))
            return signedIntegerOperand(Core, valueStr(Core)) + " <= 0";
        if (llvm::isa<llvm::ICmpInst>(LHS) && llvm::isa<llvm::ICmpInst>(RHS)) {
          const char *Op =
              BO->getOpcode() == llvm::Instruction::Or ? " || " : " && ";
          auto Piece = [&](const llvm::Value *Val) {
            const auto *Cmp = llvm::cast<llvm::ICmpInst>(Val);
            if (Analysis.Inlinable.count(Cmp))
              return icmpInlineText(*Cmp);
            return valueStr(Val);
          };
          return Piece(LHS) + Op + Piece(RHS);
        }
      }
    }
    if (const auto *ICmp = llvm::dyn_cast<llvm::ICmpInst>(V)) {
      const llvm::Value *LHS = ICmp->getOperand(0);
      const llvm::Value *RHS = ICmp->getOperand(1);
      const auto *RC = llvm::dyn_cast<llvm::ConstantInt>(RHS);
      const auto *LC = llvm::dyn_cast<llvm::ConstantInt>(LHS);
      const llvm::Value *Inner = nullptr;
      const bool Ne = ICmp->getPredicate() == llvm::CmpInst::ICMP_NE;
      const bool Eq = ICmp->getPredicate() == llvm::CmpInst::ICMP_EQ;
      if (RC && RC->isZero())
        Inner = LHS;
      else if (LC && LC->isZero())
        Inner = RHS;
      if (Inner && (Ne || Eq)) {
        if ((!ArgumentFlow.empty() && !testConstant(Inner, 0).empty()) ||
            (integerComparisonNeedsNormalization(Inner->getType()) &&
             !isNormalizedBoolean(Inner)))
          return icmpInlineText(*ICmp);
        const llvm::Value *Shown = peelIntegerView(Inner);
        if (!Shown)
          Shown = Inner;
        if (Ne) {
          V = Shown;
          continue;
        }
        // Reuse the inverted condition owner before expanding a boolean
        // flag tree; the tree can contain repeated views of one call.
        if (auto Inverted = invertedRelationalText(Shown))
          return *Inverted;
        return "!(" + valueStr(Shown) + ")";
      }
      if (Analysis.Inlinable.count(ICmp))
        return icmpInlineText(*ICmp);
    }
    break;
  }
  return valueStr(V);
}

bool LLVMCWriter::isComposedRemValue(const llvm::Value *V) {
  if (!V)
    return false;
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (const llvm::Value *Inner = peelIntegerView(Cast); Inner != Cast) {
        V = Inner;
        continue;
      }
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V) {
        V = Stored;
        continue;
      }
    }
    break;
  }
  const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V);
  return BO &&
         (BO->getOpcode() == llvm::Instruction::URem ||
          BO->getOpcode() == llvm::Instruction::SRem) &&
         !indexExprStr(BO).empty();
}

std::string LLVMCWriter::indirectCalleeStr(const llvm::Value *Callee,
                                           bool MarkChain) {
  // Exact calls print the captured SSA operand, not a reconstructed vtable
  // expression. Do not mark its loads or observable stores as consumed by an
  // expression that this mode will never emit.
  if (!Callee || Opts.PreserveLLVMFunctionTypes)
    return {};
  std::vector<const llvm::Instruction *> Chain;
  auto Mark = [&](const llvm::Value *V) {
    if (const auto *I = llvm::dyn_cast<llvm::Instruction>(V))
      Chain.push_back(I);
    if (!V)
      return;
    for (const llvm::User *U : V->users()) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
      // A spill to a private home can be part of the chain. Publishing
      // the captured value to other memory is an observable use.
      if (SI && SI->isSimple() && SI->getValueOperand() == V)
        if (const auto *Home = asAllocaPointer(SI->getPointerOperand());
            Home && !allocaAddressTaken(Home))
          Chain.push_back(SI);
    }
  };
  std::set<const llvm::Value *> Seen;
  const llvm::Value *V = Callee;
  auto PeelCast = [&](const llvm::Value *Cur, bool HideCasts) {
    std::set<const llvm::Value *> CastSeen;
    while (Cur && CastSeen.insert(Cur).second) {
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Cur)) {
        // A pointer-sized load can still be narrowed or converted before
        // it supplies the table address or the call target.
        if (!Cast->isNoopCast(CurMod->getDataLayout()))
          break;
        if (HideCasts)
          Mark(Cur);
        Cur = Cast->getOperand(0);
        continue;
      }
      if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Cur)) {
        if (HideCasts)
          Mark(Cur);
        Cur = Fr->getOperand(0);
        continue;
      }
      break;
    }
    return Cur;
  };
  // Folding an instruction drops its statement, so only one that nothing
  // but the folded expression and the call reads may fold.
  auto ReadOnlyByTheFold = [&](const llvm::Instruction *I) {
    for (const llvm::User *U : I->users()) {
      const auto *Reader = llvm::dyn_cast<llvm::Instruction>(U);
      if (Reader && llvm::is_contained(Chain, Reader))
        continue;
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(U);
          Call && Call->getCalledOperand() == I)
        continue;
      return false;
    }
    return true;
  };
  auto ChainFolds = [&] {
    return llvm::all_of(Chain, [&](const llvm::Instruction *I) {
      return llvm::isa<llvm::StoreInst>(I) || ReadOnlyByTheFold(I);
    });
  };
  while (V && Seen.insert(V).second) {
    V = PeelCast(V, /*HideCasts=*/true);
    if (!V)
      return {};
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
            Stored && Stored != V && Seen.count(Stored) == 0) {
          Mark(LI);
          V = Stored;
          continue;
        }
      }
      break;
    }
    break;
  }
  const auto *SlotLI = llvm::dyn_cast<llvm::LoadInst>(V);
  if (!SlotLI)
    return {};
  const uint64_t PtrSize =
      Img ? Img->getPointerSize() : llvmAccessSize(Callee->getType());
  // Folding moves the dereference to the call. Both the method slot and
  // the table pointer must still hold the values read at their own loads.
  if (!SlotLI->isSimple() || llvmAccessSize(SlotLI->getType()) != PtrSize ||
      readCrossesItsStore(*SlotLI))
    return {};
  Mark(SlotLI);
  // A slot a typed record names prints as its member, which the call reads:
  // a UEFI protocol's SystemTable->ConOut->OutputString, t->boot->reset.
  if (const std::optional<TypedAccess> Member = typedLoadAccess(*SlotLI);
      Member && !Member->Text.empty() && Member->Type &&
      Member->Type->Kind == NdTypeKind::Ptr &&
      llvmAccessSize(SlotLI->getType()) == PtrSize) {
    // The member's address is the record's plus the slot's offset, which
    // the member names.
    const llvm::Value *Addr = PeelCast(SlotLI->getPointerOperand(),
                                       /*HideCasts=*/true);
    if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(Addr);
        BO && (BO->getOpcode() == llvm::Instruction::Add ||
               BO->getOpcode() == llvm::Instruction::Or))
      Mark(BO);
    if (!ChainFolds())
      return {};
    if (MarkChain)
      for (const llvm::Instruction *I : Chain)
        if (!MaterializedExpressions.count(I))
          Analysis.Inlinable.insert(I);
    std::string Text = "(" + Member->Text + ")";
    if (SourceRecorder && !MarkChain)
      for (const auto *I : Chain)
        Text = SourceRecorder->expression(*I, std::move(Text));
    return Text;
  }
  const llvm::Value *Addr = PeelCast(SlotLI->getPointerOperand(),
                                     /*HideCasts=*/true);
  const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(Addr);
  if (!BO || (BO->getOpcode() != llvm::Instruction::Add &&
              BO->getOpcode() != llvm::Instruction::Or)) {
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Addr)) {
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const llvm::Value *Stored = allocaStoredValueBefore(LI)) {
          Mark(LI);
          Addr = PeelCast(Stored, /*HideCasts=*/true);
        }
      }
    }
    BO = llvm::dyn_cast<llvm::BinaryOperator>(Addr);
  }
  uint64_t Off = 0;
  const llvm::Value *Vtbl = nullptr;
  // The folded slot uses addition. An OR denotes that offset only when
  // none of its set bits can already be set in the table address.
  if (BO && (BO->getOpcode() == llvm::Instruction::Add ||
             (BO->getOpcode() == llvm::Instruction::Or &&
              llvm::cast<llvm::PossiblyDisjointInst>(BO)->isDisjoint()))) {
    Mark(BO);
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(1))) {
      Off = CI->getZExtValue();
      Vtbl = BO->getOperand(0);
    } else if (const auto *CI =
                   llvm::dyn_cast<llvm::ConstantInt>(BO->getOperand(0))) {
      Off = CI->getZExtValue();
      Vtbl = BO->getOperand(1);
    }
    if (!Vtbl || Off == 0)
      return {};
    Vtbl = PeelCast(Vtbl, /*HideCasts=*/true);
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Vtbl)) {
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(LI->getPointerOperand()))
        if (const llvm::Value *Stored = allocaStoredValueBefore(LI); Stored) {
          Mark(LI);
          Vtbl = PeelCast(Stored, /*HideCasts=*/true);
        }
    }
  } else if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Addr)) {
    Mark(LI);
    Vtbl = LI;
    Off = 0;
  } else
    return {};
  const auto *VtblLI = llvm::dyn_cast<llvm::LoadInst>(Vtbl);
  // The two C pointer dereferences must read the original widths. A spilled
  // n32 GPR holds eight bytes, even when its low word carries a pointer.
  if (!VtblLI || !VtblLI->isSimple() ||
      llvmAccessSize(VtblLI->getType()) != PtrSize ||
      readCrossesItsStore(*VtblLI))
    return {};
  if (!ChainFolds())
    return {};
  // A table pointer that other code reads keeps its statement: the slot is
  // read from its variable.
  const size_t SlotPart = Chain.size();
  Mark(VtblLI);
  bool SharedTable = false;
  for (size_t I = SlotPart; I < Chain.size(); ++I)
    if (!llvm::isa<llvm::StoreInst>(Chain[I]) && !ReadOnlyByTheFold(Chain[I]))
      SharedTable = true;
  if (SharedTable)
    Chain.resize(SlotPart);
  const llvm::Value *Obj = PeelCast(VtblLI->getPointerOperand(),
                                    /*HideCasts=*/false);
  std::string ObjStr;
  bool TableText = false;
  if (SharedTable) {
    ObjStr = valueStr(VtblLI);
    TableText = true;
  } else if (const auto *ObjLI = llvm::dyn_cast<llvm::LoadInst>(Obj)) {
    if (auto Text = ValueTexts.find(ObjLI);
        Text != ValueTexts.end() && !Text->second.empty())
      ObjStr = Text->second;
    else if (const llvm::AllocaInst *Slot =
                 asAllocaPointer(ObjLI->getPointerOperand())) {
      if (auto Text = AllocaTexts.find(Slot);
          Text != AllocaTexts.end() && !Text->second.empty())
        ObjStr = Text->second;
      else if (auto Home = AllocaHomeValues.find(Slot);
               Home != AllocaHomeValues.end() && Home->second)
        ObjStr = valueStr(Home->second);
    }
    if (ObjStr.empty())
      if (auto Acc = typedLoadAccess(*ObjLI);
          Acc && !readCrossesItsStore(*ObjLI))
        ObjStr = Acc->Text;
  }
  // The member at the object's address is what the address holds: the
  // table pointer itself, which the slot's address is read from directly.
  if (ObjStr.empty())
    if (auto Acc = typedRecordAccess(Obj, PtrSize)) {
      ObjStr = Acc->Text;
      TableText = true;
    }
  if (ObjStr.empty()) {
    if (auto Text = ValueTexts.find(Obj);
        Text != ValueTexts.end() && !Text->second.empty())
      ObjStr = Text->second;
    else
      ObjStr = valueStr(Obj);
  }
  if (ObjStr.empty())
    return {};
  if (MarkChain)
    for (const llvm::Instruction *I : Chain)
      if (!MaterializedExpressions.count(I))
        Analysis.Inlinable.insert(I);
  // The slot's offset reads in its natural base, as other numbers do.
  const std::string Slot =
      Off <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
          ? integerConstantText(llvm::APInt(64, Off))
          : std::to_string(Off);
  std::string Text;
  if (TableText)
    Text = Off == 0
               ? "(*(void **)(" + ObjStr + "))"
               : "(*(void **)((uintptr_t)(" + ObjStr + ") + " + Slot + "))";
  else
    Text = Off == 0 ? "(**(void ***)(" + ObjStr + "))"
                    : "(*(void **)((uintptr_t)(*(void **)(" + ObjStr + ")) + " +
                          Slot + "))";
  if (SourceRecorder && !MarkChain)
    for (const auto *I : Chain)
      Text = SourceRecorder->expression(*I, std::move(Text));
  return Text;
}

std::optional<unsigned>
LLVMCWriter::typedSlotParamCount(const llvm::CallBase &Call) const {
  if (Call.getCalledFunction() || Opts.PreserveLLVMFunctionTypes ||
      Call.hasFnAttr(LLVMStatedArguments))
    return std::nullopt;
  const llvm::Value *Callee = Call.getCalledOperand();
  while (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Callee))
    Callee = Cast->getOperand(0);
  const auto *SlotLI = llvm::dyn_cast<llvm::LoadInst>(Callee);
  if (!SlotLI)
    return std::nullopt;
  const std::optional<TypedAccess> Member = typedLoadAccess(*SlotLI);
  if (!Member || !Member->Type || Member->Type->Kind != NdTypeKind::Ptr ||
      !Member->Type->Pointee ||
      Member->Type->Pointee->Kind != NdTypeKind::Func ||
      Member->Type->Pointee->ParamTypes.empty())
    return std::nullopt;
  const NdType &Function = *Member->Type->Pointee;
  const uint16_t RegisterBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
  llvm::SmallVector<bool, 8> Floating;
  for (const llvm::Use &Argument : Call.args())
    Floating.push_back(!Argument->getType()->isIntOrPtrTy());
  if (Function.FunctionVariadic ||
      !passesParametersInTurn(Function, RegisterBytes, Floating))
    return std::nullopt;
  return static_cast<unsigned>(Function.ParamTypes.size());
}

void LLVMCWriter::markIndirectCalleeChains(llvm::Function &Fn) {
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst))
        (void)indirectCalleeStr(CB->getCalledOperand(), /*MarkChain=*/true);
}

std::string LLVMCWriter::memberAsAccessed(const llvm::LoadInst &Load,
                                          std::string Text,
                                          const TypeRef &Member) const {
  // Only a unit that defines the program's records gives its members their
  // declared types.
  if (!Opts.RecordDefinitions || !Member)
    return Text;
  llvm::Type *Type = Load.getType();
  if ((Member->Kind == NdTypeKind::Ptr && Type->isIntegerTy()) ||
      (Member->Kind == NdTypeKind::Int && Type->isPointerTy()))
    return "((" + typeToCLLVM(Type) + ")(uintptr_t)(" + Text + "))";
  // A record read whole gives its bits.
  if (Member->Kind == NdTypeKind::Struct && !Member->IsEnum &&
      Type->isSingleValueType())
    return "__builtin_bit_cast(" + typeToCLLVM(Type) + ", " + Text + ")";
  return Text;
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::copiedRecord(const llvm::Value &Stored,
                          llvm::StringRef Text) const {
  const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Stored);
  if (!Load)
    return std::nullopt;
  std::string Storage;
  const llvm::StringRef Printed =
      SourceRecorder ? SourceRecorder->plain(Text, Storage) : Text;
  const uint16_t Bytes = llvmAccessSize(Load->getType());
  auto Read = frameSlotAccess(Load->getPointerOperand(), Bytes,
                              /*AddressOf=*/false, /*Synthesize=*/false,
                              /*Overlay=*/false, Load->getType());
  if (!Read || !Read->Type || Read->Type->Kind != NdTypeKind::Struct ||
      Read->Type->IsEnum || Read->Type->Size != Bytes ||
      memberAsAccessed(*Load, Read->Text, Read->Type) != Printed)
    return std::nullopt;
  return Read;
}

std::string LLVMCWriter::castTypeOf(const TypedAccess &Object) {
  // The unit's definition also qualifies what a function's parameters point
  // to, which the type here does not say, and C takes a pointer to no other
  // function type.
  const bool ToFunction = Object.Type && Object.Type->Kind == NdTypeKind::Ptr &&
                          Object.Type->Pointee &&
                          Object.Type->Pointee->Kind == NdTypeKind::Func;
  return !ToFunction && hasCSpelling(Object.Type)
             ? typeToC(Object.Type)
             : "__typeof__(" + Object.Text + ")";
}

std::string LLVMCWriter::storedInRecord(const TypedAccess &Object,
                                        const llvm::Value &Stored,
                                        std::string Text) const {
  const NdType *Record = Object.Type.get();
  if (!Record || Record->Kind != NdTypeKind::Struct || Record->IsEnum ||
      !Stored.getType()->isSingleValueType() ||
      Record->Size != llvmAccessSize(Stored.getType()))
    return Text;
  const std::string Type = Record->SourceName.empty()
                               ? "__typeof__(" + Object.Text + ")"
                               : cNamedTypeSpelling(Record->SourceName);
  if (const auto Copied = copiedRecord(Stored, Text))
    return cNamedTypeSpelling(Copied->Type->SourceName) == Type
               ? Copied->Text
               : "*((" + Type + " *)&" + Copied->Text + ")";
  return "__builtin_bit_cast(" + Type + ", (" + typeToCLLVM(Stored.getType()) +
         ")(" + Text + "))";
}

std::string LLVMCWriter::bitCastSourceStr(const llvm::Value *V) {
  std::string Text = valueStr(V);
  // A scalar spelled as a subscript may be a vector element: its own type's
  // cast makes it the value rather than the lvalue Clang misreads.  A
  // constant spelled as a literal has the literal's C type, an int for 0,
  // whose size __builtin_bit_cast compares with its destination's: an
  // operand optimization folds to a constant (Go's `cvtsi2sd` of a zeroed
  // register), or to undef or poison, which print as 0, takes its own type
  // the same way.
  const bool Subscript = !Text.empty() && Text.back() == ']';
  if ((Subscript || llvm::isa<llvm::ConstantData>(V)) &&
      !V->getType()->isVectorTy() && !V->getType()->isAggregateType())
    Text = "(" + typeToCLLVM(V->getType()) + ")(" + Text + ")";
  return Text;
}

std::string LLVMCWriter::unknownValueText(llvm::StringRef Reason) const {
  std::optional<va_t> Address;
  if (SourceAddresses)
    Address = SourceAddresses->lookup(EmittingInstruction);
  if (!Address && SourceAddresses && VectorGatherConsumer)
    Address = SourceAddresses->lookup(VectorGatherConsumer);
  return "(__builtin_trap(), 0 /* " + Reason.str() +
         (Address ? " at 0x" + llvm::utohexstr(*Address)
                  : " (source address unavailable)") +
         " */)";
}

// Missing state is expressed as a trapping comma expression. Its zero
// operand does not make it a C null pointer constant, including when a
// named inttoptr was elided with the unavailable input.
static std::string typedUnknownValue(const llvm::Value *V, std::string Text) {
  if (V->getType()->isPointerTy())
    return "(void *)(uintptr_t)" + Text;
  if (V->getType()->isIntegerTy(64))
    return "(uint64_t)" + Text;
  return Text;
}

std::string LLVMCWriter::deferredValueText(const llvm::Value *V) {
  if (ReadingDeferredPayload || deferredValueAvailable(V))
    return getName(V);
  const auto Missing =
      typedUnknownValue(V, unknownValueText("no recovered machine state"));
  // A transport of a missing word only clears its flag. It has no
  // payload, even for the untaken arm of a C conditional. Keep the
  // carrier type when a larger expression observes that word.
  if (isDeferredUnknownInput(V))
    return "((" + typeToCLLVM(V->getType()) + ")" + Missing + ")";
  return "(" + DeferredUnknownFlags.at(V) + " ? " + getName(V) + " : " +
         Missing + ")";
}

std::string LLVMCWriter::accessPointerStr(const llvm::Value *Address) {
  // A literal null operand lets the C compiler drop even a release store
  // or ignore the result of an acquire load. Preserve the address without
  // changing the ordering, qualifying the target or affecting null data.
  if (llvm::isa<llvm::ConstantPointerNull>(Address) &&
      Address->getType()->getPointerAddressSpace() == 0)
    return c_memory::ZeroAddress.str();
  return valueStr(Address);
}

std::string LLVMCWriter::valueStr(const llvm::Value *V, bool *PointerSpelling) {
  if (PointerSpelling)
    *PointerSpelling = false;
  // Missing state none of whose observed bits it decides is not read
  // (collectObservedKnownBits).
  const auto Observed = ObservedKnownBits.find(V);
  const auto KnownValue = [&] {
    return "((" + typeToCLLVM(V->getType()) + ")" +
           valueStr(llvm::ConstantInt::get(V->getType(), Observed->second)) +
           ")";
  };
  if (DeferredUnknownFlags.count(V)) {
    if (Observed == ObservedKnownBits.end())
      return deferredValueText(V);
    if (ReadingDeferredPayload || deferredValueAvailable(V))
      return getName(V);
    return KnownValue();
  }
  if (llvm_source_unknown::isValue(V)) {
    const auto *Call = llvm::cast<llvm::CallInst>(V);
    if (Call->arg_empty()) {
      if (Observed != ObservedKnownBits.end())
        return KnownValue();
      return typedUnknownValue(V,
                               unknownValueText("no recovered machine state"));
    }
    if (Opts.PrecallMemory != Win64PrecallMemory::None &&
        Call->getFunction() != OnlyFunction)
      throw std::invalid_argument(
          "original_call_state cannot bind another function's stack");
    const auto *Site =
        llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(0));
    const auto *Slot =
        llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(1));
    if ((Site && Site->getZExtValue() == InvalidVA) ||
        (Slot && !Win64CallStackInput::validOffset(Slot->getZExtValue())))
      throw std::runtime_error("invalid original Win64 CALL stack coordinate");
    if (Site && Slot)
      return win64CallStackInputText(
          {Site->getZExtValue(), uint32_t(Slot->getZExtValue())},
          Opts.PrecallMemory);
    return win64CallStackInputText(valueStr(Call->getArgOperand(0)),
                                   valueStr(Call->getArgOperand(1)),
                                   Opts.PrecallMemory);
  }
  // A copy of missing machine state has no statement of its own. Printed
  // inline, copies of it spell the missing value; one of them printed by its
  // name names a variable nothing assigns, so the copy that reads it is the
  // missing state its reader observes. A copy of LLVM undef keeps undef's
  // own contract.
  if (const auto *Copy = llvm::dyn_cast<llvm::Instruction>(V);
      Copy && OmittedUnknowns.count(Copy) && Copy->getNumOperands() == 1 &&
      llvm::isa<llvm::CastInst, llvm::FreezeInst>(Copy)) {
    bool Named = !Analysis.Inlinable.count(Copy);
    const llvm::Value *Root = Copy->getOperand(0);
    while (const auto *Inner = llvm::dyn_cast<llvm::Instruction>(Root))
      if (Inner->getNumOperands() == 1 &&
          llvm::isa<llvm::CastInst, llvm::FreezeInst>(Inner)) {
        Named |= !Analysis.Inlinable.count(Inner);
        Root = Inner->getOperand(0);
      } else {
        break;
      }
    // A scalar bitcast normally reads its memcpy temporary. When the copy
    // is omitted, spell undef's zero refinement in the destination type.
    if (isFloatingPointBitcast(*Copy) && llvm::isa<llvm::UndefValue>(Root))
      return "((" + typeToCLLVM(Copy->getType()) + ")0)";
    const auto *Call = llvm::dyn_cast<llvm::CallInst>(Root);
    const bool Missing =
        Call && Call->arg_empty() && llvm_source_unknown::isValue(Call);
    if (Named && (Missing || isCallClobberValue(Root)))
      return typedUnknownValue(
          V, unknownValueText(Missing ? "no recovered machine state"
                                      : "no recovered semantics"));
  }
  if (UnassignedCallResults.count(V))
    return "((" + typeToCLLVM(V->getType()) + ")0)";
  // A frame read store forwarding proved reads one stored value reads that
  // value: forwarding drops the frame's stores, so its slot holds nothing.
  if (const auto Fwd = Analysis.ForwardedLoads.find(V);
      Fwd != Analysis.ForwardedLoads.end() && Fwd->second && Fwd->second != V)
    return valueStr(Fwd->second, PointerSpelling);
  // A parameter the signature types as a pointer is the integer the code
  // computes with.
  if (const auto *Arg = llvm::dyn_cast<llvm::Argument>(V);
      Arg && PointerParams.count(Arg))
    if (auto Name = ValNames.find(Arg); Name != ValNames.end())
      return "((" + typeToCLLVM(Arg->getType()) + ")(uintptr_t)" +
             Name->second + ")";
  // A numeric occurrence has no pointer identity merely because its bits
  // coincide with readable image bytes. Pointer constants and source call
  // contracts carry that interpretation explicitly.
  if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(V))
    return constStr(CI, PointerSpelling);
  if (UseScalarExpressionTypes)
    if (auto Text = scalarExpressionText(V))
      return *Text;
  if (MaterializedExpressions.count(V)) {
    if (PointerSpelling)
      *PointerSpelling = V->getType()->isPointerTy();
    return getName(V);
  }
  auto AddressText = [&](std::string Text) {
    if (PointerSpelling)
      *PointerSpelling = true;
    return Text;
  };
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V))
    if (!Load->isSimple())
      return getName(Load);
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (auto It = SelectUseText.find(LI); It != SelectUseText.end())
      return It->second;
  }
  if (isCallClobberValue(V))
    return typedUnknownValue(V, unknownValueText("no recovered semantics"));
  if (llvm::isa<llvm::FreezeInst>(V))
    return getName(V);
  if (auto Imm = foldImmediate(V)) {
    // An address that names a string spells its literal, a pointer.
    const llvm::StringRef Text = *Imm;
    if (Text.starts_with("\"") || Text.starts_with("L\"") ||
        Text.starts_with("u\"") || Text.starts_with("U\"") ||
        Text.starts_with("u8\""))
      return AddressText(*Imm);
    return *Imm;
  }
  // A scalar FP bitcast is materialized with a byte copy. Display provenance
  // may name its integer input, but that name cannot replace the float value.
  if (const auto *Inst = llvm::dyn_cast<llvm::Instruction>(V);
      Inst && isFloatingPointBitcast(*Inst))
    return getName(V);
  if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V);
      Cast &&
      llvm::isa<llvm::TruncInst, llvm::ZExtInst, llvm::SExtInst>(Cast)) {
    if (const llvm::Value *Inner =
            losslessIntegerView(Cast, isNormalizedBoolean(Cast->getOperand(0)));
        Inner && Inner->getType() == Cast->getType())
      return valueStr(Inner, PointerSpelling);
    // Typed/composed display names can describe the operand, but cannot
    // replace a width-changing value. Keep materialized casts single-use
    // here so an inlined producer is not evaluated again for every use.
    return Analysis.Inlinable.count(Cast) ? renderInline(*Cast) : getName(Cast);
  }
  if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(V))
    if (std::string Addr = ctorThisAddress(*CB); !Addr.empty())
      return AddressText(std::move(Addr));
  // An owned image mirror keeps its complete storage and pointer identity.
  // A string-looking prefix at an interior address cannot replace that
  // object: a later access may read bytes beyond the first terminator.
  if (auto VA = declaredImageDataVA(V))
    if (auto Lit = stringLiteralAt(Img, Dbg, *VA, /*AllowEmpty=*/true,
                                   Relocations, &SymbolSizes)) {
      if (!isImageDataAddress(*VA) ||
          SymbolSizes.identifiesLiteral(*Img, Dbg, *VA))
        return AddressText(*Lit);
      if (llvm::isa<llvm::Constant>(V) &&
          (V->getType()->isPointerTy() ||
           V->getType()->isIntegerTy(Img->getPointerSize() * 8))) {
        if (auto Storage = imageTextAddress(*VA))
          return AddressText(*Storage);
        if (V->getType()->isPointerTy())
          return AddressText("&" + namedImageObject(*VA));
      }
    }
  if (!llvm::isa<llvm::LoadInst>(V)) {
    if (auto Acc = frameSlotAccess(V, 0, /*AddressOf=*/true))
      return AddressText(Acc->Text);
    if (auto Acc = frameSlotAccess(V, 8, /*AddressOf=*/true))
      return AddressText(Acc->Text);
    if (auto Acc = addressedRecordMember(V)) {
      // A member inherits the qualifiers of its record. An indirect
      // call takes the opaque pointer in its LLVM signature. Convert
      // only that address, leaving the record view intact for reads.
      const auto *Call =
          llvm::dyn_cast_or_null<llvm::CallBase>(EmittingInstruction);
      if (Call && Call->isIndirectCall() &&
          V->getType()->getPointerAddressSpace() == 0 &&
          llvm::is_contained(Call->args(), V)) {
        const auto Base = peelPointerOffset(V);
        if (TypeRef View = Base ? typeOfValue(Base->first) : nullptr;
            View && View->Kind == NdTypeKind::Ptr &&
            (View->DisplayPointeeConst || View->DisplayPointeeVolatile))
          return AddressText("(void *)&" + Acc->Text);
      }
      return AddressText("&" + Acc->Text);
    }
  }
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    // A slot that memory may change before a use is read where the load is,
    // into its temporary.
    if (slotReadAtUses(*LI))
      if (auto Acc = frameSlotAccess(LI->getPointerOperand(),
                                     llvmAccessSize(LI->getType()),
                                     /*AddressOf=*/false, /*Synthesize=*/false,
                                     /*Overlay=*/false, LI->getType())) {
        std::string Read = memberAsAccessed(*LI, Acc->Text, Acc->Type);
        return SourceRecorder ? SourceRecorder->expression(*LI, Read) : Read;
      }
    if (auto Acc = frameSlotAccess(LI, 0, /*AddressOf=*/true))
      return AddressText(Acc->Text);
  }
  if (const auto Peeled = peelPointerOffset(V)) {
    if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(Peeled->first)) {
      const auto *Arr = llvm::dyn_cast<llvm::ArrayType>(AI->getAllocatedType());
      if (Arr && Arr->getElementType()->isIntegerTy(8) &&
          Peeled->second <= Arr->getNumElements()) {
        // Integer arithmetic can temporarily leave the frame's allocation.
        // Only an in-object or one-past address admits C pointer arithmetic;
        // other offsets retain their original modular integer expression.
        const std::string Name = getName(const_cast<llvm::AllocaInst *>(AI));
        const uint64_t Begin = AI == SyntheticFrame && FrameRecordBounds
                                   ? FrameRecordBounds->first
                                   : 0;
        const int64_t Signed =
            static_cast<int64_t>(Peeled->second) - static_cast<int64_t>(Begin);
        if (Signed == 0)
          return AddressText("&" + Name);
        if (Signed > 0)
          return AddressText("((char*)&" + Name + " + " +
                             std::to_string(Signed) + ")");
        return AddressText("((char*)&" + Name + " - " +
                           std::to_string(-Signed) + ")");
      }
    }
  }
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
        Slot && isTypedRecordCursorSlot(Slot)) {
      if (isThisFieldValueHome(Slot) || !cursorSlotIsObserved(Slot)) {
        if (auto Text = AllocaTexts.find(Slot);
            Text != AllocaTexts.end() && !Text->second.empty())
          return Text->second;
        if (auto Text = ValueTexts.find(LI);
            Text != ValueTexts.end() && !Text->second.empty())
          return Text->second;
      }
      if (cursorSlotIsObserved(Slot) && !isThisFieldValueHome(Slot)) {
        if (auto Name = ValNames.find(Slot); Name != ValNames.end())
          return Name->second;
        return getName(Slot);
      }
    }
  }
  if (const auto *StoredLoad = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (!typedLoadAccess(*StoredLoad)) {
      const llvm::AllocaInst *CursorHome = nullptr;
      unsigned Stores = 0;
      for (const llvm::User *U : StoredLoad->users()) {
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
        if (!SI || SI->getValueOperand() != StoredLoad)
          continue;
        const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
        if (!Slot || !isTypedRecordCursorSlot(Slot) ||
            !cursorSlotIsObserved(Slot))
          continue;
        CursorHome = Slot;
        ++Stores;
      }
      if (Stores == 1 && CursorHome) {
        if (auto Name = ValNames.find(CursorHome); Name != ValNames.end())
          return Name->second;
        return getName(CursorHome);
      }
    }
  }
  // A value that prints as a member some load reads has that load's type, not
  // the member's.
  const auto AsRead = [&](std::string Text) {
    const llvm::LoadInst *Read = reprintedRead(V);
    if (!Read || ValueTexts.find(Read)->second != Text)
      return Text;
    const auto Member = ValueTypes.find(Read);
    return Member == ValueTypes.end()
               ? Text
               : memberAsAccessed(*Read, std::move(Text), Member->second);
  };
  if (auto Text = ValueTexts.find(V);
      Text != ValueTexts.end() && !Text->second.empty()) {
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V);
    // Cached field/index spellings still evaluate the original memory load.
    // A cached variable name does not: never attribute that reference as an
    // emitted memory operation.
    if (SourceRecorder && LI) {
      auto Access = typedLoadAccess(*LI);
      if (!Access)
        Access = typedIndexAccess(LI->getPointerOperand());
      if (Access && Access->Text == Text->second)
        return SourceRecorder->expression(*LI, AsRead(Text->second));
    }
    // A PHI whose incoming values all read one member prints as that read
    // (markRedundantPhiCopies), which evaluates memory as each load does: the
    // reference is where the PHI's own machine operations are emitted.  An
    // optimizer that replaces a load by such a PHI leaves the load's origin
    // on it.
    if (SourceRecorder)
      if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(V);
          Phi && llvm::any_of(Phi->incoming_values(), [&](const llvm::Use &In) {
            const auto *Read =
                llvm::dyn_cast<llvm::LoadInst>(In->stripPointerCasts());
            const auto Cached = Read ? ValueTexts.find(Read) : ValueTexts.end();
            return Cached != ValueTexts.end() && Cached->second == Text->second;
          }))
        return SourceRecorder->expression(*Phi, AsRead(Text->second));
    return AsRead(Text->second);
  }
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (auto Acc = typedLoadAccess(*LI)) {
      std::string Read = memberAsAccessed(*LI, Acc->Text, Acc->Type);
      return SourceRecorder ? SourceRecorder->expression(*LI, Read) : Read;
    }
  }
  if (std::string Text = composedReprintText(V); !Text.empty())
    return AsRead(std::move(Text));
  if (const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(V)) {
    if (BO->getOpcode() == llvm::Instruction::URem ||
        BO->getOpcode() == llvm::Instruction::SRem) {
      if (std::string Rem = indexExprStr(BO); !Rem.empty())
        return Rem;
    }
  }
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(LI->getPointerOperand())) {
      if (Slot == PhiTailSlot && PhiTailIncoming)
        return valueStr(PhiTailIncoming, PointerSpelling);
      if (joinFieldDefaultText(Slot))
        return getName(const_cast<llvm::AllocaInst *>(Slot));
      if (isJoinCallArgAlloca(Slot) && Slot != PhiTailSlot)
        return getName(Slot);
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != V) {
        if (auto Imm = foldImmediate(Stored))
          return *Imm;
        return valueStr(Stored, PointerSpelling);
      }
    }
  }
  auto Fwd = Analysis.ForwardedLoads.find(V);
  if (Fwd != Analysis.ForwardedLoads.end())
    return valueStr(Fwd->second, PointerSpelling);
  if (auto *EV = llvm::dyn_cast<llvm::ExtractValueInst>(V)) {
    auto It = Analysis.IntrinsicStructNames.find(EV->getAggregateOperand());
    if (It != Analysis.IntrinsicStructNames.end())
      return It->second + "[" + std::to_string(EV->getIndices()[0]) + "]";
  }
  if (Analysis.Inlinable.count(V)) {
    if (const auto *Insert = llvm::dyn_cast<llvm::InsertElementInst>(V);
        Insert && VectorGathers.count(Insert)) {
      llvm::SaveAndRestore<const llvm::Instruction *> Consumer(
          VectorGatherConsumer,
          VectorGatherConsumer ? VectorGatherConsumer : EmittingInstruction);
      return renderInline(*Insert);
    }
    // A shared producer can be emitted on several arms. Render it in
    // its own context so that caching remains independent of the caller
    // and repeated diamonds still share their expansion.
    llvm::SaveAndRestore<const llvm::SelectInst *> Scope(EmittingSelect);
    if (EmittingSelect && !V->hasOneUse())
      EmittingSelect = nullptr;
    if (!VectorGatherConsumer && !EmittingSelect)
      if (auto It = InlineCache.find(V); It != InlineCache.end())
        return It->second;
    auto *Inst = llvm::dyn_cast<llvm::Instruction>(V);
    if (Inst) {
      auto Expr = renderInline(*Inst);
      if (!VectorGatherConsumer && !EmittingSelect)
        InlineCache[V] = Expr;
      return Expr;
    }
  }
  if (auto *C = llvm::dyn_cast<llvm::Constant>(V))
    return constStr(C, PointerSpelling);
  if (const llvm::AllocaInst *Slot = llvm::dyn_cast<llvm::AllocaInst>(V))
    return AddressText("&" + getName(Slot));
  return getName(V);
}

std::string LLVMCWriter::globalNameStr(const llvm::GlobalValue *Global) {
  if (std::string Name = globalIdentifier(*Global); !Name.empty())
    return Name;
  return Global->hasName() ? resolveNdDataName(Global->getName())
                           : getName(Global);
}

std::string
LLVMCWriter::globalIdentifier(const llvm::GlobalValue &Global) const {
  if (const auto *Function = llvm::dyn_cast<llvm::Function>(&Global))
    return functionIdentifier(*Function);
  if (const auto *Variable = llvm::dyn_cast<llvm::GlobalVariable>(&Global)) {
    if (const auto It = ExternalDataIdentifiers.find(Variable);
        It != ExternalDataIdentifiers.end())
      return It->second;
    if (const auto It = CallableImportIdentifiers.find(Variable);
        It != CallableImportIdentifiers.end())
      return It->second;
  }
  std::string Name = Global.getName().str();
  if (Name.empty() || parseNdDataSymbol(Name))
    return {};
  // External symbols keep their C names, including meaningful underscores.
  if (Global.isDeclaration())
    return canonicalizeCProjectionIdentifier(cNameOfGlobal(Name, true),
                                             "nd_symbol");
  if (Name[0] == '_')
    Name.erase(0, 1);
  for (char &Character : Name)
    if (!std::isalnum(static_cast<unsigned char>(Character)) &&
        Character != '_')
      Character = '_';
  if (Name.empty() || std::isdigit(static_cast<unsigned char>(Name[0])))
    Name = "g_" + Name;
  return Name;
}

std::string LLVMCWriter::blockLabel(const llvm::BasicBlock *BB) {
  auto It = BlockLabels.find(BB);
  if (It != BlockLabels.end())
    return It->second;
  std::string Label;
  if (BB->hasName()) {
    std::string Raw = BB->getName().str();
    Label = "L_";
    for (char Ch : Raw) {
      if (std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_')
        Label += Ch;
      else
        Label += '_';
    }
  } else {
    Label = "L_" + std::to_string(BlockLabels.size());
  }
  BlockLabels[BB] = Label;
  return Label;
}

std::string LLVMCWriter::binopStr(unsigned Opcode, const std::string &LHS,
                                  const std::string &RHS, llvm::Type *Ty,
                                  const llvm::Value *Right) {
  auto Unsigned = [&](const std::string &Text) {
    const std::string Cast = "(" + typeToCLLVM(Ty) + ")";
    // Keep an existing cast at the operation's width. A generic unsigned
    // cast would truncate i64/i128 before division, remainder, or shifting.
    return Text.starts_with(Cast) ? Text : Cast + "(" + Text + ")";
  };
  auto ShiftCount = [&]() {
    const unsigned Width = Ty->getIntegerBitWidth();
    uint64_t Constant = 0;
    if (!llvm::StringRef(RHS).getAsInteger(0, Constant) && Constant < Width)
      return RHS;
    // Wide constants are printed as several limbs, so their C spelling
    // need not be a literal. Check all bits before narrowing the count.
    if (const auto *C = llvm::dyn_cast_or_null<llvm::ConstantInt>(Right);
        C && C->getValue().ult(Width))
      return std::to_string(C->getZExtValue());
    // Oversized LLVM shifts produce poison. A bounded count is one stable
    // refinement of that value, allowing an enclosing freeze to materialize
    // it without first executing undefined C. Both operands are read once.
    return "(" + Unsigned(RHS) + " % " + std::to_string(Width) + ")";
  };
  // Half arithmetic can use excess precision on hosts without native FP16.
  // An explicit cast publishes the rounding boundary even when a producer is
  // inlined into another operation; FP_CONTRACT alone does not do this.
  auto Floating = [&](const char *Operator) {
    std::string Text = LHS + Operator + RHS;
    return Ty->isHalfTy() || Ty->isBFloatTy()
               ? "(" + typeToCLLVM(Ty) + ")(" + Text + ")"
               : Text;
  };
  auto Modular = [&](const char *Operator) {
    std::string Text = LHS + Operator + RHS;
    // Bits outside a rounded C carrier's LLVM width do not belong to the
    // result. Normalize carries, borrows and sign bits of negative constants.
    if (Ty->isIntegerTy() && !Ty->isIntegerTy(1)) {
      const unsigned Width = Ty->getIntegerBitWidth();
      if (Width != signedIntegerCarrierWidth(Width))
        return castStr(llvm::Instruction::Trunc, Text, Ty, Ty);
    }
    return Text;
  };
  switch (Opcode) {
  case llvm::Instruction::FAdd:
    return Floating(" + ");
  case llvm::Instruction::FSub:
    return Floating(" - ");
  case llvm::Instruction::FMul:
    return Floating(" * ");
  case llvm::Instruction::FDiv:
    return Floating(" / ");
  case llvm::Instruction::Add:
    // Spell a negative displacement as subtraction only when the operand
    // is the bare literal and its magnitude still fits the signed carrier.
    if (Ty->isIntegerTy(32) || Ty->isIntegerTy(64))
      if (const auto *C = llvm::dyn_cast_or_null<llvm::ConstantInt>(Right);
          C && C->getType() == Ty && C->isNegative() &&
          !C->getValue().isMinSignedValue() &&
          RHS == integerConstantText(C->getValue()))
        return LHS + " - " + integerConstantText(-C->getValue());
    return Modular(" + ");
  case llvm::Instruction::Sub:
    return Modular(" - ");
  case llvm::Instruction::Mul:
    // A full u16 product can overflow C's signed integer promotion even
    // though the LLVM bitvector multiplication is defined.
    if (Ty->isIntegerTy()) {
      const std::string Carrier =
          Ty->getIntegerBitWidth() < 32 ? "uint32_t" : typeToCLLVM(Ty);
      const std::string Product =
          "(" + Carrier + ")(" + LHS + ") * (" + Carrier + ")(" + RHS + ")";
      return castStr(llvm::Instruction::Trunc, Product, Ty, Ty);
    }
    return LHS + " * " + RHS;
  case llvm::Instruction::UDiv:
    return Unsigned(LHS) + " / " + Unsigned(RHS);
  case llvm::Instruction::SDiv:
    return castStr(llvm::Instruction::Trunc,
                   signedIntegerOperand(Ty, LHS) + " / " +
                       signedIntegerOperand(Ty, RHS),
                   Ty, Ty);
  case llvm::Instruction::URem:
    return Unsigned(LHS) + " % " + Unsigned(RHS);
  case llvm::Instruction::SRem:
    return castStr(llvm::Instruction::Trunc,
                   signedIntegerOperand(Ty, LHS) + " % " +
                       signedIntegerOperand(Ty, RHS),
                   Ty, Ty);
  case llvm::Instruction::FRem:
    return LHS + " % " + RHS;
  case llvm::Instruction::Shl:
    return castStr(llvm::Instruction::Trunc,
                   Unsigned(LHS) + " << " + ShiftCount(), Ty, Ty);
  case llvm::Instruction::LShr:
    return Unsigned(LHS) + " >> " + ShiftCount();
  case llvm::Instruction::AShr:
    // LLVM integers have no declared signedness. The C carrier is unsigned,
    // so reconstruct the source-width sign before either assigned or inline
    // arithmetic shifts (including narrow operands promoted by C).
    // Restore an unsigned, width-normalized bitvector result as well: direct
    // odd-width returns must not leak sign-extension bits, and following
    // wrapping arithmetic must not inherit C signed-overflow behavior.
    return castStr(llvm::Instruction::Trunc,
                   signedIntegerOperand(Ty, LHS) + " >> " + ShiftCount(), Ty,
                   Ty);
  case llvm::Instruction::And:
    return Modular(" & ");
  case llvm::Instruction::Or:
    return Modular(" | ");
  case llvm::Instruction::Xor:
    return Modular(" ^ ");
  default:
    return LHS + " /* no recovered operator at 0x0 */ " + RHS;
  }
}

std::string LLVMCWriter::integerPointerOperandStr(const llvm::Value *Operand,
                                                  const llvm::CallBase *Call,
                                                  unsigned ArgIdx) {
  if (!Operand)
    return {};
  bool PointerSpelling = false;
  std::string Text = Call ? callArgStr(Operand, *Call, ArgIdx, &PointerSpelling)
                          : valueStr(Operand, &PointerSpelling);
  if (!Operand->getType()->isIntegerTy() || !PointerSpelling)
    return Text;
  // The pointer-offset printer may return `&frame` for an integer IR value.
  // Convert that actual pointer spelling, not merely pointer provenance: an
  // already widened integer must not be truncated back through uintptr_t.
  return "(" + typeToCLLVM(Operand->getType()) + ")(uintptr_t)(" + Text + ")";
}

std::optional<std::string>
LLVMCWriter::targetPointerMaskIdentity(const llvm::BinaryOperator &Op) {
  if (Op.getOpcode() != llvm::Instruction::And || !Op.getType()->isIntegerTy())
    return std::nullopt;
  const unsigned Width = Op.getType()->getIntegerBitWidth();
  const unsigned PointerWidth = getTargetRegInfo(Opts.TheArch).PointerSize * 8;
  if (!PointerWidth || Width <= PointerWidth || Width > 64)
    return std::nullopt;
  const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(Op.getOperand(1));
  const llvm::Value *Base = Op.getOperand(0);
  if (!Mask) {
    Mask = llvm::dyn_cast<llvm::ConstantInt>(Base);
    Base = Op.getOperand(1);
  }
  if (!Mask ||
      Mask->getValue() != llvm::APInt::getLowBitsSet(Width, PointerWidth))
    return std::nullopt;
  const auto *Cast = llvm::dyn_cast<llvm::Operator>(Base);
  if (!Cast || Cast->getOpcode() != llvm::Instruction::PtrToInt ||
      !Cast->getOperand(0)->getType()->isPointerTy())
    return std::nullopt;
  // The target-width mask is an identity on its pointer. A generated C
  // pointer may occupy high host bits, so reapplying the numeric mask would
  // truncate a valid host address before the matching inttoptr.
  return "(" + typeToCLLVM(Op.getType()) + ")(uintptr_t)(" +
         valueStr(Cast->getOperand(0)) + ")";
}

std::optional<std::string>
LLVMCWriter::lowBitsMaskCast(const llvm::BinaryOperator &Op) {
  if (Op.getOpcode() != llvm::Instruction::And || !Op.getType()->isIntegerTy())
    return std::nullopt;
  const unsigned Width = Op.getType()->getIntegerBitWidth();
  if (Width != 16 && Width != 32 && Width != 64)
    return std::nullopt;
  const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(Op.getOperand(1));
  const llvm::Value *Base = Op.getOperand(0);
  if (!Mask) {
    Mask = llvm::dyn_cast<llvm::ConstantInt>(Base);
    Base = Op.getOperand(1);
  }
  if (!Mask || llvm::isa<llvm::Constant>(Base))
    return std::nullopt;
  for (unsigned Bits : {8U, 16U, 32U}) {
    if (Bits >= Width ||
        Mask->getValue() != llvm::APInt::getLowBitsSet(Width, Bits))
      continue;
    // With a target data layout InstCombine canonicalizes zext(trunc X) to
    // this mask. C states the same bits as the cast through the narrow
    // unsigned carrier that castStr prints for zext(trunc X). The operand
    // text is not inspected, so source-map delimiters cannot change it.
    return "(" + typeToCLLVM(Op.getType()) + ")((" +
           typeToCLLVM(llvm::IntegerType::get(Op.getContext(), Bits)) + ")(" +
           integerPointerOperandStr(Base) + "))";
  }
  return std::nullopt;
}

std::string LLVMCWriter::castStr(unsigned Opcode, const std::string &Src,
                                 llvm::Type *SrcTy, llvm::Type *DstTy) {
  const std::string Dst = typeToCLLVM(DstTy);
  const unsigned SrcWidth =
      SrcTy->isIntegerTy() ? SrcTy->getIntegerBitWidth() : 0;
  const unsigned DstWidth =
      DstTy->isIntegerTy() ? DstTy->getIntegerBitWidth() : 0;
  if (SrcWidth > limits::kMaxCSourceIntegerBytes * 8 ||
      DstWidth > limits::kMaxCSourceIntegerBytes * 8)
    throw std::runtime_error(
        "LLVMC integer cast exceeds " +
        std::to_string(limits::kMaxCSourceIntegerBytes * 8) + "-bit carrier");

  auto Cast = [](const std::string &Type, const std::string &Text) {
    return "(" + Type + ")(" + Text + ")";
  };
  auto Normalize = [&](const std::string &Text, llvm::Type *Type) {
    const unsigned Width = Type->getIntegerBitWidth();
    const std::string Carrier = typeToCLLVM(Type);
    std::string Result = Cast(Carrier, Text);
    const std::string Prefix = "(" + Carrier + ")";
    if (Text.starts_with(Prefix)) {
      const std::string Operand = Text.substr(Prefix.size());
      if (peelOperandWrap(Operand) != Operand)
        Result = Text;
    }
    // Wider carriers are exact C23 _BitInt(N); shifting by N to manufacture
    // a mask would itself be undefined. Only rounded narrow carriers need it.
    if (Width <= 128 && Width != 8 && Width != 16 && Width != 32 &&
        Width != 64 && Width != 128) {
      // The cast on the left already supplies the unsigned carrier. A mask
      // that fits a C literal needs no shift or subtraction in the output.
      const std::string Mask =
          Width < 64
              ? "0x" + llvm::utohexstr(llvm::maskTrailingOnes<uint64_t>(Width))
              : "(((" + Carrier + ")1 << " + std::to_string(Width) + ") - 1)";
      Result = "(" + Result + " & " + Mask + ")";
    }
    return Result;
  };
  const unsigned PointerWidth = CurMod->getDataLayout().getPointerSizeInBits(0);
  if (Opcode == llvm::Instruction::PtrToInt && DstWidth != PointerWidth)
    return Normalize(Cast("uintptr_t", Src), DstTy);
  if (Opcode == llvm::Instruction::IntToPtr && SrcTy->isIntegerTy()) {
    // Zero-extend a narrow address or keep just the low bits of a wide
    // one. The target address space sets the width before the C cast.
    auto *Word = CurMod->getDataLayout().getIntPtrType(DstTy);
    if (SrcTy != Word) {
      auto *Bits = SrcWidth < Word->getIntegerBitWidth() ? SrcTy : Word;
      return Cast(Dst, Cast("uintptr_t", Normalize(Src, Bits)));
    }
  }
  // LLVM integer values have no signed type; their C storage is unsigned.
  // Interpret the source bits before a numeric floating conversion, and
  // convert a signed floating result before normalizing its integer bits.
  // Casting a negative floating value straight to unsigned is not equivalent.
  if (SrcTy->isIntegerTy() && DstTy->isFloatingPointTy()) {
    if (Opcode == llvm::Instruction::SIToFP)
      return Cast(Dst, signedIntegerOperand(SrcTy, Src));
    if (Opcode == llvm::Instruction::UIToFP)
      return Cast(Dst, Normalize(Src, SrcTy));
  }
  if (SrcTy->isFloatingPointTy() && DstTy->isIntegerTy()) {
    if (Opcode == llvm::Instruction::FPToSI)
      return Normalize(Cast(signedIntegerCarrier(DstTy), Src), DstTy);
    if (Opcode == llvm::Instruction::FPToUI)
      return Normalize(Src, DstTy);
  }
  if (!SrcTy->isIntegerTy() || !DstTy->isIntegerTy())
    return "(" + Dst + ")" + Src;
  switch (Opcode) {
  case llvm::Instruction::Trunc:
    return Normalize(Src, DstTy);
  case llvm::Instruction::ZExt:
    // A folded constant may use a negative spelling, and narrow C integers
    // promote to int. Reestablish the source bit pattern before widening.
    return Cast(Dst, Normalize(Src, SrcTy));
  case llvm::Instruction::SExt: {
    if (SrcWidth == 8 || SrcWidth == 16 || SrcWidth == 32 || SrcWidth == 64) {
      const std::string Signed = "int" + std::to_string(SrcWidth) + "_t";
      return Normalize(Cast(Signed, Src), DstTy);
    }
    // LLVM also permits widths without a signed C carrier. Move the sign bit
    // into an unsigned destination and extend it without signed overflow.
    const std::string Sign =
        "((" + Dst + ")1 << " + std::to_string(SrcWidth - 1) + ")";
    const std::string Value = Cast(Dst, Normalize(Src, SrcTy));
    return Normalize("(" + Value + " ^ " + Sign + ") - " + Sign, DstTy);
  }
  default:
    return "(" + Dst + ")" + Src;
  }
}

std::string LLVMCWriter::castOfText(const llvm::CastInst &Cast,
                                    const std::string &Text) {
  switch (Cast.getOpcode()) {
  case llvm::Instruction::BitCast:
  case llvm::Instruction::AddrSpaceCast:
    // Only a pointer keeps its value, and so its operand's text. The bits of
    // a number read as another type are copied (isFloatingPointBitcast).
    return Cast.getSrcTy()->isPointerTy() && Cast.getDestTy()->isPointerTy()
               ? Text
               : std::string();
  case llvm::Instruction::IntToPtr:
  case llvm::Instruction::PtrToInt:
  // A conversion between an integer and a floating-point number, or between
  // two floating-point widths, changes the value: the text converts as the
  // instruction does, signed or unsigned, whatever C type the text has.
  case llvm::Instruction::SIToFP:
  case llvm::Instruction::UIToFP:
  case llvm::Instruction::FPToSI:
  case llvm::Instruction::FPToUI:
  case llvm::Instruction::FPExt:
  case llvm::Instruction::FPTrunc:
    return castStr(Cast.getOpcode(), "(" + Text + ")", Cast.getSrcTy(),
                   Cast.getDestTy());
  default:
    return {};
  }
}

bool LLVMCWriter::operandIsUnsignedWidth(const llvm::Value *V,
                                         unsigned Bits) const {
  if (!V || Bits == 0 || Bits % 8 != 0 || Bits > 128)
    return false;
  // A source prototype can spell even a signless LLVM argument as a
  // signed C integer without debug information (e.g. a signed CPU index
  // guarded by an unsigned range check). Match the definition's spelling.
  if (const auto *Arg = llvm::dyn_cast<llvm::Argument>(V);
      Arg && !DebugFn && Arg->getType()->isIntegerTy(Bits))
    return Opts.PreserveLLVMFunctionTypes ||
           !Arg->getParent()->getAttributes().hasParamAttr(
               Arg->getArgNo(), LLVMSourceSignedParameter);
  const llvm::Value *Cur = peelIntegerView(V);
  const auto *LI = llvm::dyn_cast_or_null<llvm::LoadInst>(Cur);
  if (!LI)
    return false;
  const auto Width = static_cast<uint16_t>(Bits / 8);
  auto Acc = typedRecordAccess(LI->getPointerOperand(), Width,
                               /*EnterNestedAtZero=*/true,
                               accessClassOf(LI->getType()));
  if (!Acc || !Acc->Type || Acc->Type->Kind != NdTypeKind::Int)
    return false;
  if (Acc->Type->IsSigned || Acc->Type->IsEnum)
    return false;
  return Acc->Type->Size == Width;
}

std::string LLVMCWriter::unsignedCompareOperand(const llvm::Value *V,
                                                std::string Text) {
  unsigned Bits = 0;
  if (V && V->getType()->isIntegerTy())
    Bits = V->getType()->getIntegerBitWidth();
  // C promotes small carriers to int, while nonstandard LLVM widths occupy
  // a wider C carrier. Normalize both operands before these promotions can
  // compare a negative literal with a positive spelling of the same bits.
  if (V && integerComparisonNeedsNormalization(V->getType()))
    return castStr(llvm::Instruction::Trunc, Text, V->getType(), V->getType());
  if (Bits && operandIsUnsignedWidth(V, Bits))
    return Text;
  // The other operand is normalized separately. A nonnegative literal keeps
  // the same value under the usual conversions to that unsigned carrier.
  if (const auto *Constant = llvm::dyn_cast_or_null<llvm::ConstantInt>(V);
      Constant && !Constant->isNegative())
    return Text;
  if (Bits > 32) {
    const std::string Cast = "(" + typeToCLLVM(V->getType()) + ")";
    return Text.starts_with(Cast) ? Text : Cast + "(" + Text + ")";
  }
  return unsignedCmpOperand(Text);
}

std::string LLVMCWriter::cmpStr(llvm::CmpInst::Predicate Pred,
                                const std::string &LHS, const std::string &RHS,
                                bool /*IsFP*/, bool CastUnsigned) {
  auto UnsignedSide = [&](const std::string &S) {
    return CastUnsigned ? unsignedCmpOperand(S) : S;
  };
  switch (Pred) {
  case llvm::CmpInst::ICMP_EQ:
  case llvm::CmpInst::FCMP_OEQ:
  case llvm::CmpInst::FCMP_UEQ:
    return LHS + " == " + RHS;
  case llvm::CmpInst::ICMP_NE:
  case llvm::CmpInst::FCMP_ONE:
  case llvm::CmpInst::FCMP_UNE:
    return LHS + " != " + RHS;
  case llvm::CmpInst::ICMP_UGT:
    return UnsignedSide(LHS) + " > " + UnsignedSide(RHS);
  case llvm::CmpInst::ICMP_UGE:
    return UnsignedSide(LHS) + " >= " + UnsignedSide(RHS);
  case llvm::CmpInst::ICMP_ULT:
    return UnsignedSide(LHS) + " < " + UnsignedSide(RHS);
  case llvm::CmpInst::ICMP_ULE:
    return UnsignedSide(LHS) + " <= " + UnsignedSide(RHS);
  case llvm::CmpInst::ICMP_SGT:
  case llvm::CmpInst::FCMP_OGT:
  case llvm::CmpInst::FCMP_UGT:
    return LHS + " > " + RHS;
  case llvm::CmpInst::ICMP_SGE:
  case llvm::CmpInst::FCMP_OGE:
  case llvm::CmpInst::FCMP_UGE:
    return LHS + " >= " + RHS;
  case llvm::CmpInst::ICMP_SLT:
  case llvm::CmpInst::FCMP_OLT:
  case llvm::CmpInst::FCMP_ULT:
    return LHS + " < " + RHS;
  case llvm::CmpInst::ICMP_SLE:
  case llvm::CmpInst::FCMP_OLE:
  case llvm::CmpInst::FCMP_ULE:
    return LHS + " <= " + RHS;
  case llvm::CmpInst::FCMP_ORD:
    return LHS + " == " + LHS + " && " + RHS + " == " + RHS;
  case llvm::CmpInst::FCMP_UNO:
    return LHS + " != " + LHS + " || " + RHS + " != " + RHS;
  default:
    return LHS + " /* no recovered comparison at 0x0 */ " + RHS;
  }
}

std::string LLVMCWriter::logicalShiftLhs(const llvm::Instruction &Shift,
                                         std::string LHS) {
  if ((Shift.getOpcode() != llvm::Instruction::LShr &&
       Shift.getOpcode() != llvm::Instruction::Shl) ||
      !Shift.getType()->isIntegerTy())
    return LHS;
  const auto *Amt = llvm::dyn_cast<llvm::ConstantInt>(Shift.getOperand(1));
  if (!Amt || Amt->getBitWidth() > 64)
    return LHS;
  const uint64_t Sh = Amt->getZExtValue();
  const llvm::Value *Cur = Shift.getOperand(0);
  std::set<const llvm::Value *> Seen;
  const llvm::CastInst *Widen = nullptr;
  while (Cur && Seen.insert(Cur).second) {
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur)) {
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI);
          Stored && Stored != Cur) {
        Cur = Stored;
        continue;
      }
    }
    break;
  }
  if (const auto *Cast = llvm::dyn_cast_or_null<llvm::CastInst>(Cur);
      Cast && llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Cast) &&
      Cast->getSrcTy()->isIntegerTy() && Cast->getDestTy()->isIntegerTy()) {
    const unsigned SrcW = Cast->getSrcTy()->getIntegerBitWidth();
    const unsigned DstW = Cast->getDestTy()->getIntegerBitWidth();
    if (Sh >= SrcW && Sh < DstW)
      Widen = Cast;
  }
  if (!Widen)
    return LHS;
  return castStr(Widen->getOpcode(), valueStr(Widen->getOperand(0)),
                 Widen->getSrcTy(), Widen->getDestTy());
}

std::string LLVMCWriter::icmpInlineText(const llvm::ICmpInst &CI, bool Invert) {
  llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                          &CI);
  if (UseScalarExpressionTypes)
    if (auto Text = scalarExpressionText(&CI, /*ForceExpression=*/true, Invert))
      return peelOperandWrap(*Text);
  const auto Predicate = Invert ? CI.getInversePredicate() : CI.getPredicate();
  const auto Operand = [&](unsigned I) {
    const auto *V = CI.getOperand(I);
    const auto *Other = CI.getOperand(1 - I);
    if (CI.isEquality() && !ArgumentFlow.empty())
      if (const auto *C = llvm::dyn_cast<llvm::ConstantInt>(V);
          C && C->getBitWidth() <= 64)
        if (auto Text = testConstant(Other, C->getZExtValue()); !Text.empty())
          return Text; // Keep grouping around a combination of flags.
    return peelOperandWrap(comparedOperandText(V, Other));
  };
  std::string LHS = Operand(0);
  std::string RHS = Operand(1);
  // Equality has higher precedence than bitwise operators in C.  Retain the
  // grouping of an inlined status-word bit test such as `(sw & C2) != 0`.
  auto GroupBitwise = [](const llvm::Value *V, std::string &Text) {
    const auto *Op = llvm::dyn_cast<llvm::BinaryOperator>(V);
    if (Op && (Op->getOpcode() == llvm::Instruction::And ||
               Op->getOpcode() == llvm::Instruction::Or ||
               Op->getOpcode() == llvm::Instruction::Xor))
      Text = "(" + Text + ")";
  };
  GroupBitwise(CI.getOperand(0), LHS);
  GroupBitwise(CI.getOperand(1), RHS);
  const auto *Type = CI.getOperand(0)->getType();
  if (Type->isPointerTy() && !CI.isEquality()) {
    // LLVM orders address bits (e.g. IS_ERR), including unrelated objects.
    // Relational C pointer operators cannot do that, and unsigned int
    // drops the high word on 64-bit targets. Keep pointer equality intact.
    const char *Cast =
        llvm::CmpInst::isSigned(Predicate) ? "(intptr_t)(" : "(uintptr_t)(";
    LHS = Cast + LHS + ")";
    RHS = Cast + RHS + ")";
  } else if (Type->isIntegerTy() && llvm::CmpInst::isSigned(Predicate)) {
    LHS = signedIntegerOperand(CI.getOperand(0), LHS);
    RHS = signedIntegerOperand(CI.getOperand(1), RHS);
  } else if (llvm::CmpInst::isUnsigned(Predicate) ||
             (Type->isIntegerTy() && CI.isEquality()) ||
             integerComparisonNeedsNormalization(Type)) {
    LHS = unsignedCompareOperand(CI.getOperand(0), std::move(LHS));
    RHS = unsignedCompareOperand(CI.getOperand(1), std::move(RHS));
  }
  return cmpStr(Predicate, LHS, RHS, false, /*CastUnsigned=*/false);
}

bool LLVMCWriter::isFloatingPointBitcast(const llvm::Instruction &Inst) {
  const auto *Cast = llvm::dyn_cast<llvm::BitCastInst>(&Inst);
  if (!Cast)
    return false;
  const auto *Source = Cast->getSrcTy();
  const auto *Destination = Cast->getDestTy();
  const auto *Float = Source->isIntegerTy() ? Destination : Source;
  const auto *Integer = Source->isIntegerTy() ? Source : Destination;
  return (Float->isHalfTy() || Float->isFloatTy() || Float->isDoubleTy() ||
          Float->isBFloatTy() || Float->isX86_FP80Ty()) &&
         Integer->isIntegerTy() &&
         Float->getPrimitiveSizeInBits() == Integer->getPrimitiveSizeInBits();
}

std::string LLVMCWriter::fcmpInlineText(const llvm::FCmpInst &Compare) {
  llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                          &Compare);
  const char *Builtin = nullptr;
  bool Negate = false;
  switch (Compare.getPredicate()) {
  case llvm::CmpInst::FCMP_FALSE:
  case llvm::CmpInst::FCMP_TRUE:
    return "((void)(" + valueStr(Compare.getOperand(0)) + "), (void)(" +
           valueStr(Compare.getOperand(1)) + "), " +
           (Compare.getPredicate() == llvm::CmpInst::FCMP_TRUE ? "1)" : "0)");
  case llvm::CmpInst::FCMP_OEQ:
  case llvm::CmpInst::FCMP_UNE:
    return "(" + valueStr(Compare.getOperand(0)) +
           (Compare.getPredicate() == llvm::CmpInst::FCMP_OEQ ? " == "
                                                              : " != ") +
           valueStr(Compare.getOperand(1)) + ")";
  case llvm::CmpInst::FCMP_UEQ:
    Negate = true;
    [[fallthrough]];
  case llvm::CmpInst::FCMP_ONE:
    Builtin = "__builtin_islessgreater";
    break;
  case llvm::CmpInst::FCMP_UGE:
    Negate = true;
    [[fallthrough]];
  case llvm::CmpInst::FCMP_OLT:
    Builtin = "__builtin_isless";
    break;
  case llvm::CmpInst::FCMP_UGT:
    Negate = true;
    [[fallthrough]];
  case llvm::CmpInst::FCMP_OLE:
    Builtin = "__builtin_islessequal";
    break;
  case llvm::CmpInst::FCMP_ULE:
    Negate = true;
    [[fallthrough]];
  case llvm::CmpInst::FCMP_OGT:
    Builtin = "__builtin_isgreater";
    break;
  case llvm::CmpInst::FCMP_ULT:
    Negate = true;
    [[fallthrough]];
  case llvm::CmpInst::FCMP_OGE:
    Builtin = "__builtin_isgreaterequal";
    break;
  case llvm::CmpInst::FCMP_ORD:
    Negate = true;
    [[fallthrough]];
  case llvm::CmpInst::FCMP_UNO:
    Builtin = "__builtin_isunordered";
    break;
  default:
    throw std::runtime_error("unsupported LLVM C floating-point predicate");
  }
  // Each operand appears once, including unordered predicates. A captured
  // floating-point producer must not run twice merely to check for NaN.
  return std::string(Negate ? "!" : "") + Builtin + "(" +
         valueStr(Compare.getOperand(0)) + ", " +
         valueStr(Compare.getOperand(1)) + ")";
}

// LLVM can factor two image addresses into a single GEP with a selected
// displacement. A PE read-only segment can start at the IAT. Taking the
// address of either string must not require the import slot and the text
// to be supplied as one contiguous object at link time.
std::optional<std::pair<va_t, va_t>>
LLVMCWriter::selectedImageAddresses(const llvm::GEPOperator &GEP) const {
  if (!Img || Img->IsRelocatable || Img->Format != BinaryFormat::COFF ||
      GEP.getPointerAddressSpace() || GEP.getNumIndices() != 1 ||
      !GEP.getSourceElementType()->isIntegerTy(8))
    return std::nullopt;
  const auto *Choice = llvm::dyn_cast<llvm::SelectInst>(GEP.getOperand(1));
  const auto *Global =
      llvm::dyn_cast<llvm::GlobalVariable>(GEP.getPointerOperand());
  if (!Choice || !Choice->hasOneUse() || !Global || !Global->isDeclaration() ||
      Global->isThreadLocal() || llvm_original_image::isMarked(*Global) ||
      !Global->getValueType()->isSized())
    return std::nullopt;
  const auto Base = parseNdCodePtrSymbol(Global->getName());
  const auto &Layout = CurMod->getDataLayout();
  const unsigned Bits = Layout.getIndexSizeInBits(0);
  if (!Base || (Bits != 32 && Bits != 64) || *Base > llvm::maxUIntN(Bits) ||
      Bits != Img->getPointerSize() * 8 ||
      !Choice->getType()->isIntegerTy(Bits))
    return std::nullopt;
  const auto Bytes = Layout.getTypeAllocSize(Global->getValueType());
  const auto *Seg = Img->getSegmentFor(*Base);
  if (Bytes.isScalable() || !Seg || !Seg->isReadable() || Seg->isWritable() ||
      Seg->isExecutable())
    return std::nullopt;
  auto Address = [&](const llvm::Value *V) -> std::optional<va_t> {
    const auto *C = llvm::dyn_cast<llvm::ConstantInt>(V);
    if (!C || C->isNegative() || C->isZero() ||
        C->getZExtValue() >= Bytes.getFixedValue() ||
        C->getZExtValue() > llvm::maxUIntN(Bits) - *Base)
      return std::nullopt;
    const va_t VA = *Base + C->getZExtValue();
    if (Img->getSegmentFor(VA) != Seg || !isImageDataAddress(VA) ||
        !stringLiteralAt(Img, Dbg, VA, /*AllowEmpty=*/false, Relocations,
                         &SymbolSizes) ||
        SymbolSizes.identifiesLiteral(*Img, Dbg, VA))
      return std::nullopt;
    return VA;
  };
  const auto Yes = Address(Choice->getTrueValue());
  const auto No = Address(Choice->getFalseValue());
  if (!Yes || !No)
    return std::nullopt;
  return std::pair{*Yes, *No};
}

std::string LLVMCWriter::gepExpr(const llvm::GEPOperator &GEP) {
  const auto &Layout = CurMod->getDataLayout();
  const unsigned AddressSpace = GEP.getPointerAddressSpace();
  const unsigned Bits = Layout.getIndexSizeInBits(AddressSpace);
  if (AddressSpace != 0 || (Bits != 32 && Bits != 64) ||
      Bits != Layout.getPointerSizeInBits(AddressSpace))
    throw std::runtime_error("unsupported LLVM C GEP pointer layout");
  if (const auto Addresses = selectedImageAddresses(GEP)) {
    const auto *Choice = llvm::cast<llvm::SelectInst>(GEP.getOperand(1));
    if (Analysis.Inlinable.count(Choice))
      return "((" + valueStr(Choice->getCondition()) + ") ? (void*)&" +
             namedImageObject(Addresses->first) + " : (void*)&" +
             namedImageObject(Addresses->second) + ")";
  }
  llvm::SmallMapVector<llvm::Value *, llvm::APInt, 4> Variables;
  llvm::APInt Offset(Bits, 0);
  if (!GEP.collectOffset(Layout, Bits, Variables, Offset))
    throw std::runtime_error("unsupported LLVM C GEP offset");
  // The emitter reaches a literal the image keeps among the code from a
  // function's address; it reads as its text, as HighC shows it.
  if (Variables.empty())
    if (const auto Function = functionAddress(GEP.getPointerOperand())) {
      const llvm::APInt Address = llvm::APInt(Bits, *Function) + Offset;
      if (auto Literal =
              stringLiteralAt(Img, Dbg, Address.getZExtValue(),
                              /*AllowEmpty=*/true, Relocations, &SymbolSizes))
        return *Literal;
    }
  const std::string Carrier = "uint" + std::to_string(Bits) + "_t";
  std::string Base = valueStr(GEP.getPointerOperand());
  // LLVM's inbounds contract locates this constant displacement in the
  // parameter's object. Keep that pointer visible to the C compiler. Named
  // image/frame views can project another C subobject, so they retain the
  // numeric owner below, as do dynamic and non-inbounds GEPs.
  if (GEP.isInBounds() && Variables.empty() &&
      llvm::isa<llvm::Argument>(GEP.getPointerOperand())) {
    std::string Pointer = "(uint8_t*)(" + Base + ")";
    if (!Offset.isZero()) {
      Pointer += Offset.isNegative() ? " - 0x" : " + 0x";
      Pointer += llvm::utohexstr(Offset.abs().getZExtValue());
      Pointer += Bits == 32 ? "U" : "ULL";
    }
    return "(void*)(" + Pointer + ")";
  }
  std::string Sum = "(" + Carrier + ")(uintptr_t)(" + Base + ")";
  const std::string Suffix = Bits == 32 ? "U" : "ULL";
  if (!Offset.isZero())
    Sum += " + 0x" + llvm::utohexstr(Offset.getZExtValue()) + Suffix;
  for (const auto &[Index, Scale] : Variables) {
    // GEP indices are signed at their original width, then sign extended or
    // truncated to the pointer index width. Unsigned carrier arithmetic keeps
    // address/offset multiplication wrapping without C signed-overflow UB.
    Sum += " + (" + Carrier + ")(" +
           signedIntegerOperand(Index, valueStr(Index)) + ")";
    if (!Scale.isOne())
      Sum += " * 0x" + llvm::utohexstr(Scale.getZExtValue()) + Suffix;
  }
  // Every term uses the unsigned address carrier. The sum already wraps at
  // that width; another cast around the complete expression adds no semantics.
  return "(void*)(uintptr_t)(" + Sum + ")";
}

std::string LLVMCWriter::aggregateMemberPath(llvm::Type *Ty,
                                             llvm::ArrayRef<unsigned> Indices) {
  std::string Path;
  for (unsigned Index : Indices) {
    if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Ty)) {
      Path += ".elements[" + std::to_string(Index) + "]";
      Ty = Array->getElementType();
    } else {
      auto *Struct = llvm::cast<llvm::StructType>(Ty);
      Path += ".field_" + std::to_string(Index);
      Ty = Struct->getElementType(Index);
    }
  }
  return Path;
}

std::string LLVMCWriter::renderInline(const llvm::Instruction &Inst) {
  llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                          &Inst);
  std::string Text = renderInlineImpl(Inst);
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
    if (const auto Comment = imagePointerComment(Load->getPointerOperand());
        !Comment.empty())
      Text += " /* " + Comment + " */";
  return SourceRecorder ? SourceRecorder->expression(Inst, std::move(Text))
                        : Text;
}

std::optional<std::string>
LLVMCWriter::unknownBitwiseText(const llvm::BinaryOperator &Op) {
  if ((Op.getOpcode() != llvm::Instruction::And &&
       Op.getOpcode() != llvm::Instruction::Or) ||
      !Op.getType()->isIntegerTy())
    return std::nullopt;
  const unsigned Bits = Op.getType()->getIntegerBitWidth();
  if (Bits != 1 && Bits != 8 && Bits != 16 && Bits != 32 && Bits != 64)
    return std::nullopt;
  for (unsigned I = 0; I < 2; ++I) {
    const llvm::Value *Unknown = Op.getOperand(I);
    const llvm::Value *Known = Op.getOperand(1 - I);
    if (!llvm_source_unknown::isValue(Unknown) ||
        llvm_source_unknown::isValue(Known))
      continue;
    const std::string Value = valueStr(Known);
    const auto *Constant = llvm::dyn_cast<llvm::ConstantInt>(Known);
    if (Constant || Value == getName(Known))
      return shortCircuitUnknownBits(
          Op.getOpcode() == llvm::Instruction::And, Bits,
          typeToCLLVM(Op.getType()), valueStr(Unknown), Value,
          Constant ? std::optional(Constant->getZExtValue()) : std::nullopt);
  }
  return std::nullopt;
}

std::string LLVMCWriter::renderInlineImpl(const llvm::Instruction &Inst) {
  if (const auto *Insert = llvm::dyn_cast<llvm::InsertElementInst>(&Inst))
    if (const auto At = VectorGathers.find(Insert); At != VectorGathers.end()) {
      std::string Text = "(" + typeToCLLVM(Insert->getType()) + "){";
      for (auto [Index, Element] : llvm::enumerate(At->second)) {
        if (Index)
          Text += ", ";
        Text += Element->getType()->isIntegerTy()
                    ? integerPointerOperandStr(Element)
                    : valueStr(Element);
      }
      return Text + "}";
    }
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
    if (RawMemoryExpressionLoads.count(Load))
      return rawMemoryLoadText(*Load);
  if (Inst.getOpcode() == llvm::Instruction::FNeg)
    return "(-" + valueStr(Inst.getOperand(0)) + ")";
  if (const auto *Extract = llvm::dyn_cast<llvm::ExtractElementInst>(&Inst))
    return "(" + valueStr(Extract->getVectorOperand()) + ")[" +
           valueStr(Extract->getIndexOperand()) + "]";
  if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst))
    return callExpr(*CB);
  if (const auto *CI = llvm::dyn_cast<llvm::ICmpInst>(&Inst))
    return "(" + icmpInlineText(*CI) + ")";
  if (const auto *Compare = llvm::dyn_cast<llvm::FCmpInst>(&Inst))
    return fcmpInlineText(*Compare);
  if (Inst.isBinaryOp()) {
    if (auto Text = unknownBitwiseText(llvm::cast<llvm::BinaryOperator>(Inst)))
      return *Text;
    if (auto Identity =
            targetPointerMaskIdentity(llvm::cast<llvm::BinaryOperator>(Inst)))
      return *Identity;
    if (auto Cast = lowBitsMaskCast(llvm::cast<llvm::BinaryOperator>(Inst)))
      return *Cast;
    const bool NeedsIntegerPointerOperand = Inst.getType()->isIntegerTy();
    std::string LHS =
        logicalShiftLhs(Inst, NeedsIntegerPointerOperand
                                  ? argumentOperand(Inst, Inst.getOperand(0))
                                  : valueStr(Inst.getOperand(0)));
    const std::string RHS = NeedsIntegerPointerOperand
                                ? argumentOperand(Inst, Inst.getOperand(1))
                                : valueStr(Inst.getOperand(1));
    return "(" +
           binopStr(Inst.getOpcode(), LHS, RHS, Inst.getType(),
                    Inst.getOperand(1)) +
           ")";
  }
  if (const auto *Trunc = llvm::dyn_cast<llvm::TruncInst>(&Inst)) {
    // Widen, arithmetic, then trunc back to that width. At 32 bits or
    // more the printed type already wraps, so the outer cast is redundant
    // for both zero- and sign-extend. Narrower C promotes to signed int,
    // so the product stays in an unsigned carrier and the trunc remains.
    const auto *Bin = llvm::dyn_cast<llvm::BinaryOperator>(
        peelIntegerView(Trunc->getOperand(0)));
    const unsigned Op = Bin ? Bin->getOpcode() : 0;
    if (Bin && Trunc->getType()->isIntegerTy() &&
        Bin->getType()->isIntegerTy() &&
        (Op == llvm::Instruction::Add || Op == llvm::Instruction::Sub ||
         Op == llvm::Instruction::Mul)) {
      const unsigned DestW = Trunc->getType()->getIntegerBitWidth();
      const unsigned BinW = Bin->getType()->getIntegerBitWidth();
      auto SourceAtDest = [&](const llvm::Value *V) -> const llvm::Value * {
        const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V);
        if (!Cast ||
            !(llvm::isa<llvm::ZExtInst>(Cast) ||
              llvm::isa<llvm::SExtInst>(Cast) ||
              llvm::isa<llvm::TruncInst>(Cast)) ||
            !Cast->getSrcTy()->isIntegerTy() ||
            Cast->getSrcTy()->getIntegerBitWidth() != DestW)
          return nullptr;
        const llvm::Value *Root = peelIntegerView(Cast->getOperand(0));
        if (!Root || !Root->getType()->isIntegerTy() ||
            Root->getType()->getIntegerBitWidth() != DestW)
          return nullptr;
        return Root;
      };
      const llvm::Value *L = nullptr;
      const llvm::Value *R = nullptr;
      if (DestW > 0 && DestW < BinW) {
        L = SourceAtDest(Bin->getOperand(0));
        R = SourceAtDest(Bin->getOperand(1));
      }
      const char *Token = Op == llvm::Instruction::Add   ? " + "
                          : Op == llvm::Instruction::Sub ? " - "
                                                         : " * ";
      if (L && R && (DestW == 32 || DestW == 64 || DestW == 128) &&
          operandIsUnsignedWidth(L, DestW) && operandIsUnsignedWidth(R, DestW))
        return "(" + valueStr(L) + Token + valueStr(R) + ")";
      if (L && R && (DestW == 32 || DestW == 64 || DestW == 128))
        return "(" +
               binopStr(Op, valueStr(L), valueStr(R), Trunc->getType(), R) +
               ")";
      if (L && R) {
        llvm::Type *CarrierTy = BinW >= 32
                                    ? Bin->getType()
                                    : llvm::Type::getInt32Ty(Bin->getContext());
        const std::string Carrier = "(" + typeToCLLVM(CarrierTy) + ")";
        return castStr(llvm::Instruction::Trunc,
                       Carrier + valueStr(L) + Token + Carrier + valueStr(R),
                       CarrierTy, Trunc->getType());
      }
    }
  }
  if (Inst.isCast()) {
    const auto *Operand = Inst.getOperand(0);
    auto Src = Operand->getType()->isIntegerTy()
                   ? integerPointerOperandStr(Operand)
                   : valueStr(Operand);
    return castStr(Inst.getOpcode(), Src, Inst.getOperand(0)->getType(),
                   Inst.getType());
  }
  if (llvm::isa<llvm::GetElementPtrInst>(Inst))
    return gepExpr(*llvm::cast<llvm::GEPOperator>(&Inst));
  if (auto *Sel = llvm::dyn_cast<llvm::SelectInst>(&Inst))
    return "(" + selectExpr(*Sel) + ")";
  if (const auto *RMW = llvm::dyn_cast<llvm::AtomicRMWInst>(&Inst))
    return atomicRMWText(*RMW);
  return getName(&Inst);
}

std::string LLVMCWriter::selectExpr(const llvm::SelectInst &Select) {
  // Assigned, inlined and constant-condition selects have the same LLVM
  // result type. A frame address's pointer spelling cannot change that type
  // or make C choose pointer arithmetic for an integer arm.
  auto Arm = [&](bool Taken) {
    const auto *Value = Taken ? Select.getTrueValue() : Select.getFalseValue();
    llvm::SaveAndRestore<const llvm::SelectInst *> Scope(
        EmittingSelect, DeferredUnknownFlags.empty() ? nullptr : &Select);
    llvm::SaveAndRestore<bool> Which(EmittingTrueArm, Taken);
    return Select.getType()->isIntegerTy() ? mergeOperandStr(Select, Value)
                                           : valueStr(Value);
  };
  // Folding can turn an arbitrary i64 expression into an unsuffixed
  // 32-bit literal. Establish the common type on one arm before C applies
  // the usual conversions (-1 and 0x80000000, for example). Do not fold
  // again or visit a dead arm to find out how its peer was spelled.
  auto TypedArm = [&](bool Taken) {
    auto Text = Arm(Taken);
    if (Select.getType()->isIntegerTy(64))
      return "(uint64_t)(" + Text + ")";
    return Text;
  };
  if (auto Condition = foldImmediate(Select.getCondition());
      Condition && (*Condition == "0" || *Condition == "1"))
    return TypedArm(*Condition == "1");
  auto Condition = valueStr(Select.getCondition());
  auto True = TypedArm(true);
  auto False = Arm(false);
  if (Select.getType()->isPointerTy()) {
    // Different subobjects of one frame can have different C types.
    // Keep the opaque pointer type, including for dissimilar callbacks.
    const auto *L = Select.getTrueValue(), *R = Select.getFalseValue();
    if (llvm::isa<llvm::AllocaInst, llvm::GEPOperator>(L) ||
        llvm::isa<llvm::AllocaInst, llvm::GEPOperator>(R))
      True = "(void *)(" + True + ")";
    else if (llvm::isa<llvm::Function>(L) && llvm::isa<llvm::Function>(R)) {
      True = "(void *)(" + True + ")";
      False = "(void *)(" + False + ")";
    }
  }
  return Condition + " ? " + True + " : " + False;
}

std::string LLVMCWriter::atomicRMWText(const llvm::AtomicRMWInst &AI) {
  const char *Op = nullptr;
  bool CompareExchangeMinMax = false;
  bool SignedMinMax = false;
  bool Max = false;
  switch (AI.getOperation()) {
  case llvm::AtomicRMWInst::Add:
    Op = "__atomic_fetch_add";
    break;
  case llvm::AtomicRMWInst::Sub:
    Op = "__atomic_fetch_sub";
    break;
  case llvm::AtomicRMWInst::And:
    Op = "__atomic_fetch_and";
    break;
  case llvm::AtomicRMWInst::Or:
    Op = "__atomic_fetch_or";
    break;
  case llvm::AtomicRMWInst::Xor:
    Op = "__atomic_fetch_xor";
    break;
  case llvm::AtomicRMWInst::Xchg:
    Op = "__atomic_exchange_n";
    break;
  case llvm::AtomicRMWInst::Max:
  case llvm::AtomicRMWInst::Min:
  case llvm::AtomicRMWInst::UMax:
  case llvm::AtomicRMWInst::UMin:
    CompareExchangeMinMax = true;
    SignedMinMax = AI.getOperation() == llvm::AtomicRMWInst::Max ||
                   AI.getOperation() == llvm::AtomicRMWInst::Min;
    Max = AI.getOperation() == llvm::AtomicRMWInst::Max ||
          AI.getOperation() == llvm::AtomicRMWInst::UMax;
    break;
  default:
    llvm::report_fatal_error("unsupported atomicrmw operation");
  }
  const char *Ord = llvmCAtomicOrderingToken(AI.getOrdering());
  HasCIntrinsics = true;
  std::string Ptr = accessPointerStr(AI.getPointerOperand());
  bool TypedPointer = false;
  if (AI.getType()->isIntegerTy()) {
    const uint16_t Width =
        static_cast<uint16_t>(AI.getType()->getIntegerBitWidth() / 8);
    // An RMW needs the writable integer at this offset, not the address
    // of a same-sized wrapper. An array still needs the IR-width cast.
    if (auto Acc = typedRecordAccess(AI.getPointerOperand(), Width,
                                     /*EnterNestedAtZero=*/true,
                                     NdAccessClass::Integer, /*Store=*/true)) {
      Ptr = "&" + Acc->Text;
      TypedPointer = Acc->Type && Acc->Type->Kind == NdTypeKind::Int &&
                     Acc->Type->Size == Width;
    }
  }
  std::string Val = integerPointerOperandStr(AI.getValOperand());
  if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(
          peelIntegerView(AI.getValOperand()))) {
    const unsigned W =
        AI.getType()->isIntegerTy() ? AI.getType()->getIntegerBitWidth() : 0;
    if (W && W <= 64 && CI->getBitWidth() >= W &&
        CI->getValue().trunc(W).isAllOnes())
      Val = "-1";
  }
  if (CompareExchangeMinMax) {
    if (!AI.getType()->isIntegerTy())
      llvm::report_fatal_error("atomic min/max requires an integer type");
    const unsigned Bits = AI.getType()->getIntegerBitWidth();
    if (Bits != 8 && Bits != 16 && Bits != 32 && Bits != 64 && Bits != 128)
      llvm::report_fatal_error("unsupported atomic min/max integer width");
    const std::string Ty =
        SignedMinMax
            ? (Bits == 128 ? "__int128_t" : "int" + std::to_string(Bits) + "_t")
            : typeToCLLVM(AI.getType());
    // A successful CAS is the one atomic read-modify-write. Even when the
    // selected value equals the old value, do not skip it: a release RMW must
    // still participate in the modification order. Failed probes only need
    // relaxed ordering; the successful CAS carries the IR instruction's order.
    const std::string PtrName = freshVar("nd_atomic_ptr");
    const std::string ValName = freshVar("nd_atomic_val");
    const std::string OldName = freshVar("nd_atomic_old");
    const std::string NextName = freshVar("nd_atomic_next");
    return "__extension__ ({ " + Ty + " *" + PtrName + " = (" + Ty + "*)(" +
           Ptr + "); " + Ty + " " + ValName + " = (" + Ty + ")(" + Val + "); " +
           Ty + " " + OldName + " = __atomic_load_n(" + PtrName +
           ", __ATOMIC_RELAXED); " + Ty + " " + NextName + "; do { " +
           NextName + " = " + OldName + (Max ? " < " : " > ") + ValName +
           " ? " + ValName + " : " + OldName +
           "; } while (!__atomic_compare_exchange_n(" + PtrName + ", &" +
           OldName + ", " + NextName + ", 0, " + Ord +
           ", __ATOMIC_RELAXED)); " + OldName + "; })";
  }
  // The builtins take their width from what the pointer points to, which
  // an address spelled as `void *` or an integer does not say.
  if (!TypedPointer)
    Ptr = "(" + typeToCLLVM(AI.getType()) + " *)(" + Ptr + ")";
  return std::string(Op) + "(" + Ptr + ", " + Val + ", " + Ord + ")";
}

bool LLVMCWriter::unreadMsvcThisReturn(const llvm::CallBase &Call) const {
  const MsvcCallee *Msvc = msvcMember(printedCalleeName(Call));
  if (!Msvc || (Msvc->Kind != MsvcCalleeKind::Ctor &&
                Msvc->Kind != MsvcCalleeKind::Dtor))
    return false;
  const auto *CI = llvm::dyn_cast<llvm::CallInst>(&Call);
  if (!CI)
    return false;
  for (const llvm::User *U : CI->users()) {
    // A non-void caller returning the constructed object consumes the
    // address even when a join has folded into a direct return.
    if (llvm::isa<llvm::ReturnInst>(U) &&
        (Msvc->Kind == MsvcCalleeKind::Dtor || InferredVoid))
      continue;
    const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
    if (!UI)
      return false;
    if (Analysis.DeadFrameStores.count(UI))
      continue;
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(UI);
    if (!SI || SI->getValueOperand() != CI)
      return false;
    const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
    if (!Slot || allocaHasLoad(Slot))
      return false;
  }
  return true;
}

std::string LLVMCWriter::ctorThisAddress(const llvm::CallBase &Call) {
  if (Call.arg_empty())
    return {};
  const MsvcCallee *Msvc = msvcMember(printedCalleeName(Call));
  if (!Msvc || Msvc->Kind != MsvcCalleeKind::Ctor)
    return {};
  const std::string Addr = valueStr(Call.getArgOperand(0));
  if (!Addr.starts_with("&"))
    return {};
  return Addr;
}

} // namespace neverd
