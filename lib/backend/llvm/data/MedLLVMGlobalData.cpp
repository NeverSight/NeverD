//===- MedLLVMGlobalData.cpp - Global data resolution ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The tryResolveGlobalData constant-address entry point for
/// MedLLVMEmitter: mapping a constant VA to the LLVM global that backs
/// it.  Segment embedding lives in MedLLVMSegmentEmbed.cpp, writable-data
/// resolution in MedLLVMWritableData.cpp, symbolized-pointer resolution in
/// MedLLVMSymbolizedPtr.cpp, and the stack-spill predicates in
/// MedLLVMSpillPredicate.cpp.  Shared SSA/address-base tracing lives in
/// resolve/MedLLVMAddrResolve.cpp; literal/select and indexed/induction
/// table resolvers live in MedLLVMLiteralTable.cpp and
/// MedLLVMIndexedGlobal.cpp; code-pointer table mirroring lives in
/// resolve/MedLLVMCodePtrResolve.cpp.  The architecture-gated i386 PIC
/// address recognizers live in X86/MedLLVMX86GlobalData.cpp.
///
//===----------------------------------------------------------------------===//

#include "../../ELFLinkNames.h"

#include "neverd/Common.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/ELF/LinkedGlobalPointer.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/Diagnostic.h"

#define DEBUG_TYPE "neverd-med-llvm-global-data"
#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {
bool isMachORuntimeDataAddress(const BinaryImage &Image, uint64_t Address) {
  if (!Image.isMachO())
    return false;
  const auto *Section = Image.getSectionFor(Address);
  return Section &&
         (llvm::StringRef(Section->Name)
              .starts_with(section_names::macho::ObjCMetadataPrefix) ||
          Section->Name == section_names::macho::CfString);
}

/// The declaration of data symbol \p Symbol another module defines: an
/// existing declaration of its C name, else a new external byte array.  It
/// is marked a data symbol, which LLVM C declares by the symbol.  A definition
/// or function of the name collides and fails clearly.
llvm::GlobalValue *externalDataDeclaration(
    const BinaryImage &Img, llvm::Module &Mod, llvm::LLVMContext &Ctx,
    std::map<std::string, llvm::GlobalVariable *> &Placeholders,
    llvm::StringRef Symbol, bool Weak) {
  const llvm::StringRef Name = cNameOfSymbol(Symbol, Img.Format, Img.Arch);
  llvm::GlobalValue *Target = Mod.getNamedValue(Name);
  if (Target) {
    const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Target);
    const auto *Function = llvm::dyn_cast<llvm::Function>(Target);
    if ((!Global || !Global->isDeclaration()) &&
        (!Function || !Function->isDeclaration() || Function->isIntrinsic()))
      throw std::invalid_argument(
          "data symbol collides with another LLVM identity: " + Symbol.str());
    // A weak symbol's address is null where no module defines it. A call
    // can have declared the function before any slot said so, and a fold
    // would then decide `if (__cxa_finalize)` from that declaration.
    if (Weak && Target->hasExternalLinkage())
      Target->setLinkage(llvm::GlobalValue::ExternalWeakLinkage);
  } else {
    auto *Global = new llvm::GlobalVariable(
        Mod, llvm::ArrayType::get(llvm::Type::getInt8Ty(Ctx), 0), false,
        Weak ? llvm::GlobalValue::ExternalWeakLinkage
             : llvm::GlobalValue::ExternalLinkage,
        nullptr, Name);
    Placeholders[Name.str()] = Global;
    Target = Global;
  }
  if (auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Target))
    data_symbol::mark(*Global);
  return Target;
}

/// \p Addr in the storage ObjectExterns gives an undefined data symbol of a
/// relocatable object, as that offset from the symbol's declaration: the
/// storage is another module's, never one to define or copy.  Null for any
/// other address.
llvm::Constant *objectExternDataAddress(
    const BinaryImage &Img, llvm::Module &Mod, llvm::LLVMContext &Ctx,
    std::map<std::string, llvm::GlobalVariable *> &Placeholders,
    uint64_t Addr) {
  const auto Extern = Img.objectExternDataAt(Addr);
  if (!Extern)
    return nullptr;
  return llvm::ConstantExpr::getGetElementPtr(
      llvm::Type::getInt8Ty(Ctx),
      externalDataDeclaration(Img, Mod, Ctx, Placeholders, Extern->first->Name,
                              false),
      llvm::ConstantInt::get(llvm::Type::getInt64Ty(Ctx), Extern->second));
}
} // namespace

//===----------------------------------------------------------------------===//
// Global data resolution
//===----------------------------------------------------------------------===//

llvm::Constant *
MedLLVMEmitter::resolveDataSymbolAddress(const DataSymbolBinding &Binding) {
  llvm::Constant *Target =
      Binding.Definition ? tryResolveGlobalData(*Binding.Definition)
                         : externalDataDeclaration(*Img, *Mod, *Ctx,
                                                   ImportedSymbolPlaceholders,
                                                   Binding.Name, Binding.Weak);
  if (!Target)
    throw std::invalid_argument("cannot materialize relocated data symbol: " +
                                Binding.Name);
  auto *Integer = llvm::IntegerType::get(*Ctx, Img->getPointerSize() * 8);
  auto *Address = llvm::ConstantExpr::getPtrToInt(Target, Integer);
  return Binding.Addend
             ? llvm::ConstantExpr::getAdd(Address, llvm::ConstantInt::getSigned(
                                                       Integer, Binding.Addend))
             : Address;
}

llvm::Constant *MedLLVMEmitter::resolveSymbolStringLiteral(va_t Addr) {
  if (!Img || !Mod || !Ctx)
    return nullptr;
  std::optional<SymbolStringLiteral> Literal;
  if (Dbg)
    if (const auto Data = Dbg->resolveDataObject(Addr))
      Literal = symbolStringLiteralAt(*Img, Addr, Data->Name);
  for (const Symbol &Sym : Img->Symbols)
    if (!Literal && Sym.Addr == Addr && !Sym.IsFunc)
      Literal = symbolStringLiteralAt(*Img, Addr, Sym.Name);
  if (!Literal)
    Literal = paddedWideLiteralAt(*Img, Addr);
  if (!Literal)
    return nullptr;
  const uint8_t *Bytes = Img->readVA(Addr, Literal->Size);
  if (!Bytes)
    return nullptr;
  // Named as the image's data at Addr, so that C writes the literal and a
  // patch finds the original bytes there.
  const std::string Name = (kNdDataPrefix + llvm::utohexstr(Addr)).str() +
                           section_names::elf::Rodata;
  if (llvm::GlobalVariable *Existing = Mod->getNamedGlobal(Name))
    return Existing;
  auto *Init = llvm::ConstantDataArray::get(
      *Ctx, llvm::ArrayRef<uint8_t>(Bytes, Literal->Size));
  auto *GV = new llvm::GlobalVariable(
      *Mod, Init->getType(), /*isConstant=*/true, dataLinkage(), Init, Name);
  GV->setAlignment(llvm::Align(Literal->UnitBytes));
  markSharedLocal(GV);
  return GV;
}

bool MedLLVMEmitter::canResolveGlobalDataConstant(uint64_t Addr) const {
  if (!Img || (Img->ARMGameBoyAdvance && Img->mayAccessDeviceMemory(Addr, 1)))
    return false;

  // The value-only route can never distinguish null/scalar zero from a mapped
  // ET_REL object at VA zero. Exact relocation occurrences and pointer slots
  // carry an owner and use tryResolveOwnedGlobalData instead.
  if (Addr == 0)
    return false;

  // The image's own headers are the linker's `__ImageBase`, never bytes.
  if (Img->imageBaseOffset(Addr))
    return true;

  // An anchored folded base has an explicit owner.  If that owner cannot be
  // embedded, resolving the same numeric value through a different segment
  // would silently change the relocation's meaning.
  if (auto AIt = Img->RodataAnchorSeg.find(Addr);
      AIt != Img->RodataAnchorSeg.end()) {
    uint64_t RunStart = 0, RunEnd = 0;
    return rodataRunBounds(AIt->second, RunStart, RunEnd);
  }

  const Segment *Seg = Img->getSegmentFor(Addr);
  if (!Seg) {
    // One-past-end pointers are the only intentional unmapped constants.  They
    // are valid only when the owning run itself can be materialized.
    for (const auto &S : Img->Segments) {
      if (S.isExecutable() || S.isWritable() || S.Data.empty() ||
          S.Data.size() > std::numeric_limits<uint64_t>::max() - S.VA ||
          Addr != S.VA + S.Data.size() || segHasPtrRelocSlots(&S))
        continue;
      uint64_t RunStart = 0, RunEnd = 0;
      if (rodataRunBounds(S.VA, RunStart, RunEnd))
        return true;
    }
    for (const auto &S : Img->Segments) {
      // Reject ordinary unmapped integers before querying the relocation
      // tables of every writable segment in the image.
      const uint64_t Size = S.Size ? S.Size : S.Data.size();
      if (Addr < S.VA || Addr - S.VA != Size || !isMutableDataSeg(&S))
        continue;
      uint64_t RunStart = 0, RunEnd = 0;
      if (writableRunBounds(S.VA, RunStart, RunEnd))
        return true;
    }
    return false;
  }
  if (!Seg->isReadable())
    return false;

  if (OriginalImageStorageForSource && !Img->IsRelocatable)
    return true;

  // Objective-C runtime objects intentionally remain external identities and
  // therefore do not require file-backed bytes in the rebuilt module.
  if (isMachORuntimeDataAddress(*Img, Addr))
    return true;

  if (isMutableDataSeg(Seg)) {
    uint64_t RunStart = 0, RunEnd = 0;
    return writableRunBounds(Seg->VA, RunStart, RunEnd);
  }

  // Pointer-table mirrors and ordinary read-only/executable data both need an
  // actual byte at Addr.  Mirror construction may still discover a corrupt
  // relocation target and fail closed via FatalCodePointerResolution, but it
  // can never legitimately fall back to an unmapped or byte-less address.
  return Addr - Seg->VA < Seg->Data.size();
}

llvm::Constant *
MedLLVMEmitter::resolveLinkedAssemblyStorage(const MedVar &Address) {
  if (!Img || !Img->X86LinuxSites ||
      Img->X86LinuxSites->AssemblyLabels.empty() || !CurMedFunc ||
      CurMedFunc->SkippedSSA)
    return nullptr;
  // Do not infer a label from a numeric VA. Follow one displacement
  // through full-pointer transports (including i386's widened temporaries).
  const auto Word = Img->getPointerSize();
  if (Address.Size < Word ||
      (Address.isConst() && !isCodeAddressProvenance(Address.Provenance)))
    return nullptr;
  auto Base = Address;
  std::optional<uint64_t> Offset;
  llvm::SmallPtrSet<const MedOp *, 4> Seen;
  while (!Base.isConst()) {
    const auto *Def = lookupDef(Base);
    if (!Def || Def->Output.Size < Word ||
        addressProvenanceVarKey(Def->Output) != addressProvenanceVarKey(Base) ||
        !Seen.insert(Def).second)
      return nullptr;
    if (!Offset && Def->NumInputs == 2 && Def->Output.Size == Word &&
        (Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
        Def->RegistrationRoot == MedOp::RegistrationRootKind::None) {
      const auto IsOffset = [](const MedVar &V) {
        return V.isConst() && V.Provenance == ConstantAddressProvenance::Scalar;
      };
      const bool Subtract = Def->Opcode == NdOp::INT_SUB;
      const unsigned I = Subtract || IsOffset(Def->Inputs[1]) ? 1 : 0;
      const auto &Delta = Def->Inputs[I];
      if (!IsOffset(Delta) || Delta.Size != Word)
        return nullptr;
      Offset = Subtract ? -Delta.ConstVal : Delta.ConstVal;
      Base = Def->Inputs[1 - I];
      continue;
    }
    if (Def->Opcode != NdOp::COPY && Def->Opcode != NdOp::INT_ZEXT &&
        Def->Opcode != NdOp::SUBBYTES)
      return nullptr;
    const auto Input = pointerPreservingInput(*Def);
    if (!Input)
      return nullptr;
    Base = *Input;
  }
  if (Base.Size < Word || !isCodeAddressProvenance(Base.Provenance))
    return nullptr;
  const auto *Label =
      linkedAssemblyLabel(Img, Base.ConstVal, Base.AddressOwnerVA);
  if (!Label)
    return nullptr;
  // Explicitly selected functions already have a link identity. Otherwise
  // an interior label denotes bytes, not an inferred function declaration.
  llvm::Constant *Target = resolveLiftedFunctionEntry(Base.ConstVal);
  if (!Target) {
    std::string Name = Label->Name;
    qualifyELFLinkName(ELFLinkOwners, *Img, Base.ConstVal, Name);
    Target = externalDataDeclaration(
        *Img, *Mod, *Ctx, ImportedSymbolPlaceholders, Name, /*Weak=*/false);
  }
  if (!Offset)
    return Target;
  return llvm::ConstantExpr::getGetElementPtr(
      llvm::Type::getInt8Ty(*Ctx), Target,
      llvm::ConstantInt::get(llvm::IntegerType::get(*Ctx, Word * 8), *Offset));
}

llvm::Constant *
MedLLVMEmitter::tryResolveDirectGlobalDataAddress(const MedVar &Address,
                                                  uint16_t DataSizeHint) {
  if (!Img)
    return nullptr;

  uint64_t OwnedAddress = 0;
  uint64_t OwnerVA = InvalidVA;
  if (resolveMaterializableDataAddress(Address, OwnedAddress, &OwnerVA) &&
      OwnerVA != InvalidVA) {
    const unsigned AddressBits = Address.Size > 0 ? Address.Size * 8 : 64;
    if (isFrameRelativeDisplacement(OwnedAddress, AddressBits))
      return nullptr;
    if (llvm::Constant *Bytes =
            tryResolveDirectDataBytes(OwnedAddress, DataSizeHint, OwnerVA))
      return Bytes;
    return tryResolveOwnedGlobalData(OwnedAddress, OwnerVA, DataSizeHint);
  }

  // A numeric image fallback would detach this access from the label
  // that supplies the same address to arithmetic and other consumers.
  if (Img->X86LinuxSites)
    if (auto *Label = resolveLinkedAssemblyStorage(Address))
      return Label;

  // Mach-O/COFF i386 PIC commonly spells a direct data address as
  // `call $+5; pop reg; add displacement, reg; zext`.  The POP remains a real
  // memory operation in MedIR so an independently reachable POP cannot borrow
  // the call's PC.  Fold this expression only when LowIR's final CFG proof was
  // rebound to the exact post-SSA COPY output.  Constants in the arithmetic
  // must stay scalar, and exactly one authenticated get-PC root must reach the
  // result; this is not a general numeric constant tracer.
  auto traceAuthenticatedI386PicAddress = [&]() -> std::optional<uint64_t> {
    if (!CurMedFunc || TargetArch != Arch::X86 ||
        (Img->isELF() && Img->IsRelocatable) || Img->getPointerSize() != 4 ||
        Address.isConst())
      return std::nullopt;

    return foldAuthenticatedI386PicAddress(Address);
  };

  std::optional<uint64_t> NumericAddress =
      Address.isConst() ? std::optional<uint64_t>(Address.ConstVal)
                        : traceSSAConst(Address);
  // A completed REP address followed by a constant displacement is still a
  // direct access. Resolve the complete expression at this memory use, while
  // its register value remains in the original coordinate model.
  if (!NumericAddress)
    if (const MedOp *Def = lookupDef(Address);
        Def && (Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
        Def->NumInputs == 2 && traceSSAConst(Def->Inputs[0]) &&
        traceSSAConst(Def->Inputs[1]))
      NumericAddress = traceValueVA(Address);
  if (!NumericAddress)
    NumericAddress = traceAuthenticatedI386PicAddress();
  if (!NumericAddress && !usesOriginalImageStorage() &&
      TargetArch == Arch::AArch64 && Address.Size == 8 &&
      occurrenceHasAddressFragmentTaint(Address)) {
    // ADRP may survive a loop as a PHI of the same raw page, including resets
    // that re-materialize it. Complete its address at the memory use; the
    // unmapped page prefix itself never acquires a data-object identity.
    const MedOp *Def = lookupDef(Address);
    if (Def && Def->NumInputs == 2 &&
        (Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB)) {
      auto complete = [&](const MedVar &Base,
                          const MedVar &Offset) -> std::optional<uint64_t> {
        if (Offset.Size != 8 ||
            summarizeConstantProvenance(Offset).Model !=
                ConstantProvenanceSummary::ValueModel::Scalar)
          return std::nullopt;
        auto Delta = traceSSAConst(Offset);
        if (!Delta)
          return std::nullopt;
        auto Page = uniformAddressFragment(Base);
        if (!Page)
          return std::nullopt;
        return Def->Opcode == NdOp::INT_ADD ? *Page + *Delta : *Page - *Delta;
      };
      NumericAddress = complete(Def->Inputs[0], Def->Inputs[1]);
      if (!NumericAddress && Def->Opcode == NdOp::INT_ADD)
        NumericAddress = complete(Def->Inputs[1], Def->Inputs[0]);
    }
  }
  if (!NumericAddress)
    return nullptr;
  if (*NumericAddress == 0)
    return nullptr;
  const unsigned AddressBits = Address.Size > 0 ? Address.Size * 8 : 64;
  if (isFrameRelativeDisplacement(*NumericAddress, AddressBits))
    return nullptr;
  if (llvm::Constant *Bytes =
          tryResolveDirectDataBytes(*NumericAddress, DataSizeHint))
    return Bytes;
  return tryResolveGlobalData(*NumericAddress, DataSizeHint);
}

llvm::Constant *MedLLVMEmitter::tryResolveOwnedGlobalData(uint64_t Addr,
                                                          uint64_t OwnerVA,
                                                          uint16_t DataSizeHint,
                                                          bool WholeOwner) {
  if (!Img || OwnerVA == InvalidVA)
    return tryResolveGlobalData(Addr, DataSizeHint);

  if (llvm::Constant *Extern = objectExternDataAddress(
          *Img, *Mod, *Ctx, ImportedSymbolPlaceholders, Addr))
    return Extern;

  // An address the image's headers own, mapped or not, is the linker's
  // `__ImageBase`.
  if (OwnerVA == Img->Base && Img->PEHeaderBytes)
    return tryResolveImageHeaderData(Addr, OwnerVA);

  if (linkedGlobalPointerAnchor(*Img, Addr) == OwnerVA) {
    if (auto *GOT = tryResolveGlobalData(OwnerVA, Img->getPointerSize()))
      return llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(*Ctx), GOT,
          llvm::ConstantInt::get(sizeToType(Img->getPointerSize()),
                                 Addr - OwnerVA));
    return nullptr;
  }

  // A linked AArch64 page can start before its first mapped byte. Its
  // original-image address is still complete, including through an owned
  // relation; the ordinary segment bounds below apply to other addresses.
  if (Addr == OwnerVA && isOriginalImagePageBase(OwnerVA))
    if (auto [Storage, Base] = originalImageStorage(OwnerVA); Storage)
      return llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(*Ctx), Storage,
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Addr - Base));

  const Segment *OwnerSeg = Img->getSegmentFor(OwnerVA);
  if (!OwnerSeg || !OwnerSeg->isReadable())
    return nullptr;
  const Section *OwnerSec = Img->getSectionFor(OwnerVA);
  // The loader gives a target in no section its segment as owner
  // (classifyPointerRelocationAddress), and a segment can start where its
  // first section does: a gap target the segment owns (a section's
  // one-past-the-end, as Go's moduledata edata) is not that section's.
  if (OwnerSec && OwnerVA == OwnerSeg->VA && !Img->getSectionFor(Addr) &&
      Img->getSegmentFor(Addr) == OwnerSeg)
    OwnerSec = nullptr;
  const uint64_t OwnerBegin = OwnerSec ? OwnerSec->VA : OwnerSeg->VA;
  const uint64_t OwnerSize = OwnerSec ? OwnerSec->Size : OwnerSeg->Size;
  if (OwnerSize > InvalidVA - OwnerBegin)
    return nullptr;
  const uint64_t OwnerEnd = OwnerBegin + OwnerSize;

  // i386 GOTOFF may encode `symbol + negative bias`, placing the folded
  // numeric base immediately before its read-only owner.  The loader records
  // that relation explicitly; honor it before the ordinary inclusive owner
  // range check so the owner metadata does not accidentally disable the
  // established negative-anchor route.
  if (auto Anchor = Img->RodataAnchorSeg.find(Addr);
      Anchor != Img->RodataAnchorSeg.end() && Anchor->second == OwnerSeg->VA) {
    auto [RunGV, RunStart] = embedRodataRun(Anchor->second);
    if (!RunGV)
      return nullptr;
    auto *I64 = llvm::Type::getInt64Ty(*Ctx);
    auto *Off = llvm::ConstantInt::get(I64, Addr - RunStart);
    return llvm::ConstantExpr::getGetElementPtr(llvm::Type::getInt8Ty(*Ctx),
                                                RunGV, Off);
  }

  if (Addr < OwnerBegin || Addr > OwnerEnd)
    return nullptr;

  if (auto [Storage, Base] = originalImageStorage(OwnerVA); Storage)
    return llvm::ConstantExpr::getGetElementPtr(
        llvm::Type::getInt8Ty(*Ctx), Storage,
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Addr - Base));

  // Interior addresses keep every established special case (Objective-C
  // runtime identities, compact strings, pointer mirrors).  The owner-aware
  // path is required when zero denotes NOBITS storage or when one-past lands
  // in another section and value-only lookup would choose that neighbour.
  const Section *NumericSec = Img->getSectionFor(Addr);
  if ((!WholeOwner || isMachORuntimeDataAddress(*Img, Addr)) &&
      Addr < OwnerEnd && NumericSec == OwnerSec &&
      !(Addr == 0 && !Img->hasObjectDataProvenance(0)))
    if (llvm::Constant *Direct = tryResolveGlobalData(Addr, DataSizeHint))
      return Direct;

  llvm::GlobalVariable *RunGV = nullptr;
  uint64_t RunStart = 0;
  if (isMutableDataSeg(OwnerSeg)) {
    std::tie(RunGV, RunStart) = embedWritableRun(OwnerSeg->VA);
  } else if (segHasPtrRelocSlots(OwnerSeg)) {
    uint64_t OutVA = 0;
    llvm::Constant *Table =
        buildCodePtrSegmentGlobal(OwnerSeg->VA, OutVA, OwnerVA);
    RunGV = llvm::dyn_cast_or_null<llvm::GlobalVariable>(Table);
    RunStart = OutVA;
  } else if (OwnerSeg->isExecutable()) {
    std::tie(RunGV, RunStart) = embedExecSegmentRun(OwnerSeg);
    // The owner's data run, which holds the address through one past it.
    if (!RunGV) {
      std::tie(RunGV, RunStart) = embedExecDataRun(OwnerSeg, OwnerVA);
      if (RunGV &&
          (Addr < RunStart ||
           Addr - RunStart > llvm::cast<llvm::ArrayType>(RunGV->getValueType())
                                 ->getNumElements()))
        RunGV = nullptr;
    }
  } else {
    std::tie(RunGV, RunStart) = embedRodataRun(OwnerSeg->VA);
  }
  if (!RunGV)
    return nullptr;

  auto *I64 = llvm::Type::getInt64Ty(*Ctx);
  auto *Off = llvm::ConstantInt::get(I64, Addr - RunStart);
  return llvm::ConstantExpr::getGetElementPtr(llvm::Type::getInt8Ty(*Ctx),
                                              RunGV, Off);
}

llvm::Constant *MedLLVMEmitter::tryResolveGlobalData(uint64_t Addr,
                                                     uint16_t DataSizeHint) {
  // A physical device address must not be rebound to a private copy of
  // the file bytes, even when a ROM segment covers the same address.
  if (Img && Img->ARMGameBoyAdvance &&
      Img->mayAccessDeviceMemory(Addr, DataSizeHint ? DataSizeHint : 1))
    return nullptr;
  // The headers are the linker's `__ImageBase`, also in the original image
  // storage, which only spans them when the loader maps them.
  if (Img && Img->imageBaseOffset(Addr))
    return tryResolveImageHeaderData(Addr);
  if (Img)
    if (llvm::Constant *Extern = objectExternDataAddress(
            *Img, *Mod, *Ctx, ImportedSymbolPlaceholders, Addr))
      return Extern;
  if (Addr != 0)
    if (auto [Storage, Base] = originalImageStorage(Addr); Storage)
      return llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(*Ctx), Storage,
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Addr - Base));
  if (!canResolveGlobalDataConstant(Addr))
    return nullptr;

  auto CacheIt = GlobalDataCache.find(Addr);
  if (CacheIt != GlobalDataCache.end()) {
    // A genuine multi-byte data load must not reuse a C-string interpretation
    // cached from an earlier address-taken (size-0) access: the region is a
    // table whose string view was truncated at its first NUL byte.  Re-resolve.
    if (!((DataSizeHint > 1 || IdentityPreservingDataAddrs->count(Addr)) &&
          StringDataAddrs.count(Addr)))
      return CacheIt->second;
    StringDataAddrs.erase(Addr);
    GlobalDataCache.erase(Addr);
  }

  // A GOTOFF-folded rodata table base the loader anchored to a specific rodata
  // segment (it folds to `table - min_case*stride`, landing before that
  // segment, often inside .text — so getSegmentFor would pick the wrong
  // segment).  Pin it to the anchored segment's embedded global with a flat —
  // possibly negative — byte offset; the runtime index added to this base
  // brings the effective address back inside the table.
  if (auto AIt = Img->RodataAnchorSeg.find(Addr);
      AIt != Img->RodataAnchorSeg.end()) {
    auto [RunGV, RunStart] = embedRodataRun(AIt->second);
    if (RunGV) {
      int64_t Off = static_cast<int64_t>(Addr) - static_cast<int64_t>(RunStart);
      auto *GEP = llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(*Ctx), RunGV,
          llvm::ConstantInt::getSigned(llvm::Type::getInt64Ty(*Ctx), Off));
      GlobalDataCache[Addr] = GEP;
      return GEP;
    }
  }

  // A one-past-the-end pointer into a read-only rodata table (`&tab[N]`, the
  // loop-bound `for (p = tab; p < tab + N; ...)`) lands exactly on the segment
  // end, which getSegmentFor rejects.  When such a table is symbolized to its
  // recompiled run, the bound must be symbolized too — `tab + N` to the run's
  // one-past-end GEP — so a pointer comparison `p < tab + N` stays in the same
  // addressing model as the recompiled pointers; left as the original VA it
  // mixes models and the comparison fires at the wrong element.  Only when no
  // other mapped segment begins here and the table carries no relocated pointer
  // slots (those use the mirror path).
  if (!Img->getSegmentFor(Addr)) {
    for (const auto &S : Img->Segments) {
      if (S.isExecutable() || S.isWritable() || S.Data.empty())
        continue;
      if (Addr < S.VA || Addr - S.VA != S.Data.size() ||
          segHasPtrRelocSlots(&S))
        continue;
      if (auto [RunGV, RunStart] = embedRodataRun(S.VA); RunGV) {
        int64_t Off =
            static_cast<int64_t>(Addr) - static_cast<int64_t>(RunStart);
        auto *GEP = llvm::ConstantExpr::getGetElementPtr(
            llvm::Type::getInt8Ty(*Ctx), RunGV,
            llvm::ConstantInt::getSigned(llvm::Type::getInt64Ty(*Ctx), Off));
        GlobalDataCache[Addr] = GEP;
        return GEP;
      }
    }
  }

  // A one-past-the-end pointer of a WRITABLE mutable segment (`&G[N]`, the walk
  // bound `for (p = G; p < G + N; p++)`): symbolize to the whole-segment
  // writable run's one-past-end GEP so a `p < &G[N]` comparison stays in the
  // recompiled- pointer model the walked pointer (init `&G`, reset `&G`)
  // already uses; left raw it mixes models and the bound fires at the wrong
  // element (the ptrcmp family).  Reuses the same cohesive embedWritableRun the
  // interior accesses use.
  if (!Img->getSegmentFor(Addr)) {
    for (const auto &S : Img->Segments) {
      const uint64_t Size = S.Size ? S.Size : S.Data.size();
      if (Addr < S.VA || Addr - S.VA != Size || !isMutableDataSeg(&S))
        continue;
      if (auto [RunGV, RunStart] = embedWritableRun(S.VA); RunGV) {
        int64_t Off =
            static_cast<int64_t>(Addr) - static_cast<int64_t>(RunStart);
        auto *GEP = llvm::ConstantExpr::getGetElementPtr(
            llvm::Type::getInt8Ty(*Ctx), RunGV,
            llvm::ConstantInt::getSigned(llvm::Type::getInt64Ty(*Ctx), Off));
        GlobalDataCache[Addr] = GEP;
        return GEP;
      }
    }
  }

  auto *Seg = Img->getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable())
    return nullptr;

  // Objective-C metadata is live runtime state, not ordinary image data.
  // dyld fixes its class/selector/CFString pointers in place and libobjc keeps
  // referring to those original objects.  Copying an __objc_* object into the
  // generated segment (or, worse, classifying its pointer-looking bytes as a
  // compact string) creates a second identity whose isa/descriptor fields are
  // still encoded for the on-disk image.  Keep every direct reference into
  // these sections anchored at its original VA; the patch resolver turns the
  // synthetic symbol back into that slid address.
  if (isMachORuntimeDataAddress(*Img, Addr)) {
    std::string Name = makeNdDataSymbol(Addr);
    llvm::GlobalVariable *GV = Mod->getNamedGlobal(Name);
    if (!GV)
      GV = new llvm::GlobalVariable(
          *Mod, llvm::Type::getInt8Ty(*Ctx), /*isConstant=*/false,
          llvm::GlobalValue::ExternalLinkage, /*Initializer=*/nullptr, Name);
    GV->setDSOLocal(true);
    GlobalDataCache[Addr] = GV;
    return GV;
  }

  // Writable data (.data / .bss): recreate the WHOLE segment as one cohesive
  // mutable global and GEP into it, so this direct access aliases every other
  // access into the segment — crucially the runtime-indexed loads/stores routed
  // through tryResolveWritableData.  Per-access globals (the previous behavior)
  // diverged from those indexed accesses, splitting one mutable object across
  // several disjoint recompiled globals and dropping stores.  RELRO / pointer-
  // table segments are excluded (isMutableDataSeg) — those keep their existing
  // pointer-table handling.
  if (isMutableDataSeg(Seg)) {
    if (auto [RunGV, RunStart] = embedWritableRun(Seg->VA); RunGV) {
      auto *I64 = llvm::Type::getInt64Ty(*Ctx);
      auto *Off = llvm::ConstantInt::getSigned(
          I64, static_cast<int64_t>(Addr) - static_cast<int64_t>(RunStart));
      auto *GEP = llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(*Ctx), RunGV, Off);
      GlobalDataCache[Addr] = GEP;
      return GEP;
    }
    return nullptr;
  }

  // A non-mutable segment carrying relocated pointer slots (a `.data.rel.ro`
  // pointer table loaded whole into a stack array, or a string-pointer table):
  // mirror it through buildCodePtrSegmentGlobal so each pointer slot is
  // relocated to its recompiled target, then GEP to the requested byte offset.
  // Embedding the raw post-link bytes would bake in stale absolute target VAs
  // the loaded pointers dereference into unmapped memory (the `int*[]={&A,&B}`
  // table clang materializes for a local pointer array loaded whole).  If the
  // A relocation-proven executable target that cannot resolve is a hard
  // emission failure: falling through to the verbatim embed would reintroduce
  // the stale original VA this boundary exists to eliminate.
  if (segHasPtrRelocSlots(Seg)) {
    uint64_t SegOut = 0;
    if (llvm::Constant *Tbl = buildCodePtrSegmentGlobal(
            Seg->VA, SegOut, /*InCodeObjectAddr=*/Addr)) {
      // GEP relative to the mirror's run base (SegOut), which may start before
      // Seg->VA when the run extends backward over an adjacent read-only
      // neighbour.
      auto *I64 = llvm::Type::getInt64Ty(*Ctx);
      auto *GEP = llvm::ConstantExpr::getGetElementPtr(
          llvm::Type::getInt8Ty(*Ctx), Tbl,
          llvm::ConstantInt::getSigned(I64, static_cast<int64_t>(Addr) -
                                                static_cast<int64_t>(SegOut)));
      GlobalDataCache[Addr] = GEP;
      return GEP;
    }
    if (FatalCodePointerResolution)
      return nullptr;
  }

  size_t Off = static_cast<size_t>(Addr - Seg->VA);
  if (Off >= Seg->Data.size())
    return nullptr;

  // A data object among code holds relocated pointers (GNU ld's
  // __CTOR_LIST__) that only the code segment's pointer-table mirror
  // relocates.  Without that mirror, past the embedding limit, every copy
  // below starts at Addr and takes at most kMaxEmbeddedDataLen bytes; one
  // that reaches such a pointer would keep its original address.
  if (Seg->isExecutable()) {
    const uint64_t PtrSz = Img->getPointerSize();
    const uint64_t Begin = Addr - std::min<uint64_t>(Addr, PtrSz - 1);
    const uint64_t End = Addr + std::min<uint64_t>(Seg->Data.size() - Off,
                                                   limits::kMaxEmbeddedDataLen);
    auto reaches = [&](const std::set<uint64_t> &Slots) {
      auto It = Slots.lower_bound(Begin);
      return It != Slots.end() && *It < End;
    };
    if (PtrSz != 0 &&
        (reaches(Img->CodePtrRelocSlots) || reaches(Img->DataPtrRelocSlots))) {
      if (!FatalDataPointerResolution)
        syncError() << "med_llvm_emitter: data at 0x" << llvm::utohexstr(Addr)
                    << " among code holds a relocated pointer its code "
                       "segment cannot mirror; refusing stale-address "
                       "fallback\n";
      FatalDataPointerResolution = true;
      return nullptr;
    }
  }

  const uint8_t *Start = Seg->Data.data() + Off;
  size_t MaxLen = Seg->Data.size() - Off;

  size_t StrLen = 0;
  bool IsString = false;
  // Only attempt C-string classification for byte-oriented accesses (an
  // address-taken pointer with no known width, or a single-byte load).  A
  // known multi-byte access width (a 2/4/8/16-byte scalar or SIMD load) means
  // this constant is *data*, not a NUL-terminated string: classifying it as a
  // string truncates at the first 0x00 byte and silently corrupts wide loads.
  // e.g. `pxor (%rip), %xmm` reads a 16-byte SIMD vector whose lanes contain
  // zero bytes (a per-lane constant such as {0, k, 2k, 3k}); truncating it to
  // the leading printable bytes yields a 3-byte ".str" and a garbage i128.
  // Such loads must resolve to the raw embedded data path below.
  if (DataSizeHint <= 1) {
    constexpr size_t kMaxStringScanLen = limits::kMaxStringScanLen;
    for (size_t I = 0; I < MaxLen && I < kMaxStringScanLen; ++I) {
      if (Start[I] == 0) {
        IsString = (StrLen >= 2);
        break;
      }
      uint8_t C = Start[I];
      if ((C >= 0x20 && C < 0x7F) || C == '\n' || C == '\r' || C == '\t' ||
          C >= 0x80)
        StrLen++;
      else
        break;
    }
  }

  // An induction-pointer C-string base resolves to the ONE canonical rodata run
  // global (the embedRodataRun path below), not a private `.str` copy, so every
  // base materialization of the walked pointer (`&W`, `&W+1`, …) lands in the
  // same global at consistent offsets and the merged pointer is uniform.  A
  // lone-string access (not an induction base) keeps the compact `.str` copy.
  // A compact `.str` copy is only correct when Addr is the START of a
  // NUL-terminated string (the segment start, or the byte before it is a
  // terminator).  An INTERIOR string address (`&W[k]`, k>0, mid-string) walked
  // backward needs the whole string, not a suffix copy starting at the interior
  // byte; route it to the contiguous run global below so the full layout is
  // preserved (i386/ARM32 PIC interior string pointer, #490).
  bool AtStringStart = (Off == 0) || (Seg->Data[Off - 1] == 0);
  // A sized data symbol (a const array/table) extending beyond the would-be
  // string is data, not a NUL-terminated string: its bytes merely begin with a
  // printable run plus an embedded 0 (e.g. `const unsigned tab[]` whose first
  // element's low bytes are ASCII).  A truncated `.str` copy drops the rest of
  // the table, so a pointer walked across it reads past the copy — i386/ARM32
  // -O0 spills the induction pointer to the stack, hiding the walk from
  // isInductionRodataStringBase, so honor the symbol's real size here too.
  bool SizedObjectBeyondString = Img->dataObjectSizeAt(Addr) > StrLen + 1;
  // A relocated pointer slot can begin with printable low address bytes and an
  // early NUL (for example a Mach-O VTT entry).  Its address identity matters:
  // turning it into an unnamed compact string lets LLVM merge/rename it and
  // leaves patched code pointing at copied, unrebased pointer bytes.
  bool IsRelocatedPointerSlot =
      Img->CodePtrRelocSlots.count(Addr) != 0 ||
      Img->DataPtrRelocSlots.count(Addr) != 0 ||
      EffectiveImportStorageSlots.count(Addr) != 0 ||
      ConflictingImportStorageSlots.count(Addr) != 0 ||
      ExternalFunctionPointerSlots.count(Addr) != 0 ||
      Img->hasRuntimeCallablePointerSlotAt(Addr);
  bool IsInductionStringBase = isInductionRodataStringBase(Addr);
  if (IsString && StrLen > 0 && AtStringStart && !SizedObjectBeyondString &&
      !IsRelocatedPointerSlot && !IsInductionStringBase &&
      !IdentityPreservingDataAddrs->count(Addr)) {
    std::string StrVal(reinterpret_cast<const char *>(Start), StrLen);
    auto *StrConst = llvm::ConstantDataArray::getString(*Ctx, StrVal, true);
    // In mergeable (sharded) mode the name must be a pure function of the
    // address (not a per-emitter counter) and the linkage linkonce_odr, so the
    // same string materialized by two shards collapses to one symbol; the
    // content at a given VA is identical, so the merge is ODR-safe.  Standalone
    // mode keeps the private, counter-named form (byte-identical to before).
    std::string StrName =
        MergeableGlobals
            ? ((kNdDataPrefix + llvm::utohexstr(Addr)).str() + ".str")
            : (".str." + std::to_string(GlobalStrCounter++));
    auto *GV = new llvm::GlobalVariable(
        *Mod, StrConst->getType(), true,
        MergeableGlobals ? llvm::GlobalValue::LinkOnceODRLinkage
                         : llvm::GlobalValue::PrivateLinkage,
        StrConst, StrName);
    GV->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    markSharedLocal(GV);
    GV->setAlignment(llvm::Align(1));

    auto *Zero = llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    llvm::Constant *Indices[] = {Zero, Zero};
    auto *GEP = llvm::ConstantExpr::getInBoundsGetElementPtr(
        StrConst->getType(), GV, Indices);
    GlobalDataCache[Addr] = GEP;
    StringDataAddrs.insert(Addr);
    return GEP;
  }

  std::string SymName = (kNdDataPrefix + llvm::utohexstr(Addr)).str();

  uint16_t TypeSize = 0;
  if (const auto *Sym = Img->findSymbolAt(Addr)) {
    if (Sym->Size > 0 && Sym->Size <= 8 && llvm::isPowerOf2_64(Sym->Size))
      TypeSize = static_cast<uint16_t>(Sym->Size);
  }
  if (TypeSize == 0 && DataSizeHint > 0 && DataSizeHint <= 8 &&
      llvm::isPowerOf2_64(DataSizeHint))
    TypeSize = DataSizeHint;
  if (TypeSize == 0) {
    auto HintIt = DataSizeHints.find(Addr);
    if (HintIt != DataSizeHints.end() && HintIt->second > 0 &&
        HintIt->second <= 8 && llvm::isPowerOf2_64(HintIt->second))
      TypeSize = HintIt->second;
  }

  bool IsConst = !Seg->isWritable();

  // Read-only, non-executable data (.rodata): represent the WHOLE segment run
  // as one embedded global and GEP to the byte offset, for ANY offset and
  // access width — not only MaxLen>=4 multi-byte loads.  An interior pointer
  // near the segment end (`&bc[last]`, MaxLen<4) that is later walked with a
  // negative stride must stay anchored to the contiguous run global; a
  // standalone per-address copy isolates it so the backward walk reads unmapped
  // memory before it (i386/ARM32 PIC revwalk).  embedRodataRun returns null
  // when the run exceeds the embed cap, falling through to the per-constant
  // paths below.
  if (IsConst && !Seg->isExecutable()) {
    if (auto [RunGV, RunStart] = embedRodataRun(Seg->VA); RunGV) {
      auto *I64 = llvm::Type::getInt64Ty(*Ctx);
      auto *Zero = llvm::ConstantInt::get(I64, 0);
      llvm::Constant *Indices[] = {
          Zero, llvm::ConstantInt::get(I64, Addr - RunStart)};
      auto *GEP = llvm::ConstantExpr::getInBoundsGetElementPtr(
          RunGV->getValueType(), RunGV, Indices);
      GlobalDataCache[Addr] = GEP;
      return GEP;
    }
    // Every materialization of a walked C-string pointer must name one
    // canonical global.  A suffix/per-constant copy would appear valid near
    // Addr but the recurrent pointer would eventually leave that copy, and
    // sibling PHI arms could name different objects.  Reject the module when
    // the complete read-only run exceeds the embedding contract.
    if (IsInductionStringBase) {
      if (!FatalDataPointerResolution)
        syncError() << "med_llvm_emitter: induction string constant 0x"
                    << llvm::utohexstr(Addr) << " in " << CurMedFunc->Name
                    << " has no canonical read-only run; refusing "
                       "stale-address fallback\n";
      FatalDataPointerResolution = true;
      return nullptr;
    }
  }

  // A `.text`-embedded literal pool (ARM32 NEON constant pool, x86/i386 PIC
  // anchor) lives in an executable segment past the code (Off>0).  Embed the
  // segment once and GEP to the byte offset — the executable-segment dual of
  // the rodata run above.  Without it each `vldr`/`adr` load fell through to
  // the per-constant `[Addr, segment_end]` copy below, duplicating the pool
  // O(N) times (one overlapping global per load → tens of KB of `.rodata`).
  if (IsConst && Seg->isExecutable() && Off > 0) {
    auto [RunGV, RunStart] = embedExecSegmentRun(Seg);
    // A segment past the embed cap keeps its data sections together still:
    // Mach-O's __TEXT holds __const and Go's __gopclntab beside __text.
    if (!RunGV)
      std::tie(RunGV, RunStart) = embedExecDataRun(Seg, Addr);
    if (RunGV) {
      auto *I64 = llvm::Type::getInt64Ty(*Ctx);
      auto *Zero = llvm::ConstantInt::get(I64, 0);
      llvm::Constant *Indices[] = {
          Zero, llvm::ConstantInt::get(I64, Addr - RunStart)};
      auto *GEP = llvm::ConstantExpr::getInBoundsGetElementPtr(
          RunGV->getValueType(), RunGV, Indices);
      GlobalDataCache[Addr] = GEP;
      return GEP;
    }
  }

  if (IsConst && MaxLen >= 4 && (Off > 0 || !Seg->isExecutable())) {
    auto *I64 = llvm::Type::getInt64Ty(*Ctx);
    auto *Zero = llvm::ConstantInt::get(I64, 0);
    // For a pure read-only data segment (.rodata, non-executable), embed the
    // WHOLE segment exactly once and GEP into it at `Off`.  Previously each
    // constant embedded its own `[Addr, segment_end]` copy, duplicating the
    // segment O(N) times — e.g. 96 references into a ~1.2 KB rodata produced a
    // ~67 KB recompiled .rodata that overflowed the emulator's mapping and
    // faulted (UC_ERR_READ_UNMAPPED).
    size_t SegLen =
        std::min(Seg->Data.size(), size_t(limits::kMaxEmbeddedDataLen));
    if (Off < SegLen) {
      // Embed the contiguous run of read-only data segments (preserving
      // relative layout) so a PC-relative reference that crosses a section
      // boundary — a switch-to-string `.rodata` offset table pointing into
      // `.rodata.str1.1` — stays valid.  A lone rodata segment yields a run of
      // just itself, so this is byte-identical to the prior single-segment
      // embed for the common case.
      if (auto [RunGV, RunStart] = embedRodataRun(Seg->VA); RunGV) {
        uint64_t RunOff = Addr - RunStart;
        llvm::Constant *Indices[] = {Zero, llvm::ConstantInt::get(I64, RunOff)};
        auto *GEP = llvm::ConstantExpr::getInBoundsGetElementPtr(
            RunGV->getValueType(), RunGV, Indices);
        GlobalDataCache[Addr] = GEP;
        return GEP;
      }
    }
    // Executable-segment literal pools, or offsets beyond the embed cap: keep
    // the per-constant embedded copy starting at `Addr`.
    size_t EmbedLen = std::min(MaxLen, size_t(limits::kMaxEmbeddedDataLen));
    auto *ArrTy = llvm::ArrayType::get(llvm::Type::getInt8Ty(*Ctx), EmbedLen);
    auto *Init = llvm::ConstantDataArray::get(
        *Ctx, llvm::ArrayRef<uint8_t>(Start, EmbedLen));
    auto *GV = new llvm::GlobalVariable(*Mod, ArrTy, true, dataLinkage(), Init,
                                        SymName + section_names::elf::Rodata);
    // The copy starts at Addr: aligned as Addr is, an aligned access to it
    // stays aligned.
    GV->setAlignment(
        llvm::Align(uint64_t(1) << llvm::countr_zero(
                        Addr | limits::kMaxEmbeddedDataAlignment)));
    markSharedLocal(GV);
    llvm::Constant *Indices[] = {Zero, Zero};
    auto *GEP =
        llvm::ConstantExpr::getInBoundsGetElementPtr(ArrTy, GV, Indices);
    GlobalDataCache[Addr] = GEP;
    return GEP;
  }

  // The data IS present in the segment (Off < Data.size(), checked above), but
  // the embedded-array path was skipped — most commonly a small constant (e.g.
  // an i16) near the END of the rodata segment, where MaxLen < 4 fails the
  // `MaxLen >= 4` guard.  Previously this fell through to an *external*
  // (data-less) declaration, which the backend lowers to a reference to an
  // undefined symbol → an unmapped address → UC_ERR_READ_UNMAPPED at runtime
  // (e.g. clang's `*2.0f` / FP constant tail in VectorAlgo8).  Emit the actual
  // bytes as an internal constant so the value travels with the recompiled obj.
  {
    size_t NBytes = (TypeSize > 0)
                        ? std::min(static_cast<size_t>(TypeSize), MaxLen)
                        : MaxLen;
    if (NBytes >= 1) {
      auto *ArrTy = llvm::ArrayType::get(llvm::Type::getInt8Ty(*Ctx), NBytes);
      auto *Init = llvm::ConstantDataArray::get(
          *Ctx, llvm::ArrayRef<uint8_t>(Start, NBytes));
      // NBytes depends on the access width (a symbol/size hint), so the SAME
      // address may embed a different length in two shards.  In mergeable mode
      // fold the length into the name so two globals only ever share a name
      // when they share content (ODR-safe); standalone mode keeps the plain
      // per-address name (one emitter, one length).
      std::string GName = MergeableGlobals
                              ? (SymName + "." + llvm::utostr(NBytes) +
                                 section_names::elf::Rodata)
                              : (SymName + section_names::elf::Rodata);
      auto *GV = new llvm::GlobalVariable(*Mod, ArrTy, IsConst, dataLinkage(),
                                          Init, GName);
      unsigned Al = (TypeSize > 0 && TypeSize <= 16) ? TypeSize : 1;
      GV->setAlignment(llvm::Align(Al));
      markSharedLocal(GV);
      auto *Zero = llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
      llvm::Constant *Indices[] = {Zero, Zero};
      auto *GEP =
          llvm::ConstantExpr::getInBoundsGetElementPtr(ArrTy, GV, Indices);
      GlobalDataCache[Addr] = GEP;
      return GEP;
    }
  }

  llvm::Type *DataTy =
      TypeSize > 0 ? sizeToType(TypeSize) : llvm::Type::getInt8Ty(*Ctx);

  auto *GV = new llvm::GlobalVariable(*Mod, DataTy, IsConst,
                                      llvm::GlobalValue::ExternalLinkage,
                                      nullptr, SymName);
  GV->setDSOLocal(true);
  GlobalDataCache[Addr] = GV;
  return GV;
}

} // namespace neverd
