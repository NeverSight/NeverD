//===- MedLLVMCodePtrResolve.cpp - Code-pointer resolution -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Code/data-pointer table mirroring and code-reference resolution for
/// MedLLVMEmitter.
///
//===----------------------------------------------------------------------===//

#include "../../../safety/StackSlotFlow.h"
#include "../../AArch64OriginalMemory.h"
#include "../../ELFLinkNames.h"
#include "../../RelocatedCodePointer.h"
#include "../AArch64/LinuxCallDeclaration.h"
#include "../data/MedLLVMFailureSnapshot.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSSourceCompiler.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LLVMSourceCallValue.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/X86/AnalysisDispatch.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedAnalysisDispatch.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DataSectionRun.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/PowerPCABI.h"
#include "neverd/loader/MachO/FunctionBody.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/iterator_range.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/MathExtras.h"

#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// STOS writes its accumulator to memory, never into the completed cursor
/// or count. Its emitter resolves the fill independently. Keep tracing the
/// actual address and count; in particular SCAS is not a store.
bool isRepStoreFill(const MedOp &Op, unsigned Input, Arch A) {
  return Input == 3 && Op.Opcode == NdOp::INTRINSIC && Op.Inputs[0].isConst() &&
         Op.Inputs[0].ConstVal ==
             static_cast<unsigned>(Intrinsic::X86RepStosState) &&
         x86RepShapeIsValid(Intrinsic::X86RepStosState, x86RepMedShape(Op, A));
}

// Values consumed by emitter records, outside ordinary operation operands.
// Both table-load omission and address-operation omission must see these uses.
bool visitMedAuxiliaryUses(const MedFunc &Func,
                           llvm::function_ref<void(const MedVar &)> Visit,
                           llvm::function_ref<bool(uint64_t)> Consume) {
  auto use = [&](const MedVar &Value) {
    if (!Consume(1))
      return false;
    Visit(Value);
    return true;
  };
  for (const MedCallInfo &Call : Func.CallInfos) {
    if (!Consume(1))
      return false;
    for (const MedVar &Arg : Call.Args)
      if (!use(Arg))
        return false;
  }
  for (const auto &[Key, Plan] : Func.SwitchSelectorPlans) {
    (void)Key;
    if (!Consume(1) || !use(Plan.Selector) || !use(Plan.Condition))
      return false;
    for (const auto &[Edge, Selector] : Plan.EdgeSelectors) {
      (void)Edge;
      if (!use(Selector))
        return false;
    }
  }
  for (const MedScalarAddressModel &Model : Func.ScalarAddressModels)
    if (!use(Model.Value))
      return false;
  for (const MedI386GetPcModel &Model : Func.I386GetPcModels)
    if (!use(Model.Output) || !use(Model.Value))
      return false;
  for (const MedStructReturnCandidate &Candidate :
       Func.StructReturnCandidates) {
    if (!Consume(1))
      return false;
    for (const MedVar &Field : Candidate.Fields)
      if (!use(Field))
        return false;
  }
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (!use(Clobber.PreservedInput))
      return false;
  return true;
}

} // namespace

bool MedLLVMEmitter::preservesRegistrationImageStorage(uint64_t Begin,
                                                       uint64_t End) const {
  return Begin < End && llvm::any_of(
                            PreservedRegistrationImageStorageRanges,
                            [&](const auto &Range) {
                              return Range.Begin < End && Begin < Range.End;
                            });
}

MedLLVMEmitter::PointerRunStorageContract
MedLLVMEmitter::pointerRunStorageContract(uint64_t Begin, uint64_t End) const {
  if (!Img || Begin >= End)
    return {};
  const bool Registration =
      (TargetArch == Arch::X86 && TargetFormat == BinaryFormat::COFF &&
       llvm::any_of(Img->ExceptionMetadata.Functions,
                    [&](const auto &EH) {
                      return EH.Registration &&
                             EH.Registration->ScopeTableVA >= Begin &&
                             EH.Registration->ScopeTableVA < End;
                    })) ||
      preservesRegistrationImageStorage(Begin, End);
  const unsigned Width = Img->getPointerSize();
  const bool Runtime =
      Width &&
      llvm::any_of(Img->RuntimeCallablePointerSlots, [&](const auto &Slot) {
        return Slot.SlotVA >= Begin && Slot.SlotVA < End &&
               Width <= End - Slot.SlotVA;
      });
  return {Registration || Runtime, Registration};
}

bool MedLLVMEmitter::pointerRunHasOriginalStorage(uint64_t RunStart) const {
  if (completePointerMirrorRun(RunStart) != std::optional<uint64_t>(RunStart))
    return false;
  uint64_t Begin = 0, End = 0;
  readOnlyAfterRelocRun(Img->getSegmentFor(RunStart), Begin, End);
  return Begin == RunStart &&
         pointerRunStorageContract(Begin, End).OriginalStorage;
}

bool MedLLVMEmitter::hasAuthenticatedFunctionEntryVA(va_t Address) const {
  return EmittedFuncNames.count(Address) != 0 ||
         (Img && Img->isFunctionEntryCandidateAt(Address) &&
          Img->isImportStubAt(Address));
}

llvm::Function *MedLLVMEmitter::resolveLiftedFunctionEntry(va_t Address) const {
  if (!Mod)
    return nullptr;

  if (auto NameIt = EmittedFuncNames.find(Address);
      NameIt != EmittedFuncNames.end())
    if (llvm::Function *Function = Mod->getFunction(NameIt->second))
      return Function;

  // FuncNames intentionally mixes code entries with import bind/IAT slots.
  // Only an executable veneer authenticated by the loader may use an import
  // name as a function-entry identity; a data slot stays data even if a
  // same-named declaration already exists in the module.
  if (!hasAuthenticatedFunctionEntryVA(Address))
    return nullptr;
  if (auto NameIt = FuncNames.find(Address); NameIt != FuncNames.end())
    return Mod->getFunction(NameIt->second);
  return nullptr;
}

llvm::Constant *MedLLVMEmitter::resolveLiftedCodeAddress(va_t Address) {
  // A continuation a Microsoft catch funclet returns is the number its
  // parent's switch compares (emitSourceMsvcCxx), whatever code is there.
  if (isSourceMsvcContinuation(Address))
    return llvm::ConstantExpr::getIntToPtr(
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Address),
        llvm::PointerType::get(*Ctx, 0));
  // Address-of code in an original-image view keeps the image's byte layout.
  // A newly compiled block label plus an old PC-relative displacement would
  // point into unrelated storage. Direct calls still resolve function entries
  // through their separate callable-identity path, and so does the address
  // of an authenticated function entry, as getVar resolves a role-neutral one:
  // its number names nothing in the image that runs, and a Go func value's
  // code word, which a function that never returns stores and never calls,
  // holds it.
  if (usesOriginalImageStorage() && Img->isCodeAddress(Address)) {
    if (!hasCompressedMIPSCode(Img->Mode) &&
        Img->hasAuthenticatedFunctionEntryAt(Address))
      if (llvm::Function *Function = resolveImageFunctionEntry(Address))
        return Function;
    return tryResolveGlobalData(Address);
  }

  if (ConflictingLiftedCodeBlocks.count(Address))
    return nullptr;
  if (llvm::Function *Function = resolveLiftedFunctionEntry(Address))
    return Function;
  if (auto BlockIt = LiftedCodeBlocks.find(Address);
      BlockIt != LiftedCodeBlocks.end()) {
    llvm::BasicBlock *Block = BlockIt->second;
    if (Block && Block->getParent()) {
      // A termination handler that leaves its `__finally` by a jump passes
      // the runtime the block of its parent to resume at.  C names a label
      // inside the label's function alone, and a block nothing in the parent
      // reaches is removed, its address with it.  For printed C that target
      // is the parent plus the offset, as code is in a function the module
      // only declares.
      if (AnalysisRecoveryForSource && CurFunc &&
          Block->getParent() != CurFunc &&
          SEHHandlerUnwindTargets.count(Address))
        if (llvm::Constant *Interior = resolveLiftedFunctionInterior(Address))
          return Interior;
      return llvm::BlockAddress::get(Block->getParent(), Block);
    }
  }
  if (auto *Interior = resolveLiftedFunctionInterior(Address))
    return Interior;
  // A retained handler identity belongs to the image, independently of the
  // referencing function's EH metadata or inclusion of its original parent.
  return resolveX86RegistrationHandlerReference(Address);
}

llvm::Constant *MedLLVMEmitter::resolveLiftedFunctionInterior(va_t Address) {
  if (!Mod || !Ctx)
    return nullptr;
  std::optional<va_t> BestEntry;
  if (Img && Img->isArm64e()) {
    BestEntry = machOInteriorByteOwner(*Img, Address);
  } else if (TargetFormat == BinaryFormat::COFF &&
             !EmittedFuncCodeRanges.empty()) {
    va_t BestSpan = ~va_t{0};
    for (const auto &[Entry, Ranges] : EmittedFuncCodeRanges)
      for (const auto &[Begin, End] : Ranges) {
        if (Address < Begin || Address >= End)
          continue;
        const va_t Span = End - Begin;
        if (!BestEntry || Span < BestSpan ||
            (Span == BestSpan && Entry > *BestEntry)) {
          BestEntry = Entry;
          BestSpan = Span;
        }
      }
    if (!BestEntry && Img) {
      for (const auto &Rec : Img->COFFPDataRecords) {
        const va_t Begin = Img->Base + Rec.BeginRVA;
        const va_t End = Img->Base + Rec.EndRVA;
        if (Address < Begin || Address >= End ||
            !Img->hasKnownFunctionEntryAt(Begin))
          continue;
        const va_t Span = End - Begin;
        if (!BestEntry || Span < BestSpan ||
            (Span == BestSpan && Begin > *BestEntry)) {
          BestEntry = Begin;
          BestSpan = Span;
        }
      }
    }
  }
  if (!BestEntry)
    return nullptr;
  llvm::Function *Function = resolveLiftedFunctionEntry(*BestEntry);
  if (!Function)
    Function = materializeImageFunctionDeclaration(
        *BestEntry,
        Img ? Img->getFunctionNameAt(*BestEntry) : llvm::StringRef());
  if (!Function)
    return nullptr;
  if (Address == *BestEntry)
    return Function;
  llvm::Type *I8Ty = llvm::Type::getInt8Ty(*Ctx);
  llvm::Constant *Offset = llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx),
                                                  Address - *BestEntry);
  return llvm::ConstantExpr::getGetElementPtr(I8Ty, Function, Offset);
}

struct MedLLVMEmitter::ImageFunctionState {
  std::optional<RelocatedFunctionEntryVerifier> Proofs;
  struct Pending {
    llvm::Function *Address;
    std::string Name;
  };
  std::map<va_t, Pending> AddressOnly;
};

llvm::Function *
MedLLVMEmitter::materializeImageFunctionDeclaration(va_t Entry,
                                                    llvm::StringRef Name) {
  if (!Mod || !Ctx)
    return nullptr;
  if (ImageFunctions)
    if (auto It = ImageFunctions->AddressOnly.find(Entry);
        It != ImageFunctions->AddressOnly.end())
      return It->second.Address;
  if (llvm::Function *Existing = resolveLiftedFunctionEntry(Entry))
    return Existing;
  std::string Emitted;
  if (!Name.empty() && !Name.starts_with(kAutoFuncPrefix)) {
    Emitted =
        Img ? llvm_name::fromObjectSymbol(Name, Img->Format).str() : Name.str();
    if (Img)
      qualifyELFLinkName(ELFLinkOwners, *Img, Entry, Emitted);
  } else
    Emitted = (kAutoFuncPrefix + llvm::utohexstr(Entry)).str();
  if (llvm::Function *Existing = Mod->getFunction(Emitted))
    return Existing;
  if (Mod->getNamedValue(Emitted))
    Emitted = (kAutoFuncPrefix + llvm::utohexstr(Entry)).str();
  if (llvm::Function *Existing = Mod->getFunction(Emitted))
    return Existing;
  llvm::Type *Result = llvm::Type::getInt64Ty(*Ctx);
  llvm::SmallVector<llvm::Type *, 8> Parameters;
  bool Variadic = false;
  const SourceFunctionTypeHint *Declaration = nullptr;
  std::vector<SourceABIParameter> Bindings;
  // A retained Linux callback or ELFv1 descriptor can name an omitted
  // routine before its first direct call. The address alone does not prove
  // a zero-argument prototype: use the unit's direct calls at this entry,
  // not the contents of a mutable callback slot or a same-named symbol.
  if (Img &&
      (Img->X86LinuxSites ||
       (PreserveUnknownSourceValues && Img->AArch64LinuxKernel) ||
       (isPowerPC64(Img->Arch) && Img->PPC64EntryContexts.contains(Entry)))) {
    if (auto It = UnitDirectCalls->find(Entry); It != UnitDirectCalls->end()) {
      const auto &Shape = It->second;
      // An address can be emitted before the first call, even in another
      // shard. Use the same scalar ABI as the call rather than reducing a
      // pointer to a word, or a void result to an integer.
      const auto *ABI = Shape.LinuxDeclaration;
      if (ABI && ABI->Architecture == Arch::AArch64 &&
          ABI->Convention == SourceFunctionTypeHint::ConventionKind::C &&
          !hasIndirectSourceParameters(*ABI) && ABI->ReturnComponents.empty() &&
          ABI->ReturnLocation.Kind !=
              SourceABICarrierKind::IndirectResultPointer &&
          llvm::all_of(
              ABI->Parameters,
              [](const auto &Param) { return Param.Components.empty(); }) &&
          sourceABIParameters(*ABI, Bindings) &&
          Bindings.size() == ABI->Parameters.size() &&
          Bindings.size() == Shape.Minimum && Shape.Minimum == Shape.Maximum) {
        Declaration = ABI;
        Result = llvmSourceCallResultType(*Ctx, *ABI);
        for (const auto &Binding : Bindings)
          Parameters.push_back(mapNdtype(Binding.Type));
      } else {
        auto *Word = sizeToType(Img->getPointerSize());
        Parameters.assign(Shape.Minimum, Word);
        Variadic = Shape.Minimum != Shape.Maximum;
        if (!Shape.IntegerPair)
          Result = Word;
      }
    }
  }
  // An x86 code address proves identity, not a zero-argument prototype.
  // Leave the name free for the normal call lowering, including its source,
  // floating-point and variadic rules. A masked caller may never run here.
  const bool DeferName = (TargetArch == Arch::X64 || TargetArch == Arch::X86) &&
                         UnitDirectCalls && UnitDirectCalls->contains(Entry);
  auto *FT = llvm::FunctionType::get(Result, Parameters, Variadic);
  auto *Function = llvm::Function::Create(
      FT, llvm::GlobalValue::ExternalLinkage,
      DeferName ? llvm::StringRef() : llvm::StringRef(Emitted), Mod);
  if (DeferName) {
    if (!ImageFunctions)
      ImageFunctions = std::make_shared<ImageFunctionState>();
    ImageFunctions->AddressOnly.emplace(
        Entry, ImageFunctionState::Pending{Function, std::move(Emitted)});
  }
  if (Declaration)
    setAArch64LinuxDeclarationTypes(*Function, *Declaration, Bindings);
  Function->addFnAttr(llvm::Attribute::NullPointerIsValid);
  if (mips::imagePreservesDSPControl(Img))
    mips::applyDSPSourceAttributes(*Function);
  if (mips::sourceAvoidsMSA(TargetArch, Img))
    mips::applyNoMSASourceAttributes(*Function);
  if (Img)
    if (const auto Mode = Img->instructionModeAt(Entry))
      mips::applyInstructionModeLLVMAttributes(*Function, *Mode);
  return Function;
}

bool MedLLVMEmitter::finalizeImageFunctionDeclarations() {
  if (!ImageFunctions)
    return true;
  // Replacing a function can invalidate cached constant expressions. Finish
  // all bodies before redirecting the table and any interior addresses.
  for (auto &[Entry, Pending] : ImageFunctions->AddressOnly) {
    auto *Named = Mod->getNamedValue(Pending.Name);
    if (!Named) {
      Pending.Address->setName(Pending.Name);
      continue;
    }
    auto *Callee = llvm::dyn_cast<llvm::Function>(Named);
    if (!Callee) {
      syncError() << "med_llvm_emitter: image function name belongs to data\n";
      return false;
    }
    auto Original = rewrite_source::getOriginalVA(*Callee);
    if (!Original) {
      syncError() << llvm::toString(Original.takeError()) << '\n';
      return false;
    }
    if (*Original != Entry) {
      syncError() << "med_llvm_emitter: conflicting image function identity\n";
      return false;
    }
    Pending.Address->replaceAllUsesWith(Callee);
    Pending.Address->eraseFromParent();
  }
  ImageFunctions->AddressOnly.clear();
  return true;
}

/// The image function symbol starting at \p Address, and the one ending
/// there (its exclusive end).
std::pair<const Symbol *, const Symbol *>
MedLLVMEmitter::imageFunctionSymbolsAt(va_t Address) {
  if (!ImageFunctionSymbolsIndexed &&
      !ImageFunctionEntrySymbols.contains(Address)) {
    // A selected caller may use just one code address. Cache its start and
    // exclusive end (including a miss). A second distinct query builds the
    // full index for tables and whole-module emission.
    const bool IndexAll = !ImageFunctionEntrySymbols.empty();
    for (const Symbol &Sym : Img->Symbols) {
      if (!Sym.IsFunc)
        continue;
      const va_t Entry = normalizeCodeAddress(Sym.Addr, Img->Arch, Img->Mode);
      const bool Starts = IndexAll || Entry == Address;
      const bool Ends = Sym.Size && Sym.Size <= InvalidVA - Entry &&
                        (IndexAll || Entry + Sym.Size == Address);
      if ((!Starts && !Ends) || !Img->isFunctionEntryCandidateAt(Sym.Addr))
        continue;
      if (Starts)
        ImageFunctionEntrySymbols[Entry] = &Sym;
      if (Ends)
        ImageFunctionEndSymbols[Entry + Sym.Size] = &Sym;
    }
    if (!IndexAll)
      ImageFunctionEntrySymbols.try_emplace(Address, nullptr);
    ImageFunctionSymbolsIndexed = IndexAll;
  }
  const auto Exact = ImageFunctionEntrySymbols.find(Address);
  const auto Ending = ImageFunctionEndSymbols.find(Address);
  return {Exact == ImageFunctionEntrySymbols.end() ? nullptr : Exact->second,
          Ending == ImageFunctionEndSymbols.end() ? nullptr : Ending->second};
}

namespace {
/// Whether runtime ownership or unwind metadata proves a function entry
/// without a symbol naming it.
bool isImageFunctionEntry(const BinaryImage &Img, va_t Address) {
  if (!Img.isFunctionEntryCandidateAt(Address))
    return false;
  if (Img.isRuntimeFunctionAt(Address))
    return true;
  // Unwind metadata can prove an entry without a function symbol.  A code
  // reference alone, an interior continuation, or a range over data cannot.
  const auto *Segment = Img.getSegmentFor(Address);
  const auto *Section = Img.getSectionFor(Address);
  if (!Segment || !Segment->isReadable() ||
      (Section && !Section->isExecutable()))
    return false;
  return (Img.hasKnownFunctionEntryAt(Address) ||
          Img.VerifiedFunctionEntries.count(
              normalizeCodeAddress(Address, Img.Arch, Img.Mode))) &&
         Img.hasExecutableCodeOwnerAt(Address);
}

/// The entry of the function whose body holds \p Address past its first
/// byte -- by a sized function symbol, else by an unwind record's range --
/// or InvalidVA.
va_t imageFunctionEntryContaining(const BinaryImage &Img, va_t Address) {
  va_t Best = InvalidVA;
  for (const Symbol &Sym : Img.Symbols) {
    if (!Sym.IsFunc || Sym.Size == 0 ||
        !Img.isFunctionEntryCandidateAt(Sym.Addr))
      continue;
    const va_t Entry = normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode);
    if (Entry < Address && Address - Entry < Sym.Size &&
        (Best == InvalidVA || Entry > Best))
      Best = Entry;
  }
  if (Best != InvalidVA)
    return Best;
  for (const auto &F : Img.ExceptionMetadata.Functions) {
    const va_t Entry = F.FunctionEntry ? F.FunctionEntry : F.CodeRange.Begin;
    if (F.Kind == RuntimeFunctionKind::Primary && F.CodeRange.isValid() &&
        F.ParseStatus != ExceptionParseStatus::Malformed && Entry < Address &&
        Address >= F.CodeRange.Begin && Address < F.CodeRange.End &&
        Img.isFunctionEntryCandidateAt(Entry) &&
        (Best == InvalidVA || Entry > Best))
      Best = Entry;
  }
  if (Best != InvalidVA)
    return Best;
  for (const auto &[Start, End] : Img.KnownCodeRanges)
    if (Start < Address && Address < End &&
        Img.hasKnownFunctionEntryAt(Start) &&
        (Best == InvalidVA || Start > Best))
      Best = Start;
  return Best;
}

/// The entry nearest before \p Address, where nothing says how far that
/// function goes, or InvalidVA.
va_t openFunctionEntryBefore(const BinaryImage &Img, va_t Address) {
  const Symbol *Nearest = nullptr;
  va_t Best = InvalidVA;
  for (const Symbol &Sym : Img.Symbols) {
    if (!Sym.IsFunc || !Img.isFunctionEntryCandidateAt(Sym.Addr))
      continue;
    const va_t Entry = normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode);
    if (Entry >= Address || (Nearest && Entry < Best))
      continue;
    // Of two names for an entry, one that states a size decides.
    if (!Nearest || Entry > Best || Sym.Size > Nearest->Size)
      Nearest = &Sym;
    Best = Entry;
  }
  return Nearest && Nearest->Size == 0 &&
                 Img.getSegmentFor(Best) == Img.getSegmentFor(Address)
             ? Best
             : InvalidVA;
}

/// Whether \p Address ends the code of its image's text section: it lies in
/// the padding past the section's last function, no more than
/// kMaxCodeEndPaddingBytes past where that function ends -- by a sized
/// function symbol, an unwind record's range, a known code range or a
/// lifted body -- and no function starts from that end to the section's.
/// Go's moduledata etext is such an address. No rebuilt object has it; the
/// linker's end of text stands for it (codeEndSymbol).
bool isCodeEndAddress(
    const BinaryImage &Img, va_t Address,
    const std::map<va_t, std::vector<std::pair<va_t, va_t>>> &LiftedRanges) {
  const Section *Text = nullptr;
  for (const Section &Sec : Img.Sections)
    if (Sec.isExecutable() && Address >= Sec.VA &&
        Address - Sec.VA <= Sec.Size &&
        (Img.Format == BinaryFormat::MachO
             ? Sec.Name == section_names::macho::Text &&
                   Sec.SegmentName == "__TEXT"
             : Img.Format == BinaryFormat::ELF &&
                   Sec.Name == section_names::elf::Text))
      Text = &Sec;
  if (!Text || imageFunctionEntryContaining(Img, Address) != InvalidVA ||
      isImageFunctionEntry(Img, Address) ||
      Img.hasAuthenticatedFunctionEntryAt(Address))
    return false;
  // Functions do not overlap: one whose size no source gives ends before the
  // next function starts, so only a start from the last known end on can
  // reach the address.
  const va_t SectionEnd = Text->VA + Text->Size;
  std::vector<std::pair<va_t, std::optional<va_t>>> Functions;
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && !Sym.IsSection) {
      const va_t Entry = normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode);
      Functions.push_back({Entry, Sym.Size && !Sym.IsBoundaryGuess &&
                                          Sym.Size <= InvalidVA - Entry
                                      ? std::optional<va_t>(Entry + Sym.Size)
                                      : std::nullopt});
    }
  for (const auto &F : Img.ExceptionMetadata.Functions)
    if (F.Kind == RuntimeFunctionKind::Primary && F.CodeRange.isValid() &&
        F.ParseStatus != ExceptionParseStatus::Malformed)
      Functions.push_back({F.CodeRange.Begin, F.CodeRange.End});
  for (const auto &[Start, End] : Img.KnownCodeRanges)
    Functions.push_back({Start, End});
  for (const auto &[Entry, Ranges] : LiftedRanges)
    for (const auto &[Begin, End] : Ranges)
      Functions.push_back({Begin, End});
  for (va_t Entry : Img.VerifiedFunctionEntries)
    Functions.push_back({Entry, std::nullopt});
  std::optional<va_t> LastEnd;
  for (const auto &[Begin, End] : Functions) {
    if (Begin < Text->VA || Begin >= SectionEnd)
      continue;
    if (End && Begin < Address && *End > Address)
      return false;
    if (End && *End <= Address)
      LastEnd = std::max(LastEnd.value_or(*End), *End);
  }
  if (!LastEnd ||
      Address - *LastEnd > ::neverd::limits::backend::kMaxCodeEndPaddingBytes)
    return false;
  for (const auto &[Begin, End] : Functions)
    if (Begin >= *LastEnd && Begin < SectionEnd)
      return false;
  return true;
}

/// The symbol the linker of \p Format places at the end of text, or empty
/// where the format names none: GNU ld and lld define `etext`, and ld64
/// defines `section$end$__TEXT$__text`, a name no underscore decorates.
llvm::StringRef codeEndSymbolName(BinaryFormat Format) {
  switch (Format) {
  case BinaryFormat::ELF:
    return "etext";
  case BinaryFormat::MachO:
    return "\01section$end$__TEXT$__text";
  default:
    return "";
  }
}

/// Whether the module can name the code end \p Address by the end-of-text
/// symbol: the format has one, and the name is free or already stands for
/// this end.
bool codeEndSymbolAvailable(const llvm::Module &Mod, BinaryFormat Format,
                            va_t Address) {
  const llvm::StringRef Name = codeEndSymbolName(Format);
  if (Name.empty())
    return false;
  const llvm::GlobalValue *Existing = Mod.getNamedValue(Name);
  if (!Existing)
    return true;
  const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Existing);
  return Global && Global->isDeclaration() &&
         data_symbol::codeEnd(*Global) == Address;
}

/// The end-of-text symbol standing for the code end \p Address: an external
/// data symbol that notes the address it stands for. Requires
/// codeEndSymbolAvailable.
llvm::GlobalVariable *codeEndSymbol(llvm::Module &Mod, BinaryFormat Format,
                                    va_t Address) {
  const llvm::StringRef Name = codeEndSymbolName(Format);
  if (auto *Existing = Mod.getNamedGlobal(Name))
    return Existing;
  auto *Global = new llvm::GlobalVariable(
      Mod, llvm::ArrayType::get(llvm::Type::getInt8Ty(Mod.getContext()), 0),
      /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage, nullptr, Name);
  data_symbol::mark(*Global);
  data_symbol::markCodeEnd(*Global, Address);
  return Global;
}
} // namespace

bool MedLLVMEmitter::verifyRelocatedImageFunctionEntry(va_t Address) {
  if (!Img)
    return false;
  if (!ImageFunctions)
    ImageFunctions = std::make_shared<ImageFunctionState>();
  if (!ImageFunctions->Proofs)
    ImageFunctions->Proofs.emplace(*Img);
  return ImageFunctions->Proofs->accepts(Address);
}

llvm::Function *MedLLVMEmitter::resolveImageFunctionEntry(va_t Address) {
  if (llvm::Function *Lifted = resolveLiftedFunctionEntry(Address))
    return Lifted;
  if (!Img || !Mod || !Ctx)
    return nullptr;
  if (Img->Arch == Arch::ARM && (LiftedCodeBlocks.count(Address) ||
                                 ConflictingLiftedCodeBlocks.count(Address)))
    return nullptr;
  if (!Img->isFunctionEntryCandidateAt(Address))
    return nullptr;
  if (const Symbol *Exact = imageFunctionSymbolsAt(Address).first)
    return materializeImageFunctionDeclaration(
        Address, Img->functionListName(Exact->Addr, Exact->Name));
  return (isImageFunctionEntry(*Img, Address) ||
          verifyRelocatedImageFunctionEntry(Address))
             ? materializeImageFunctionDeclaration(Address, {})
             : nullptr;
}

llvm::Constant *MedLLVMEmitter::resolveImageFunctionAddress(va_t Address) {
  if (llvm::Constant *Lifted = resolveLiftedCodeAddress(Address))
    return Lifted;
  if (!Img || !Mod || !Ctx)
    return nullptr;
  // An exact import veneer can supply a numeric code address before the
  // module sees the call that declares its external function type.
  if (const Import *Imported = Img->findImportStubAt(Address);
      Imported && !Imported->Name.empty())
    return importedSymbolIdentity(Imported->Name);
  const auto [Exact, Ending] = imageFunctionSymbolsAt(Address);
  // Adjacent functions share an address with the previous function's end.
  // Independent entry evidence owns that address before the end fallback.
  if (!Exact && (isImageFunctionEntry(*Img, Address) ||
                 verifyRelocatedImageFunctionEntry(Address)))
    return materializeImageFunctionDeclaration(Address, {});
  const Symbol *Use = Exact ? Exact : Ending;
  if (!Use) {
    return resolveDeclaredFunctionInterior(Address);
  }
  const va_t Entry = normalizeCodeAddress(Use->Addr, Img->Arch, Img->Mode);
  llvm::Function *Function = materializeImageFunctionDeclaration(
      Entry, Img->functionListName(Use->Addr, Use->Name));
  if (!Function)
    return nullptr;
  if (Exact)
    return Function;
  llvm::Type *I8Ty = llvm::Type::getInt8Ty(*Ctx);
  llvm::Constant *Offset =
      llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Use->Size);
  return llvm::ConstantExpr::getGetElementPtr(I8Ty, Function, Offset);
}

llvm::Constant *MedLLVMEmitter::resolveDeclaredFunctionInterior(va_t Address) {
  // A label inside a function this module only declares -- one a table of
  // computed-goto targets names -- is that function's address plus the
  // offset: only the function jumps there, and lifted, it gives its blocks
  // their own identities.  A function lifted here whose block did not
  // resolve stays unresolved; one the unit leaves out is only declared.
  va_t Owner = imageFunctionEntryContaining(*Img, Address);
  // A stripped image may state no extents.  A function that is only declared
  // stays where it is, so the label is as far behind it as in the image, even
  // if the code there belongs to another one.
  if (Owner == InvalidVA)
    Owner = openFunctionEntryBefore(*Img, Address);
  if (Owner == InvalidVA ||
      (resolveLiftedFunctionEntry(Owner) && !LeftOutEntries.count(Owner)))
    return nullptr;
  const Symbol *Named = imageFunctionSymbolsAt(Owner).first;
  llvm::Function *Function = materializeImageFunctionDeclaration(
      Owner, Named ? Img->functionListName(Named->Addr, Named->Name)
                   : (kAutoFuncPrefix + llvm::utohexstr(Owner)).str());
  if (!Function)
    return nullptr;
  return llvm::ConstantExpr::getGetElementPtr(
      llvm::Type::getInt8Ty(*Ctx), Function,
      llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Address - Owner));
}

bool MedLLVMEmitter::isInCodePointerTableAddress(uint64_t VA) const {
  if (!Img || !Img->hasExecutableCodeOwnerAt(VA))
    return false;
  // Storage identity belongs to this exact object/slot, not every address
  // sharing the executable segment containing one pointer table.
  return (Img->DataInCode.count(VA) || Img->CodePtrRelocSlots.count(VA) ||
          Img->DataPtrRelocSlots.count(VA)) &&
         segHasPtrRelocSlots(Img->getSegmentFor(VA));
}

llvm::Constant *MedLLVMEmitter::buildCodePtrSegmentGlobal(
    uint64_t SlotVA, uint64_t &OutSegVA,
    std::optional<uint64_t> InCodeObjectAddr) {
  // A failed pointer proof already makes the complete module inadmissible.
  // Do not retry a large mirror on every subsequent use of the same run.
  if (!Img || FatalCodePointerResolution || FatalDataPointerResolution)
    return nullptr;
  if (auto [Storage, Base] = originalImageStorage(SlotVA); Storage) {
    OutSegVA = Base;
    return Storage;
  }
  ensureImportStorageSnapshot();
  const unsigned PtrSz = Img->getPointerSize();
  if (PtrSz == 0)
    return nullptr;

  const Segment *Seg = Img->getSegmentFor(SlotVA);
  // An executable segment holds relocated pointer slots only inside the data
  // objects placed among its code (embedExecSegmentRun).  A segment too large
  // to mirror whole still mirrors one such object: a run of consecutive
  // pointer-wide relocated slots from a DataInCode start (a jump table MSVC
  // lays among its code), which is a few hundred bytes though its `.text` is
  // megabytes.
  std::optional<std::pair<uint64_t, uint64_t>> InCodeRun;
  bool LinkedDataRegion = false;
  if (InCodeObjectAddr && Dbg && Seg && Seg->isExecutable() &&
      Seg->isReadable() && !Seg->isWritable() &&
      Seg->Data.size() > limits::kMaxSingleGlobalEmbedLen) {
    // A matching PDB can retain the linker's read-only data contributions
    // even when its public symbols have no types or object sizes. Keep that
    // storage interval whole: mixed scalar/pointer records and interior
    // aliases must not depend on which address is emitted first.
    if (const auto Region = Dbg->readOnlyDataRegion(*InCodeObjectAddr);
        Region && Region->first >= Seg->VA &&
        Region->first <= *InCodeObjectAddr &&
        *InCodeObjectAddr < Region->second &&
        Region->second - Seg->VA <= Seg->Data.size() &&
        Region->second - Region->first <= limits::kMaxSingleGlobalEmbedLen) {
      InCodeRun = *Region;
      LinkedDataRegion = true;
    }
  }
  // The sections beside the code that hold no instructions are such an
  // interval too, mirrored whole as a data segment with pointers is. Without
  // a pointer in them embedExecDataRun copies them.
  if (!InCodeRun && InCodeObjectAddr && Seg && Seg->isExecutable() &&
      Seg->isReadable() && !Seg->isWritable() &&
      Seg->Data.size() > limits::kMaxSingleGlobalEmbedLen) {
    const auto [Begin, End] = dataSectionRunAt(*Img, *InCodeObjectAddr);
    const auto Holds = [&, First = Begin,
                        Last = End](const std::set<uint64_t> &Slots) {
      const auto It = Slots.lower_bound(First);
      return It != Slots.end() && *It < Last;
    };
    if (Begin < End && Begin >= Seg->VA && End - Seg->VA <= Seg->Data.size() &&
        (Holds(Img->CodePtrRelocSlots) || Holds(Img->DataPtrRelocSlots))) {
      InCodeRun = {Begin, End};
      LinkedDataRegion = true;
    }
  }
  if (!InCodeRun && InCodeObjectAddr && Seg && Seg->isExecutable() &&
      !Seg->Data.empty() &&
      Seg->Data.size() > limits::kMaxSingleGlobalEmbedLen && PtrSz != 0) {
    const uint64_t SegEnd = Seg->VA + Seg->Data.size();
    const uint64_t Target = *InCodeObjectAddr;
    // A recovered PE32 compact switch can retain its index value outside the
    // dispatch. Its byte table must then remain readable. Extend the adjacent
    // relocated-pointer object by precisely the resolver-owned index bytes,
    // never by an arbitrary suffix of the executable segment. Collect every
    // module range before choosing the object so address order cannot change
    // its extent or split aliases across two globals.
    std::vector<std::pair<uint64_t, uint64_t>> IndexRuns;
    if (Img->isCOFF() && Img->Arch == Arch::X86 && !Img->IsRelocatable &&
        Seg->isReadable() && !Seg->isWritable())
      for (const JumpTableStorageRange &Range : ModuleJumpTableStorageRanges) {
        const auto End = Range.storageEnd();
        if ((Range.EntrySize != 1 && Range.EntrySize != 2) ||
            Range.EntryStride != Range.EntrySize || !End ||
            Range.BaseAddr < Seg->VA || *End > SegEnd ||
            *End - Range.BaseAddr > limits::kMaxSingleGlobalEmbedLen)
          continue;
        // Include a pointer that starts just before the index range: partial
        // pointer storage is not raw index data either.
        const uint64_t Begin =
            Range.BaseAddr - std::min<uint64_t>(Range.BaseAddr, PtrSz - 1);
        auto overlapsSlots = [&](const std::set<va_t> &Slots) {
          auto Slot = Slots.lower_bound(Begin);
          return Slot != Slots.end() && *Slot < *End;
        };
        auto overlapsBindings = [&](const auto &Bindings) {
          auto Slot = Bindings.lower_bound(Begin);
          return Slot != Bindings.end() && Slot->first < *End;
        };
        if (overlapsSlots(Img->CodePtrRelocSlots) ||
            overlapsSlots(Img->DataPtrRelocSlots) ||
            overlapsSlots(ConflictingImportStorageSlots) ||
            overlapsBindings(EffectiveImportStorageSlots) ||
            overlapsBindings(ExternalFunctionPointerSlots) ||
            llvm::any_of(Img->RuntimeCallablePointerSlots,
                         [&](const auto &Slot) {
                           return Slot.SlotVA >= Begin && Slot.SlotVA < *End;
                         }))
          continue;
        IndexRuns.emplace_back(Range.BaseAddr, *End);
      }
    llvm::sort(IndexRuns);
    size_t Count = 0;
    for (const auto &Range : IndexRuns)
      if (Count && Range.first <= IndexRuns[Count - 1].second)
        IndexRuns[Count - 1].second =
            std::max(IndexRuns[Count - 1].second, Range.second);
      else
        IndexRuns[Count++] = Range;
    IndexRuns.resize(Count);
    uint64_t PointerTarget = Target;
    for (const auto &[Begin, End] : IndexRuns)
      if (Begin != 0 && Begin <= Target && Target < End) {
        PointerTarget = Begin - 1;
        break;
      }
    auto It = Img->DataInCode.upper_bound(PointerTarget);
    if (It != Img->DataInCode.begin()) {
      const uint64_t Start = *std::prev(It);
      auto isSlot = [&](uint64_t A) {
        return Img->CodePtrRelocSlots.count(A) != 0 ||
               Img->DataPtrRelocSlots.count(A) != 0;
      };
      uint64_t End = Start;
      while (End + PtrSz <= SegEnd && isSlot(End))
        End += PtrSz;
      for (const auto &[IndexBegin, IndexEnd] : IndexRuns)
        if (IndexBegin == End)
          End = IndexEnd;
      if (Start >= Seg->VA && Start <= Target && Target < End &&
          End - Start <= limits::kMaxSingleGlobalEmbedLen)
        InCodeRun = {Start, End};
    }
  }
  if (!Seg || Seg->Data.empty() ||
      (Seg->isExecutable() &&
       ((!LinkedDataRegion && !segHasLoaderPtrRelocSlots(Seg)) ||
        (Seg->Data.size() > limits::kMaxSingleGlobalEmbedLen && !InCodeRun))))
    return nullptr;

  // A relocated pointer table (`.data.rel.ro`, or a `.rodata` dispatch/string-
  // pointer table) is read-only after relocation.  clang can lay such a table
  // out CONTIGUOUSLY with an adjacent read-only segment and then fold a
  // pointer- chain walk into a single base+offset access that crosses the
  // segment boundary — e.g. a `static const` `next`-chain whose tail node (its
  // pointer null, so no relocation) is emitted into `.rodata` right after the
  // `.data.rel.ro` head nodes, and a `q=q->next` loop the optimizer proves
  // contiguous becomes `&head + clamp(steps)*stride`.  Mirror the whole
  // contiguous read-only-after-relocation RUN — not just `Seg` — so that cross-
  // segment offset stays in bounds, exactly as embedRodataRun preserves the
  // relative layout of adjacent pure-rodata segments.  A genuinely mutable
  // `.data` function-pointer table (reassigned at runtime) is NOT extended
  // (readOnlyAfterRelocRun returns just `Seg`): it stays a single writable
  // mirror.
  uint64_t RunStart = 0, RunEnd = 0;
  if (InCodeRun) {
    RunStart = InCodeRun->first;
    RunEnd = InCodeRun->second;
  } else {
    readOnlyAfterRelocRun(Seg, RunStart, RunEnd);
  }
  OutSegVA = RunStart;

  if (LinkedDataRegion) {
    // The range proof cannot authorize copying only part of a relocated
    // pointer, including one that begins just before the range.
    const auto CutsSlot = [&](uint64_t Slot) {
      for (uint64_t Boundary : {RunStart, RunEnd})
        if (Slot < Boundary && Boundary - Slot < PtrSz)
          return true;
      return false;
    };
    const auto Cuts = [&](const auto &Slots, auto Key) {
      for (uint64_t Boundary : {RunStart, RunEnd}) {
        auto It = Slots.lower_bound(Boundary -
                                    std::min<uint64_t>(Boundary, PtrSz - 1));
        if (It != Slots.end() && CutsSlot(Key(*It)))
          return true;
      }
      return false;
    };
    const auto SlotKey = [](uint64_t Slot) { return Slot; };
    const auto BindingKey = [](const auto &Binding) { return Binding.first; };
    if (Cuts(Img->CodePtrRelocSlots, SlotKey) ||
        Cuts(Img->DataPtrRelocSlots, SlotKey) ||
        Cuts(ConflictingImportStorageSlots, SlotKey) ||
        Cuts(EffectiveImportStorageSlots, BindingKey) ||
        Cuts(ExternalFunctionPointerSlots, BindingKey) ||
        llvm::any_of(Img->RuntimeCallablePointerSlots,
                     [&](const auto &Slot) { return CutsSlot(Slot.SlotVA); })) {
      syncError()
          << "med_llvm_emitter: linked data region at 0x"
          << llvm::utohexstr(RunStart)
          << " cuts relocated pointer storage; refusing partial mirror\n";
      FatalDataPointerResolution = true;
      return nullptr;
    }
    if (auto It = CodePtrTableGlobals.find(RunStart);
        It != CodePtrTableGlobals.end())
      return It->second;
  }

  // dyld owns signing these bytes with the process keys and, when requested,
  // the storage address. Preserve original storage as an external dependency;
  // neither copying the disk recipe nor embedding the raw target is valid.
  if (Img->hasMachOAuthenticatedPointerIn(RunStart, RunEnd - RunStart)) {
    if (const auto It = SegmentDataGlobals.find(RunStart);
        It != SegmentDataGlobals.end())
      return It->second;
    auto *Type =
        llvm::ArrayType::get(llvm::Type::getInt8Ty(*Ctx), RunEnd - RunStart);
    auto *Global = new llvm::GlobalVariable(
        *Mod, Type, false, llvm::GlobalValue::ExternalLinkage, nullptr,
        (kNdDataPrefix + llvm::utohexstr(RunStart)).str());
    SegmentDataGlobals[RunStart] = Global;
    return Global;
  }

  // A run whose slots passed every check below already has its mirror. The
  // checks read only the image and module state fixed before any function is
  // emitted, so they would pass again; walking every relocated slot of the
  // image to find this run's cost each lookup of the same run that much.
  if (VerifiedCodePtrRuns.count({RunStart, RunEnd}))
    if (const auto It = CodePtrTableGlobals.find(RunStart);
        It != CodePtrTableGlobals.end())
      return It->second;

  // Mirror a segment/run that holds code- OR data-pointer slots (a
  // `.data.rel.ro` dispatch table or a `const char*[]` string-pointer table);
  // pure data segments with no relocated pointers keep their existing handling.
  // Slots from both sets, anywhere in the run, are merged in address order
  // below.
  enum class PtrSlotKind : uint8_t {
    Code,
    SuppressedCode,
    Data,
    Import,
    RuntimeCallable,
    CodeEnd,
  };
  struct PtrSlot {
    PtrSlotKind Kind;
    std::string ImportName;
    int64_t ImportAddend = 0;
    uint64_t TargetOwnerVA = InvalidVA;
    bool RuntimeFallback = false;
  };
  std::map<uint64_t, PtrSlot> SlotsByVA;
  const auto StorageContract = pointerRunStorageContract(RunStart, RunEnd);
  auto slotInRun = [&](uint64_t S) {
    return S >= RunStart && S <= RunEnd && PtrSz <= RunEnd - S;
  };
  // Relocations and imports are ordered by storage address. The last
  // eligible slot must have room for the whole pointer.
  auto runSlots = [&](const auto &Slots) {
    const auto Begin = Slots.lower_bound(RunStart);
    const auto End =
        slotInRun(RunStart) ? Slots.upper_bound(RunEnd - PtrSz) : Begin;
    return llvm::make_range(Begin, End);
  };
  for (uint64_t S : runSlots(Img->CodePtrRelocSlots)) {
    const auto Kind = currentJumpTableSuppressesRelocationSlot(S)
                          ? PtrSlotKind::SuppressedCode
                          : PtrSlotKind::Code;
    SlotsByVA.emplace_hint(SlotsByVA.end(), S, PtrSlot{Kind, {}});
  }
  for (uint64_t S : runSlots(Img->DataPtrRelocSlots)) {
    uint64_t OwnerVA = InvalidVA;
    if (auto It = Img->DataPtrRelocTargetOwners.find(S);
        It != Img->DataPtrRelocTargetOwners.end())
      OwnerVA = It->second;
    // A slot the relocations make both a code and a data pointer has no
    // one role for its word.
    if (!SlotsByVA.emplace(S, PtrSlot{PtrSlotKind::Data, {}, 0, OwnerVA})
             .second) {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError()
            << "med_llvm_emitter: pointer storage at 0x" << llvm::utohexstr(S)
            << " is both a code and a data relocation; refusing pointer "
               "mirror\n";
      FatalCodePointerResolution = true;
      return nullptr;
    }
  }
  // A rounded MIPS page is not a mapped data pointer in the input. Its
  // signed addend belongs to the initializer of the same writable mirror.
  if (Img->MIPS)
    for (const auto &[S, Binding] : runSlots(DataSymbolBindings))
      if (Binding.Definition &&
          std::binary_search(Img->MIPS->UnmappedGOTPageSlots.begin(),
                             Img->MIPS->UnmappedGOTPageSlots.end(), S))
        SlotsByVA.emplace(S, PtrSlot{PtrSlotKind::Data, {}});
  for (uint64_t S : runSlots(ConflictingImportStorageSlots)) {
    if (!FatalCodePointerResolution && !FatalDataPointerResolution)
      syncError()
          << "med_llvm_emitter: imported pointer storage at 0x"
          << llvm::utohexstr(S)
          << " has conflicting exact identities; refusing pointer mirror\n";
    FatalCodePointerResolution = true;
    return nullptr;
  }
  for (const auto &[S, Binding] : runSlots(EffectiveImportStorageSlots))
    SlotsByVA[S] = PtrSlot{PtrSlotKind::Import, Binding.Name, Binding.Addend};
  // A pointer variable the loader starts at an external function starts at
  // that function here too: the file's bytes there hold no address.
  for (const auto &[S, Name] : runSlots(ExternalFunctionPointerSlots)) {
    if (!SlotsByVA.try_emplace(S, PtrSlot{PtrSlotKind::Import, Name, 0})
             .second) {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError()
            << "med_llvm_emitter: pointer storage at 0x" << llvm::utohexstr(S)
            << " starts at external function " << Name
            << " and has another relocation role; refusing pointer mirror\n";
      FatalCodePointerResolution = true;
      return nullptr;
    }
  }
  for (const RuntimeCallablePointerSlot &RuntimeSlot :
       Img->RuntimeCallablePointerSlots) {
    const uint64_t S = RuntimeSlot.SlotVA;
    if (!slotInRun(S))
      continue;
    const bool IsCode = Img->CodePtrRelocSlots.count(S) != 0;
    const bool IsData = Img->DataPtrRelocSlots.count(S) != 0;
    const bool IsImport = EffectiveImportStorageSlots.count(S) != 0 ||
                          ExternalFunctionPointerSlots.count(S) != 0;
    const unsigned StaticKinds = static_cast<unsigned>(IsCode) +
                                 static_cast<unsigned>(IsData) +
                                 static_cast<unsigned>(IsImport);
    const auto Existing = SlotsByVA.find(S);
    const bool IsSuppressedCode =
        Existing != SlotsByVA.end() &&
        Existing->second.Kind == PtrSlotKind::SuppressedCode;
    if (StaticKinds > 1 || IsData || IsSuppressedCode) {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError()
            << "med_llvm_emitter: runtime-callable pointer slot at 0x"
            << llvm::utohexstr(S)
            << " conflicts with its static pointer role; refusing ambiguous "
               "storage contract\n";
      FatalCodePointerResolution = true;
      return nullptr;
    }
    // Runtime ownership is orthogonal to a static callable fallback.  Preserve
    // an existing Code/Import kind so its target is still authenticated below;
    // a runtime-only null slot gets an addressable pointer-width field.
    auto Slot =
        SlotsByVA.try_emplace(S, PtrSlot{PtrSlotKind::RuntimeCallable, {}})
            .first;
    Slot->second.RuntimeFallback = IsCode;
  }
  if (SlotsByVA.empty() && !LinkedDataRegion)
    return nullptr;
  if (auto It = CodePtrTableGlobals.find(RunStart);
      It != CodePtrTableGlobals.end()) {
    VerifiedCodePtrRuns.insert({RunStart, RunEnd});
    return It->second;
  }

  const std::string GlobalName =
      (kNdCodePtrPrefix + llvm::utohexstr(RunStart)).str();
  auto declareMirror = [&](llvm::Type *Type, bool IsConstant) {
    auto *GV = new llvm::GlobalVariable(*Mod, Type, IsConstant,
                                        llvm::GlobalValue::ExternalLinkage,
                                        /*Initializer=*/nullptr, GlobalName);
    GV->setAlignment(llvm::Align(16));
    GV->setDSOLocal(true);
    CodePtrTableGlobals[RunStart] = GV;
    VerifiedCodePtrRuns.insert({RunStart, RunEnd});
    rebindDirectDataBytes(GV, RunStart, RunEnd);
    return GV;
  };
  const bool SegWritable =
      Seg->isWritable() && !Seg->isExecutable() && !isReadOnlyAfterReloc(Seg);

  // A run in one segment can borrow its bytes throughout emission. Adjacent
  // segments share one buffer so their relative offsets stay intact.
  const size_t Size = static_cast<size_t>(RunEnd - RunStart);
  std::vector<uint8_t> RunBuf;
  const uint8_t *Data;
  if (InCodeRun || (RunStart == Seg->VA && Size == Seg->Data.size())) {
    Data = Seg->Data.data() + static_cast<size_t>(RunStart - Seg->VA);
  } else {
    RunBuf.resize(Size);
    for (const auto &S : Img->Segments)
      if (isReadOnlyAfterReloc(&S) && S.VA >= RunStart &&
          S.VA + S.Data.size() <= RunEnd)
        std::memcpy(RunBuf.data() + static_cast<size_t>(S.VA - RunStart),
                    S.Data.data(), S.Data.size());
    Data = RunBuf.data();
  }
  auto slotTarget = [&](size_t Off) {
    return readPtr(Data + Off, PtrSz == 8, archLittleEndian(Img->Arch));
  };

  // A single-function IR view declares the linked data run without its
  // initializer. If a data slot needs any other owner than the one its
  // target lies in, keep the ordinary resolution of the whole run.
  const auto mappedData = [&](const auto &Cell) {
    const auto &[VA, Slot] = Cell;
    if (Slot.Kind != PtrSlotKind::Data)
      return true;
    const uint64_t Raw = slotTarget(VA - RunStart);
    if (Raw == 0 && Slot.TargetOwnerVA == InvalidVA)
      return true;
    const auto Target = classifyPointerRelocationAddress(*Img, Raw);
    return Target.Readable && !Target.Executable && Target.HasOwnerRange &&
           (Slot.TargetOwnerVA == InvalidVA ||
            Slot.TargetOwnerVA == Target.OwnerBegin);
  };
  const bool DeclareOnly =
      DeclarePointerMirrorsForInspection && !Img->IsRelocatable &&
      !Seg->isExecutable() && !StorageContract.OriginalCodeTargets &&
      (StorageContract.OriginalStorage || llvm::all_of(SlotsByVA, mappedData));

  // Drop overlapping slots and verify each code pointer the initializer
  // needs. A code pointer that cannot map to a recompiled function or owned
  // block aborts the entire emission; resolving them before the global exists
  // keeps that failure clean and prevents a stale-address fallback.
  // Data-pointer targets are
  // resolved only AFTER the global is created and memoized below: a relocated
  // data pointer can point back INTO this same segment (a
  // statically-initialized `next`-style chain) or form a cross-segment cycle,
  // and resolving it before the memo is set would re-enter
  // buildCodePtrSegmentGlobal for the same segment and recurse without bound
  // (stack overflow).  Every reloc slot becomes a pointer field regardless, so
  // the layout is target-independent.
  struct KeptSlot {
    size_t Off;
    uint64_t TargetVA;
    PtrSlotKind Kind;
    std::string ImportName;
    int64_t ImportAddend;
    uint64_t TargetOwnerVA;
  };
  std::vector<KeptSlot> Kept;
  if (!DeclareOnly)
    Kept.reserve(SlotsByVA.size());
  size_t Cur = 0;
  for (auto &[SlotAddr, Slot] : SlotsByVA) {
    const size_t Off = static_cast<size_t>(SlotAddr - RunStart);
    if (Off < Cur && LinkedDataRegion) {
      syncError() << "med_llvm_emitter: linked data region at 0x"
                  << llvm::utohexstr(RunStart)
                  << " has overlapping relocated pointers; refusing mirror\n";
      FatalDataPointerResolution = true;
      return nullptr;
    }
    if (Off < Cur)
      continue; // overlapping/duplicate slot — skip
    Cur = Off + PtrSz;
    if (DeclareOnly && Slot.Kind != PtrSlotKind::Code)
      continue;
    uint64_t TargetVA = slotTarget(Off);
    PtrSlotKind Kind = Slot.Kind;
    std::string ImportName = std::move(Slot.ImportName);
    if (Kind == PtrSlotKind::Code) {
      const auto Target = relocatedCodePointerEntry(*Img, TargetVA);
      if (!Target) {
        syncError() << "med_llvm_emitter: " << codePointerTagConflict(*Img)
                    << '\n';
        FatalCodePointerResolution = true;
        return nullptr;
      }
      TargetVA = *Target;
      // A mapped code byte needs no callable identity to declare the
      // storage holding its address. A runtime slot still needs its
      // static fallback authenticated, even if a loader may replace it.
      if (DeclareOnly && !Slot.RuntimeFallback &&
          Img->isCodeAddress(TargetVA) && Img->readVA(TargetVA, 1))
        continue;
      // PE base relocations also cover loader-authenticated IAT veneers.  The
      // veneer is deliberately absent from MedIR, so giving it an accidental
      // containing-block identity makes success depend on linker layout.
      // Canonicalize only an exact registered veneer with a named import to
      // the same symbolic lane used by import-pointer storage.  Ordinary
      // executable targets still require a unique lifted owner below.
      const Import *Imported = Img->findImportStubAt(TargetVA);
      if (Imported && !Imported->Name.empty()) {
        Kind = PtrSlotKind::Import;
        ImportName = Imported->Name;
      } else if (StorageContract.OriginalCodeTargets
                     ? (!Img->isCodeAddress(TargetVA) ||
                        !Img->readVA(TargetVA, 1))
                     : !resolveImageFunctionAddress(TargetVA)) {
        if (!StorageContract.OriginalCodeTargets &&
            isCodeEndAddress(*Img, TargetVA, EmittedFuncCodeRanges) &&
            codeEndSymbolAvailable(*Mod, TargetFormat, TargetVA)) {
          Kind = PtrSlotKind::CodeEnd;
        } else {
          // Missing or masked code is not evidence of data. Only the loader's
          // data-pointer role can authorize data materialization; a code slot
          // must retain a lifted callable/block identity, including its
          // static fallback when runtime storage can later replace the
          // pointer.
          if (!FatalCodePointerResolution)
            syncError()
                << "med_llvm_emitter: relocation-proven code pointer at 0x"
                << llvm::utohexstr(SlotAddr) << " targets unresolved address 0x"
                << llvm::utohexstr(TargetVA)
                << "; refusing stale-address fallback\n";
          FatalCodePointerResolution = true;
          return nullptr;
        }
      }
    }
    if (!DeclareOnly)
      Kept.push_back({Off, TargetVA, Kind, std::move(ImportName),
                      Slot.ImportAddend, Slot.TargetOwnerVA});
  }

  auto *I8Ty = llvm::Type::getInt8Ty(*Ctx);
  if (DeclareOnly)
    return declareMirror(llvm::ArrayType::get(I8Ty, Size),
                         !StorageContract.OriginalStorage && !SegWritable);
  auto *PtrIntTy = llvm::IntegerType::get(*Ctx, PtrSz * 8);

  // Layout pass: a byte run between slots + one pointer-int field per kept
  // slot.
  std::vector<llvm::Type *> FieldTys;
  size_t Cursor = 0;
  for (const auto &K : Kept) {
    if (K.Off > Cursor)
      FieldTys.push_back(llvm::ArrayType::get(I8Ty, K.Off - Cursor));
    FieldTys.push_back(PtrIntTy);
    Cursor = K.Off + PtrSz;
  }
  if (Size > Cursor)
    FieldTys.push_back(llvm::ArrayType::get(I8Ty, Size - Cursor));

  auto *StructTy = llvm::StructType::get(*Ctx, FieldTys, /*isPacked=*/true);

  // A runtime-owned slot can be populated or replaced after the image is
  // mapped.  Defining a private mirror from its on-disk bytes would freeze a
  // null/default value and change the indirect-call contract.  Represent the
  // whole address-preserving run as a mutable external declaration instead:
  // patch mode binds this canonical name to the original run, while standalone
  // lift output must receive the storage contract from its environment.  Code
  // fallback targets were still authenticated in the pass above.
  // Registration tables likewise retain their original image identity. Their
  // fields name dispatcher-only labels with an implicit frame ABI, rather than
  // ordinary address-taken LLVM blocks. Native lowering emits a fresh table
  // for its own callbacks; source inspection still sees the original storage.
  if (StorageContract.OriginalStorage)
    return declareMirror(StructTy, /*IsConstant=*/false);

  // A plain writable .data segment holding a function-pointer global (mutable,
  // reassigned at runtime) must be a writable global so stores into a slot are
  // legal; read-only-after-relocation and rodata pointer tables stay constant
  // — their slots are never stored to.
  auto *GV = new llvm::GlobalVariable(
      *Mod, StructTy, /*isConstant=*/!SegWritable, dataLinkage(),
      llvm::ConstantAggregateZero::get(StructTy), GlobalName);
  GV->setAlignment(llvm::Align(16));
  markSharedLocal(GV);
  // Memoize BEFORE resolving data-pointer targets so a self-referential or
  // cyclic pointer that resolves back into this run returns this global
  // (tryResolveGlobalData GEPs into it) instead of recursing without bound.
  CodePtrTableGlobals[RunStart] = GV;
  VerifiedCodePtrRuns.insert({RunStart, RunEnd});
  rebindDirectDataBytes(GV, RunStart, RunEnd);

  // Value pass: fill byte runs verbatim and each slot with its resolved target.
  std::vector<llvm::Constant *> Fields;
  auto addBytes = [&](size_t From, size_t To) {
    if (To > From)
      Fields.push_back(llvm::ConstantDataArray::get(
          *Ctx, llvm::ArrayRef<uint8_t>(Data + From, To - From)));
  };
  Cursor = 0;
  for (const auto &K : Kept) {
    addBytes(Cursor, K.Off);
    llvm::Constant *FieldVal = nullptr;
    if (const auto Binding = DataSymbolBindings.find(RunStart + K.Off);
        Binding != DataSymbolBindings.end()) {
      // Writable slots keep their storage, while their initial value uses the
      // same exact symbol/addend identity as an immutable direct GOT load.
      FieldVal = resolveDataSymbolAddress(Binding->second);
    } else if (K.Kind == PtrSlotKind::Code &&
               ModuleValueDispatchLabels.count(
                   normalizeCodeAddress(K.TargetVA, Img->Arch, Img->Mode))) {
      // A label a value dispatch reaches: the slot keeps the address the
      // label had in the image, which is the number that dispatch compares.
      FieldVal = llvm::ConstantInt::get(PtrIntTy, K.TargetVA);
    } else if (K.Kind == PtrSlotKind::Code) {
      mips::requireNumericCodePointerSource(Img, K.TargetVA);
      llvm::Constant *Target = resolveImageFunctionAddress(K.TargetVA);
      if (!Target) {
        FatalCodePointerResolution = true;
        return nullptr;
      }
      FieldVal = llvm::ConstantExpr::getPtrToInt(Target, PtrIntTy);
    } else if (K.Kind == PtrSlotKind::CodeEnd) {
      // No rebuilt object has the address; the linker's end of text stands
      // for it (isCodeEndAddress).
      FieldVal = llvm::ConstantExpr::getPtrToInt(
          codeEndSymbol(*Mod, TargetFormat, K.TargetVA), PtrIntTy);
    } else if (K.Kind == PtrSlotKind::SuppressedCode) {
      // A post-SSA terminal-use proof replaced every observable load of this
      // slot with the recovered switch.  Keep an addressable, layout-preserving
      // field so base arithmetic (including an ET_REL table at VA zero) still
      // has a relocatable global identity, but never re-embed the stale guest
      // code pointer that suppression was designed to remove.
      FieldVal = llvm::ConstantInt::get(PtrIntTy, 0);
    } else if (K.Kind == PtrSlotKind::Data) {
      if (K.TargetVA == 0 && K.TargetOwnerVA == InvalidVA &&
          !Img->hasObjectDataProvenance(0))
        FieldVal = llvm::ConstantInt::get(PtrIntTy, 0);
      else if (llvm::Constant *G =
                   K.TargetOwnerVA != InvalidVA
                       ? tryResolveOwnedGlobalData(K.TargetVA, K.TargetOwnerVA)
                       : tryResolveGlobalData(K.TargetVA))
        FieldVal = llvm::ConstantExpr::getPtrToInt(G, PtrIntTy);
      else {
        // This slot is loader-proven pointer state.  Keeping its original VA
        // would make the mirror look complete while leaving a stale pointer in
        // the rebuilt object; reject the entire module just as an unresolved
        // code-pointer relocation does.  A literal null remains valid above.
        if (!FatalCodePointerResolution && !FatalDataPointerResolution)
          syncError()
              << "med_llvm_emitter: relocation-proven data pointer at 0x"
              << llvm::utohexstr(RunStart + K.Off)
              << " targets unmaterializable address 0x"
              << llvm::utohexstr(K.TargetVA)
              << "; refusing stale-address fallback\n";
        if (!FatalCodePointerResolution)
          FatalDataPointerResolution = true;
        return nullptr;
      }
    } else {
      llvm::GlobalValue *Symbol = importedSymbolIdentity(K.ImportName);
      if (!Symbol)
        return nullptr;
      FieldVal = llvm::ConstantExpr::getPtrToInt(Symbol, PtrIntTy);
      if (K.ImportAddend != 0)
        FieldVal = llvm::ConstantExpr::getAdd(
            FieldVal, llvm::ConstantInt::getSigned(PtrIntTy, K.ImportAddend));
    }
    Fields.push_back(FieldVal);
    Cursor = K.Off + PtrSz;
  }
  addBytes(Cursor, Size);

  GV->setInitializer(llvm::ConstantStruct::get(StructTy, Fields));
  return GV;
}

llvm::GlobalValue *
MedLLVMEmitter::importedSymbolIdentity(llvm::StringRef ImportName) {
  // Both consumers materialize a numeric import address (including mirrored
  // initializers). A dynamic import name supplies no destination encoding.
  mips::requireNumericCodePointerSource(Img, InvalidVA);
  const std::string Name =
      llvm_name::fromObjectSymbol(ImportName, TargetFormat).str();
  bool CollidesWithLiftedSymbol = false;
  for (const auto &[Address, EmittedName] : EmittedFuncNames) {
    (void)Address;
    if (EmittedName == Name) {
      CollidesWithLiftedSymbol = true;
      break;
    }
  }
  if (CollidesWithLiftedSymbol) {
    if (!FatalCodePointerResolution)
      syncError() << "med_llvm_emitter: import " << Name
                  << " collides with a lifted symbol; refusing ambiguous "
                     "code-pointer identity\n";
    FatalCodePointerResolution = true;
    return nullptr;
  }
  llvm::GlobalValue *Symbol = Mod->getNamedValue(Name);
  const auto Placeholder = ImportedSymbolPlaceholders.find(Name);
  const bool IsTrackedPlaceholder =
      Placeholder != ImportedSymbolPlaceholders.end() &&
      Placeholder->second == Symbol;
  const auto *ExternalFunction = llvm::dyn_cast_or_null<llvm::Function>(Symbol);
  const bool IsCompatibleExternalFunction =
      ExternalFunction && ExternalFunction->isDeclaration() &&
      ExternalFunction->getLinkage() == llvm::GlobalValue::ExternalLinkage &&
      ExternalFunction->getVisibility() ==
          llvm::GlobalValue::DefaultVisibility &&
      !ExternalFunction->isDSOLocal();
  if (Symbol && !IsTrackedPlaceholder && !IsCompatibleExternalFunction) {
    if (!FatalCodePointerResolution)
      syncError() << "med_llvm_emitter: import " << Name
                  << " collides with a non-import symbol; refusing ambiguous "
                     "code-pointer identity\n";
    FatalCodePointerResolution = true;
    return nullptr;
  }
  if (!Symbol) {
    // Only the symbol's address is known here. Keep its import origin so C
    // can use an established runtime prototype, or an opaque alias if none
    // describes it. This does not invent a machine-level call signature.
    auto *Placeholder = new llvm::GlobalVariable(
        *Mod, llvm::Type::getInt8Ty(*Ctx), /*isConstant=*/false,
        llvm::GlobalValue::ExternalLinkage, /*Initializer=*/nullptr, Name);
    data_symbol::markImport(*Placeholder);
    ImportedSymbolPlaceholders[Name] = Placeholder;
    Symbol = Placeholder;
  }
  return Symbol;
}

std::optional<uint64_t>
MedLLVMEmitter::ptrTableUniqueSegment(const MedVar &V,
                                      bool IncludeSymbolizedEvidence) const {
  if (!CurMedFunc || !Img)
    return std::nullopt;
  if (V.isConst())
    return std::nullopt;

  // Memoize per non-constant address value: a pure function of the (immutable
  // during emit) function body, queried repeatedly for the same values.
  ensureAddrPredCache();
  std::tuple<int64_t, int, bool> CacheKey{
      static_cast<int64_t>(
          (static_cast<uint64_t>(static_cast<uint32_t>(V.Id)) << 32) |
          static_cast<uint32_t>(V.SSAVer)),
      static_cast<int>(V.Kind), IncludeSymbolizedEvidence};
  if (auto It = PtrTableUniqueSegCache.find(CacheKey);
      It != PtrTableUniqueSegCache.end())
    return It->second;

  // A segment that carries relocated code/data pointer slots (a dispatch or
  // string-pointer table) is the only kind buildCodePtrSegmentGlobal mirrors.
  auto segHasPtrSlots = [&](const Segment *Seg) {
    if (!Seg)
      return false;
    uint64_t Lo = Seg->VA, Hi = Seg->VA + Seg->Data.size();
    for (uint64_t S : Img->CodePtrRelocSlots)
      if (S >= Lo && S < Hi)
        return true;
    for (uint64_t S : Img->DataPtrRelocSlots)
      if (S >= Lo && S < Hi)
        return true;
    for (const auto &[S, Binding] : EffectiveImportStorageSlots) {
      (void)Binding;
      if (S >= Lo && S < Hi)
        return true;
    }
    for (uint64_t S : ConflictingImportStorageSlots)
      if (S >= Lo && S < Hi)
        return true;
    for (const auto &[S, Name] : ExternalFunctionPointerSlots) {
      (void)Name;
      if (S >= Lo && S < Hi)
        return true;
    }
    for (const RuntimeCallablePointerSlot &Slot :
         Img->RuntimeCallablePointerSlots)
      if (Slot.SlotVA >= Lo && Slot.SlotVA < Hi)
        return true;
    return false;
  };
  auto findDef = [&](const MedVar &X) { return lookupDef(X); };
  auto findPhi = [&](const MedVar &X) { return lookupPhi(X); };

  // traceTableBaseConst may fold several numeric leaves into one table VA, but
  // getVar emits those leaves individually. Determine whether the rebuilt IR
  // already carries a relocatable pointer by classifying the actual leaves,
  // stopping at a literal-pool LOAD because its loaded value remains the raw
  // image VA even though the pool address itself is symbolized.
  enum class ConstLeafModel { Raw, Symbolized, Incomplete };
  auto emittedConstLeafRelocates = [&](const MedVar &Root) {
    std::vector<MedVar> Pending{Root};
    llvm::SmallDenseSet<std::tuple<int, int, int, uint16_t>, 16> LeafSeen;
    int LeafBudget =
        ::neverd::limits::backend::kMedLLVMCodePtrResolveLeafBudget;
    while (!Pending.empty() && LeafBudget-- > 0) {
      MedVar Cur = Pending.back();
      Pending.pop_back();
      if (Cur.isConst()) {
        if (constantOccurrenceMayRelocate(Cur))
          return ConstLeafModel::Symbolized;
        continue;
      }
      auto Key = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                                 Cur.Size);
      if (!LeafSeen.insert(Key).second)
        continue;
      const MedOp *Def = findDef(Cur);
      if (!Def)
        continue;
      switch (Def->Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
        if (auto Forwarded = pointerPreservingInput(*Def))
          Pending.push_back(*Forwarded);
        break;
      case NdOp::INT_ADD:
        for (int I = 0; I < Def->NumInputs; ++I)
          Pending.push_back(Def->Inputs[I]);
        break;
      case NdOp::LOAD:
        break;
      default:
        break;
      }
    }
    return Pending.empty() ? ConstLeafModel::Raw : ConstLeafModel::Incomplete;
  };

  auto compute = [&]() -> std::optional<uint64_t> {
    uint64_t SegVA = 0;
    bool Found = false;
    std::vector<std::pair<MedVar, bool>> Work{{V, false}};
    // Only membership is observed; the value kind keeps sentinel keys outside
    // the valid key domain without reserving any SSA ID or version.
    llvm::SmallDenseSet<std::tuple<int, int, int, int>, 16> Seen;
    // The Seen set bounds the walk to the function's distinct
    // address-arithmetic values; the counter is only a safety cap against a
    // pathological DAG (and is large enough that an index subtree — e.g. a deep
    // PRNG chain feeding the index — never starves the base operands of a `base
    // + index` address).
    int Budget = ::neverd::limits::backend::kMedLLVMCodePtrResolveComputeBudget;
    while (!Work.empty() && Budget-- > 0) {
      auto [Cur, ThroughFrameReload] = Work.back();
      Work.pop_back();

      // In the original address space even a small field displacement can
      // fall inside a low-VA segment with relocation slots. Once we have
      // split a dynamic expression, a proven scalar leaf is not a table
      // base. Still test whole folded expressions and actual address leaves.
      if (Cur.isConst() &&
          Cur.Provenance == ConstantAddressProvenance::Scalar &&
          usesOriginalImageStorage())
        continue;

      // A subexpression that folds to a single constant is a base or an offset:
      // a plain constant, `const + const`, or the ARM biased literal-pool base
      // `const_offset + ldr[pc]` (the table VA split as a constant plus a
      // literal the loader applied).  The folded value locates the table; the
      // address-role audit below proves whether that table evidence actually
      // reaches the result. Representation is tracked separately so consumers
      // can choose between the already-relocated value and a raw-VA rebase.
      if (auto C = traceTableBaseConst(Cur)) {
        const Segment *Seg = Img->getSegmentFor(*C);
        if (Seg && !Seg->isExecutable() && !Seg->Data.empty() &&
            segHasPtrSlots(Seg)) {
          // Callers that can only rebase a raw original VA must not claim an
          // already-symbolized table base: doing so applies the mirror twice.
          // The pointer-table LOAD owner instead requests this segment
          // evidence and follows it with the complete structural role/model
          // proof below, which selects direct use for a symbolized induction
          // and raw rebasing otherwise. A proven frame spill/reload already
          // had this exception because the LOAD hides the representation from
          // the address consumer and its caller performs the direct-use audit.
          ConstLeafModel LeafModel = emittedConstLeafRelocates(Cur);
          if (LeafModel == ConstLeafModel::Incomplete ||
              (LeafModel == ConstLeafModel::Symbolized &&
               !IncludeSymbolizedEvidence && !ThroughFrameReload))
            return std::nullopt;
          uint64_t RunStart = 0, RunEnd = 0;
          readOnlyAfterRelocRun(Seg, RunStart, RunEnd);
          if (Found && SegVA != RunStart)
            return std::nullopt; // bases span distinct mirror runs
          SegVA = RunStart;
          Found = true;
        }
        continue; // fully constant: recorded as a base, else an ignorable
                  // offset
      }
      if (Cur.isConst())
        continue;

      auto K = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                               ThroughFrameReload);
      if (!Seen.insert(K).second)
        continue;
      if (const MedOp *Def = findDef(Cur)) {
        switch (Def->Opcode) {
        case NdOp::INT_ADD:
        case NdOp::INT_SUB:
        case NdOp::INT_AND:
        case NdOp::INT_OR:
        case NdOp::INT_XOR:
        case NdOp::INT_LEFT:
        case NdOp::INT_RIGHT:
        case NdOp::INT_ASHR:
        case NdOp::INT_MULT:
        case NdOp::INT_NEGATE:
        case NdOp::INT_NEG2:
        case NdOp::INT_ZEXT:
        case NdOp::INT_SEXT:
        case NdOp::COPY:
        case NdOp::SUBBYTES:
          for (int I = 0; I < Def->NumInputs; ++I)
            Work.emplace_back(Def->Inputs[I], ThroughFrameReload);
          break;
        case NdOp::SELECT:
          if (!selectPreservesPointerValues(*Def))
            return std::nullopt;
          // The condition chooses a pointer value; it is never part of that
          // value's address provenance.
          Work.emplace_back(Def->Inputs[1], ThroughFrameReload);
          Work.emplace_back(Def->Inputs[2], ThroughFrameReload);
          break;
        case NdOp::LOAD:
          // Stack spill/reload: a register-constrained target (i386/ARM32)
          // spills the table base to a stack slot. Follow only exact all-path
          // reaching STOREs; a whole-function same-key scan admits later and
          // path-only writes and disagrees with the other provenance walkers.
          {
            std::vector<MedVar> Sources;
            if (collectFrameReloadSources(*Def, Sources))
              for (const MedVar &Source : Sources)
                Work.emplace_back(Source, true);
          }
          break;
        default:
          break; // stop at any non-address-arithmetic producer
        }
        continue;
      }
      if (const PhiNode *Phi = findPhi(Cur))
        for (const auto &[PredId, Arg] : Phi->Args) {
          if (!phiIncomingEdgeFeasible(*Phi, PredId))
            continue;
          Work.emplace_back(Arg, ThroughFrameReload);
        }
    }
    return Found ? std::optional<uint64_t>(SegVA) : std::nullopt;
  };

  std::optional<uint64_t> Result = compute();
  PtrTableUniqueSegCache[CacheKey] = Result;
  return Result;
}

const JumpTable *
MedLLVMEmitter::recoveredJumpTableForLoad(const MedOp &Load) const {
  return jumpTableForLoad(Load, /*RequireTerminalExclusive=*/true);
}

const JumpTable *
MedLLVMEmitter::authenticatedJumpTableForLoad(const MedOp &Load) const {
  return jumpTableForLoad(Load, /*RequireTerminalExclusive=*/false);
}

const JumpTable *
MedLLVMEmitter::jumpTableForLoad(const MedOp &Load,
                                 bool RequireTerminalExclusive,
                                 uint64_t *SharedEvidence) const {
  const auto Original =
      TargetArch == Arch::AArch64 && aarch64AddressLoadMedShapeIsValid(Load) &&
              Load.Output.Size == kAddressMemoryPointerBytes
          ? aarch64AddressMemoryInstruction(
                Load.Inputs[kAddressMemoryWordOperand + 1].ConstVal)
          : std::nullopt;
  if (!CurMedFunc || !Img ||
      (Original && (!Original->hasRegisterIndex() || Original->isVector())) ||
      ((Load.Opcode != NdOp::LOAD || Load.NumInputs < 1) && !Original) ||
      Load.Output.isConst() || Load.Output.Size == 0 ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.OriginSeq < 0)
    return nullptr;

  // One call may inspect several input-controlled table records claiming the
  // same LOAD occurrence.  Share the terminal-use account across that entire
  // candidate batch so duplicate certificates cannot multiply the ceiling.
  uint64_t LocalEvidence = TerminalUseEvidenceBudgetForTesting.value_or(
      limits::kMaxJumpTableTerminalUseEvidenceWork);
  uint64_t &TerminalUseEvidenceRemaining =
      SharedEvidence ? *SharedEvidence : LocalEvidence;

  for (const JumpTable &JT : CurMedFunc->JumpTables) {
    // Module arbitration leaves a table's slots suppressible from the pointer
    // mirror; it gives a large module none once its budget runs out.  A table
    // among the code often has no mirror at all, past the limit of a code
    // segment mirrored as one global, and omitting a LOAD only the switch reads
    // never needs its slots suppressed.
    const bool AmongCode =
        JT.HasBaseAddr && Img->DataInCode.count(JT.BaseAddr) != 0;
    // Analysis never suppresses a relocation. A PE32 source switch can
    // still consume its own immutable read once the exact branch, index
    // and every use agree. A target comparison needs the original load.
    const bool DisplayIndex =
        RequireTerminalExclusive && AnalysisRecoveryForSource &&
        TargetArch == Arch::X86 && TargetFormat == BinaryFormat::COFF &&
        CurMedFunc->AnalysisOnly && CurMedFunc->CompleteLiftCoverage &&
        !CurMedFunc->SkippedSSA && JT.AnalysisOnly &&
        !usesOriginalImageStorage() && hasIndexedX86Dispatch(JT) &&
        !CurMedFunc->UnsafeIndirectBranchAddresses.count(JT.InsnAddr);
    const bool CompactIndex =
        RequireTerminalExclusive && JT.TwoLevelIndex &&
        (Load.Output.Size == 1 || Load.Output.Size == 2) &&
        Load.Output.Size < JT.EntrySize;
    if ((!CompactIndex && JT.EntrySize != Load.Output.Size) ||
        JT.Targets.empty() || JT.MutatedUnsafe ||
        (JT.SuppressibleRelocationSlots.empty() && !AmongCode && !DisplayIndex))
      continue;

    // The resolver authenticated a concrete Low LOAD occurrence.  Addr alone
    // is not an identity: one machine instruction can expand to several
    // memory operations, and later Med rewriting can retain the address while
    // changing the value role.  Require the complete stable witness here.
    const bool Authenticated = std::any_of(
        JT.AuthenticatedTableLoads.begin(), JT.AuthenticatedTableLoads.end(),
        [&](const JumpTableOpOccurrence &Occurrence) {
          return Occurrence.Addr == Load.Addr &&
                 Occurrence.Seq == Load.OriginSeq &&
                 Occurrence.Size == Load.Output.Size;
        });
    if (!Authenticated)
      continue;

    // Bind the occurrence to the advertised target-storage role as a second
    // certificate.  Ordinary tables can re-prove one concrete Med base.  A
    // TwoTable address has a runtime SELECT/mask-blend base and deliberately
    // has no single constant Med base; accept that shape only through the
    // exact Low certificate exported as a bound composite selector plan plus
    // complete ownership of both physical pointer runs.
    if (JT.TwoTableSelect) {
      if (!JT.CompositeSelectorUseRef)
        continue;
      const JumpTableCompositeSelectorUseRef &Recipe =
          *JT.CompositeSelectorUseRef;
      auto validPlan = [&](const MedSwitchSelectorPlan &Plan) {
        return Plan.PlanKind == MedSwitchSelectorPlan::Kind::SelectOffset &&
               Recipe.RecipeKind ==
                   JumpTableCompositeSelectorUseRef::Kind::SelectOffset &&
               !Plan.Selector.isConst() && !Plan.Condition.isConst() &&
               Plan.Selector.Size != 0 && Plan.Condition.Size != 0 &&
               Plan.Selector.Size == Recipe.ByteIndex.ExpectedSize &&
               Plan.Condition.Size == Recipe.Condition.ExpectedSize &&
               Plan.ResultSize != 0 && Plan.ResultSize == Recipe.ResultSize &&
               Plan.TrueOffset == Recipe.TrueOffset &&
               Plan.FalseOffset == Recipe.FalseOffset &&
               ((Plan.TrueOffset == 0 &&
                 Plan.FalseOffset == JT.TwoTableOffset) ||
                (Plan.FalseOffset == 0 &&
                 Plan.TrueOffset == JT.TwoTableOffset));
      };
      // This checks the recipe's survival, without substituting its SSA values
      // for this LOAD. The LOAD can precede the dispatch in another block.
      // Every copy of the terminal must retain its own bound recipe; a valid
      // sibling cannot authorize a clone whose selector occurrence changed.
      bool FoundDispatch = false, CompleteDispatch = true;
      for (const MedBlock &Block : CurMedFunc->Blocks) {
        if (1 + Block.Ops.size() > TerminalUseEvidenceRemaining) {
          CompleteDispatch = false;
          break;
        }
        TerminalUseEvidenceRemaining -= 1 + Block.Ops.size();
        for (const MedOp &Op : Block.Ops) {
          if (Op.Opcode != NdOp::INDIR_BR || Op.Addr != JT.InsnAddr)
            continue;
          FoundDispatch = true;
          const auto PlanIt =
              CurMedFunc->SwitchSelectorPlans.find({JT.InsnAddr, Block.Id});
          if (PlanIt == CurMedFunc->SwitchSelectorPlans.end() ||
              !validPlan(PlanIt->second)) {
            CompleteDispatch = false;
            break;
          }
        }
        if (!CompleteDispatch)
          break;
      }
      if (!FoundDispatch || !CompleteDispatch || JT.StorageRanges.size() != 2)
        continue;

      const JumpTableStorageRange &Lo = JT.StorageRanges[0];
      const JumpTableStorageRange &Hi = JT.StorageRanges[1];
      if (Lo.BaseAddr >= Hi.BaseAddr || Lo.EntrySize != Load.Output.Size ||
          Hi.EntrySize != Load.Output.Size ||
          Lo.EntryStride != Load.Output.Size ||
          Hi.EntryStride != Load.Output.Size || Lo.PhysicalSlotCount == 0 ||
          Lo.PhysicalSlotCount != Hi.PhysicalSlotCount ||
          Lo.PhysicalSlotCount > limits::kMaxJumpTableEntries / 2 ||
          JT.Targets.size() != 2 * Lo.PhysicalSlotCount ||
          Lo.PhysicalSlotCount >
              std::numeric_limits<uint64_t>::max() / Load.Output.Size ||
          uint64_t(Lo.PhysicalSlotCount) * Load.Output.Size !=
              JT.TwoTableOffset)
        continue;

      bool CompleteStorage = true;
      size_t CertifiedSlots = 0;
      for (const JumpTableStorageRange *Range : {&Lo, &Hi}) {
        for (uint64_t I = 0; I < Range->PhysicalSlotCount; ++I) {
          if (I != 0 &&
              Range->EntryStride > (InvalidVA - Range->BaseAddr) / I) {
            CompleteStorage = false;
            break;
          }
          const va_t Slot = Range->BaseAddr + I * Range->EntryStride;
          if (!Img->CodePtrRelocSlots.count(Slot) ||
              !JT.suppressesRelocationSlot(Slot)) {
            CompleteStorage = false;
            break;
          }
          ++CertifiedSlots;
        }
        if (!CompleteStorage)
          break;
      }
      if (!CompleteStorage ||
          CertifiedSlots != JT.SuppressibleRelocationSlots.size())
        continue;
    } else {
      uint64_t Base = 0;
      bool HaveBase = false;
      std::vector<MedVar> IndexTerms;
      bool Decomposed = false;
      if (Original) {
        if (Original->stackBase() || Original->isVector() || JT.IsRelative ||
            !JT.HasBaseAddr || JT.PreScaledIndex || JT.TwoLevelIndex ||
            !JT.HasDispatchSlotMap || JT.SlotIndices.empty() ||
            (uint64_t{1} << Original->indexShift()) != JT.EntrySize)
          continue;
        const auto Address =
            traceTableBaseConst(Load.Inputs[kAddressMemoryBaseOperand + 1]);
        const uint32_t Last =
            *std::max_element(JT.SlotIndices.begin(), JT.SlotIndices.end());
        if (!Address || *Address != JT.BaseAddr ||
            !Original->controlIndependentAddressRange(*Address, Last))
          continue;
        Base = *Address;
        HaveBase = Decomposed = true;
        IndexTerms.push_back(Load.Inputs[kAddressMemoryIndexOperand + 1]);
      } else
        Decomposed = collectIndexedGlobalBase(Load.Inputs[0], Base, HaveBase,
                                              IndexTerms) &&
                     HaveBase;
      if (!Decomposed) {
        Base = 0;
        HaveBase = false;
        IndexTerms.clear();
        Decomposed = collectLiteralPoolBase(Load.Inputs[0], Base, HaveBase,
                                            IndexTerms) &&
                     HaveBase;
      }
      if (!Decomposed && JT.HasBaseAddr && JT.BaseAddr == 0) {
        Base = 0;
        HaveBase = true;
        Decomposed = true;
      }
      // A table among the code is data the loader found between instructions
      // (DataInCode), which the decomposition above refuses as bytes an
      // executable section owns.  This certificate needs only the table's own
      // base: match the address forwarding `base + index` alone.
      if (!Decomposed && JT.HasBaseAddr && Img->DataInCode.count(JT.BaseAddr)) {
        IndexTerms.clear();
        MedVar Address = Load.Inputs[0];
        for (
            int Step = 0;
            Step <
                ::neverd::limits::backend::
                    kMedLLVMCodePtrResolveMedLLVMEmitterJumpTableForLoadStepLimit &&
            !Address.isConst();
            ++Step) {
          const MedOp *Def = lookupDef(Address);
          if (!Def)
            break;
          if (auto Forwarded = pointerPreservingInput(*Def)) {
            Address = *Forwarded;
            continue;
          }
          if (Def->Opcode == NdOp::INT_ADD && Def->NumInputs == 2)
            for (int Side = 0; Side < 2 && !Decomposed; ++Side) {
              const MedVar &Constant = Def->Inputs[Side];
              if (!Constant.isConst())
                continue;
              const uint64_t Mask =
                  Constant.Size == 0 || Constant.Size >= 8
                      ? ~uint64_t(0)
                      : (uint64_t(1) << (8 * Constant.Size)) - 1;
              const uint64_t CandidateBase = Constant.ConstVal & Mask;
              const bool MatchesBase =
                  CompactIndex
                      ? std::any_of(
                            JT.StorageRanges.begin(), JT.StorageRanges.end(),
                            [&](const JumpTableStorageRange &Range) {
                              return Range.EntrySize == Load.Output.Size &&
                                     Range.PhysicalSlotCount != 0 &&
                                     Range.BaseAddr == CandidateBase;
                            })
                      : CandidateBase == JT.BaseAddr;
              if (MatchesBase && !Def->Inputs[1 - Side].isConst()) {
                IndexTerms.push_back(Def->Inputs[1 - Side]);
                Base = CandidateBase;
                HaveBase = Decomposed = true;
              }
            }
          break;
        }
      }
      if (!Decomposed || !HaveBase)
        continue;
      const bool OwnsBase =
          std::any_of(JT.StorageRanges.begin(), JT.StorageRanges.end(),
                      [&](const JumpTableStorageRange &Range) {
                        return Range.EntrySize == Load.Output.Size &&
                               Range.ownsStorageAddress(Base);
                      });
      if (!OwnsBase) {
        // A sparse dispatch can use table[2] and table[3] without owning
        // table[0]. The decomposed base is its logical address origin, not
        // an additional memory read. Keep the exact Low LOAD witness above,
        // and require complete slot ownership before accepting that origin.
        // Whole-object identity alone cannot authorize any filler slot.
        if (!JT.HasBaseAddr || Base != JT.BaseAddr || IndexTerms.empty() ||
            JT.IsRelative || JT.TwoLevelIndex || !JT.HasDispatchSlotMap ||
            JT.SlotIndices.size() != JT.Targets.size() ||
            JT.SlotIndices.size() != JT.SuppressibleRelocationSlots.size() ||
            JT.Targets.size() > limits::kMaxJumpTableEntries)
          continue;
        const uint64_t Stride = JT.EntryStride ? JT.EntryStride : JT.EntrySize;
        if (Stride < JT.EntrySize || JT.StorageRanges.empty() ||
            JT.StorageRanges.size() >
                TerminalUseEvidenceRemaining / JT.Targets.size())
          continue;
        TerminalUseEvidenceRemaining -=
            JT.StorageRanges.size() * JT.Targets.size();

        bool CompleteStorage = true;
        std::set<va_t> CertifiedSlots;
        for (uint32_t Index : JT.SlotIndices) {
          if (Index != 0 && Stride > (InvalidVA - Base) / Index) {
            CompleteStorage = false;
            break;
          }
          const va_t Slot = Base + uint64_t(Index) * Stride;
          const bool OwnsSlot = std::any_of(
              JT.StorageRanges.begin(), JT.StorageRanges.end(),
              [&](const JumpTableStorageRange &Range) {
                return Range.EntrySize == Load.Output.Size &&
                       Range.ownsStorageAddress(Slot) &&
                       (Slot - Range.BaseAddr) % Range.EntryStride == 0;
              });
          if (!OwnsSlot || !Img->CodePtrRelocSlots.count(Slot) ||
              !JT.suppressesRelocationSlot(Slot) ||
              !CertifiedSlots.insert(Slot).second) {
            CompleteStorage = false;
            break;
          }
        }
        if (!CompleteStorage)
          continue;
      }
    }

    if (!RequireTerminalExclusive)
      return &JT;

    // Suppressed relocation slots need no independent mirror when this exact
    // target LOAD is semantically consumed only by the recovered switch.  Walk
    // the post-SSA use graph in the forward direction: pure target transforms
    // and PHIs are allowed, but any memory/control/observable use other than
    // this JT's terminal INDIR_BR keeps the normal mirror path mandatory.
    struct UseClosureItem {
      MedVar Value;
      bool MayReachTerminal = false;
    };
    std::vector<UseClosureItem> Work;
    std::set<std::pair<AddressProvenanceVarKey, bool>> Seen;
    bool ReachesTerminalBranch = false;
    bool EscapesSwitch = false;
    auto consumeEvidence = [&](uint64_t Amount) {
      if (Amount > TerminalUseEvidenceRemaining) {
        EscapesSwitch = true;
        return false;
      }
      TerminalUseEvidenceRemaining -= Amount;
      return true;
    };
    std::set<AddressProvenanceVarKey> AuxiliaryUses;
    if (!visitMedAuxiliaryUses(
            *CurMedFunc,
            [&](const MedVar &Value) {
              if (!Value.isConst() && Value.Size != 0)
                AuxiliaryUses.insert(addressProvenanceVarKey(Value));
            },
            consumeEvidence))
      continue;
    auto enqueue = [&](const MedVar &Value, bool MayReachTerminal) {
      // Prepay retained closure state as well as the later traversal so an
      // adversarial fan-out cannot grow Work past the finite proof account.
      if (!consumeEvidence(1))
        return;
      Work.push_back({Value, MayReachTerminal});
    };
    enqueue(Load.Output, true);
    while (!Work.empty() && !EscapesSwitch) {
      if (!consumeEvidence(1))
        break;
      const UseClosureItem Item = Work.back();
      Work.pop_back();
      const MedVar Current = Item.Value;
      const AddressProvenanceVarKey CurrentKey =
          addressProvenanceVarKey(Current);
      if (!Seen.insert({CurrentKey, Item.MayReachTerminal}).second)
        continue;
      if (AuxiliaryUses.count(CurrentKey)) {
        EscapesSwitch = true;
        break;
      }

      for (const MedBlock &Block : CurMedFunc->Blocks) {
        if (!consumeEvidence(1))
          break;
        for (const PhiNode &Phi : Block.Phis) {
          if (!consumeEvidence(1) ||
              !consumeEvidence(uint64_t(Phi.Args.size())))
            break;
          bool Used = false;
          for (const auto &[Pred, Arg] : Phi.Args) {
            (void)Pred;
            Used |= addressProvenanceVarKey(Arg) == CurrentKey;
          }
          if (Used) {
            // A PHI is an observable escape only through its consumers.  Keep
            // walking the exact SSA output so a loop-carried target register
            // that is used solely by this recovered INDIR_BR remains safe,
            // while any STORE/CALL/RETURN/other branch reached from the PHI is
            // still rejected below.
            enqueue(Phi.Output, Item.MayReachTerminal);
          }
        }
        if (EscapesSwitch)
          break;
        for (const MedOp &Op : Block.Ops) {
          if (!consumeEvidence(1 + uint64_t(Op.NumInputs)))
            break;
          bool Used = false;
          for (uint8_t I = 0; I < Op.NumInputs; ++I)
            Used |= addressProvenanceVarKey(Op.Inputs[I]) == CurrentKey;
          if (!Used)
            continue;

          if (Op.Opcode == NdOp::INDIR_BR && Op.Addr == JT.InsnAddr) {
            if (Item.MayReachTerminal && !CompactIndex &&
                (!DisplayIndex ||
                 directSwitchSelector(*CurMedFunc, JT, Block.Id))) {
              ReachesTerminalBranch = true;
              continue;
            }
            EscapesSwitch = true;
            break;
          }

          switch (Op.Opcode) {
          case NdOp::COPY:
          case NdOp::INT_ZEXT:
          case NdOp::INT_SEXT:
            if (Op.Output.Size == 0 || Op.Output.isConst())
              EscapesSwitch = true;
            else
              enqueue(Op.Output, Item.MayReachTerminal);
            break;
          case NdOp::SUBBYTES:
            if (Op.NumInputs < 2 || !Op.Inputs[1].isConst() ||
                Op.Inputs[1].ConstVal != 0 || Op.Output.Size == 0 ||
                Op.Output.isConst())
              EscapesSwitch = true;
            else
              enqueue(Op.Output, Item.MayReachTerminal);
            break;
          case NdOp::INT_ADD:
          case NdOp::INT_SUB: {
            // i386 GOTOFF tables load a target delta and add the GOT base
            // before the terminal branch.  A final-CFG GOTPC certificate
            // proves that exact base SSA is the linker model zero, so this is
            // value transport just like COPY.  Do not generalize to an
            // arbitrary stable/numeric zero: only the bound scalar-model
            // occurrence may discharge the extra operand.
            if (Op.NumInputs != 2 || Op.Output.Size != Current.Size ||
                Op.Output.isConst()) {
              EscapesSwitch = true;
              break;
            }
            const bool CurrentOnLeft =
                addressProvenanceVarKey(Op.Inputs[0]) == CurrentKey;
            const bool CurrentOnRight =
                addressProvenanceVarKey(Op.Inputs[1]) == CurrentKey;
            const MedVar *ZeroInput = nullptr;
            if (CurrentOnLeft != CurrentOnRight) {
              if (CurrentOnLeft)
                ZeroInput = &Op.Inputs[1];
              else if (Op.Opcode == NdOp::INT_ADD)
                ZeroInput = &Op.Inputs[0];
            }
            if (!ZeroInput || !valueIsAuthenticatedModelZero(*ZeroInput)) {
              // Arithmetic used only to synthesize dead flags is not an
              // observable escape.  Track the destructive side result as
              // non-terminal taint: it may die in pure SSA, but any later
              // branch/store/call/return (including this JT's branch) vetoes
              // suppression.
              enqueue(Op.Output, false);
              break;
            }
            enqueue(Op.Output, Item.MayReachTerminal);
            break;
          }
          case NdOp::LOAD:
            // A compact index is consumed by the exact authenticated inner
            // table read, whose own value must be exclusive to this switch.
            // Its scalar result may flow through address arithmetic, but a
            // different load or any observable use still vetoes omission.
            // Width strictly increases on this one nested query, so it cannot
            // recurse back to the outer read. Both closures share one budget.
            if (CompactIndex && Op.NumInputs == 1 &&
                Op.Output.Size == JT.EntrySize &&
                addressProvenanceVarKey(Op.Inputs[0]) == CurrentKey &&
                jumpTableForLoad(Op, true, &TerminalUseEvidenceRemaining) ==
                    &JT)
              ReachesTerminalBranch = true;
            else
              EscapesSwitch = true;
            break;
          case NdOp::STORE: {
            // A register-pressure spill carries the target to the reloads of
            // its frame slot (`mov [esp+8], eax` ... `jmp [esp+8]`).  Those
            // reloads continue this closure.  Every other frame reader that
            // may overlap the slot, an escaping slot address, or an
            // intrinsic that takes a frame address could observe the stored
            // target, and is an escape.
            const bool SpillsTarget =
                Op.NumInputs == 2 &&
                Op.MemoryOrdering == NdMemoryOrdering::None &&
                Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                addressProvenanceVarKey(Op.Inputs[1]) == CurrentKey &&
                addressProvenanceVarKey(Op.Inputs[0]) != CurrentKey;
            const auto Slot = SpillsTarget ? canonicalFrameSlotKey(Op.Inputs[0])
                                           : std::nullopt;
            if (!Slot || stackSlotAddressEscapes(Op.Inputs[0])) {
              EscapesSwitch = true;
              break;
            }
            for (const MedBlock &ReadBlock : CurMedFunc->Blocks) {
              for (const MedOp &Read : ReadBlock.Ops) {
                if (!consumeEvidence(1 + uint64_t(Read.NumInputs)))
                  break;
                if (Read.Opcode == NdOp::INTRINSIC) {
                  if (std::any_of(Read.Inputs.begin(),
                                  Read.Inputs.begin() + Read.NumInputs,
                                  [&](const MedVar &Input) {
                                    return varMayBeFrameAddress(Input);
                                  })) {
                    EscapesSwitch = true;
                    break;
                  }
                  continue;
                }
                const bool ReadsMemory = Read.Opcode == NdOp::LOAD ||
                                         Read.Opcode == NdOp::ATOMIC_XCHG ||
                                         Read.Opcode == NdOp::ATOMIC_ADD ||
                                         Read.Opcode == NdOp::ATOMIC_CMPXCHG;
                if (!ReadsMemory || Read.NumInputs < 1 ||
                    Read.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
                    !varMayBeFrameAddress(Read.Inputs[0]) ||
                    frameAccessesProvenDisjoint(Read.Inputs[0],
                                                Read.Output.Size, Op.Inputs[0],
                                                Current.Size))
                  continue;
                std::vector<MedVar> Sources;
                const bool ExactReload =
                    Read.Opcode == NdOp::LOAD &&
                    Read.MemoryOrdering == NdMemoryOrdering::None &&
                    Read.Output.Size == Current.Size &&
                    canonicalFrameSlotKey(Read.Inputs[0]) == Slot &&
                    collectFrameReloadSources(Read, Sources) &&
                    !Sources.empty() &&
                    std::all_of(Sources.begin(), Sources.end(),
                                [&](const MedVar &Source) {
                                  return addressProvenanceVarKey(Source) ==
                                         CurrentKey;
                                });
                if (!ExactReload) {
                  EscapesSwitch = true;
                  break;
                }
                enqueue(Read.Output, Item.MayReachTerminal);
              }
              if (EscapesSwitch)
                break;
            }
            break;
          }
          default:
            if (operationUsesRelocatableCodeIdentity(Op.Opcode) &&
                Op.Output.Size != 0 && !Op.Output.isConst())
              enqueue(Op.Output, false);
            else
              EscapesSwitch = true;
            break;
          }
          if (EscapesSwitch)
            break;
        }
        if (EscapesSwitch)
          break;
      }
    }
    if (ReachesTerminalBranch && !EscapesSwitch)
      return &JT;
  }
  return nullptr;
}

void MedLLVMEmitter::collectSuppressedTableAddressOps(const MedFunc &Func) {
  SuppressedTableAddressOps.clear();
  // Only a recovered switch load can suppress its SSA address chain.
  if (Func.JumpTables.empty() || Func.SkippedSSA)
    return;

  // Every read of a value, in operations and in the function's records of
  // call arguments, selectors, address models and result fields.
  using ValueKey = std::pair<int, int>;
  std::map<ValueKey, unsigned> Uses;
  auto use = [&](const MedVar &V) {
    if (!V.isConst())
      ++Uses[{V.Id, V.SSAVer}];
  };
  struct Definition {
    int Block;
    int Index;
    const MedOp *Op;
  };
  std::map<ValueKey, Definition> Defs;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &Arg : Phi.Args)
        use(Arg.second);
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Dead)
        continue;
      for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
        use(Op.Inputs[Input]);
      if (!Op.Output.isConst() && Op.Output.Size > 0)
        Defs[{Op.Output.Id, Op.Output.SSAVer}] = {Block.Id, static_cast<int>(I),
                                                  &Op};
    }
  }
  visitMedAuxiliaryUses(Func, use, [](uint64_t) { return true; });

  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Load : Block.Ops) {
      // Source projection retains the AArch64 architectural LOAD itself, but
      // supplies its base from the recovered original-byte storage. A direct
      // constant COPY used by that read alone must not first materialize an
      // independent relocation mirror containing unreachable code labels.
      if (!Load.Dead && OriginalImageStorageForSource && Img && Img->isELF() &&
          TargetArch == Arch::AArch64 &&
          aarch64AddressLoadMedShapeIsValid(Load)) {
        const MedVar &Address = Load.Inputs[kAddressMemoryBaseOperand + 1];
        const ValueKey Key{Address.Id, Address.SSAVer};
        const auto Def = Defs.find(Key);
        if (!Address.isConst() && Def != Defs.end() && Uses[Key] == 1 &&
            Def->second.Op->Opcode == NdOp::COPY &&
            Def->second.Op->NumInputs == 1 &&
            Def->second.Op->Inputs[0].isConst())
          if (const auto *Table = recoveredJumpTableForLoad(Load))
            if (const auto Instruction = aarch64AddressMemoryInstruction(
                    Load.Inputs[kAddressMemoryWordOperand + 1].ConstVal);
                Instruction && Instruction->hasRegisterIndex() &&
                !Instruction->stackBase() &&
                aarch64OriginalJumpTableMemory(*Img, *Instruction, *Table))
              SuppressedTableAddressOps.insert(
                  {Def->second.Block, Def->second.Index});
      }

      if (Load.Dead || Load.Opcode != NdOp::LOAD || Load.NumInputs < 1 ||
          Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !recoveredJumpTableForLoad(Load))
        continue;
      // Follow the address back while each value is a temporary its one
      // consumer, the omitted LOAD or an operation already skipped, reads:
      // copies and extensions forward it, and the addition of a constant
      // (the table's base) forms it from the index, which the switch still
      // reads and so is left alone.
      MedVar Address = Load.Inputs[0];
      while (!Address.isConst() && Address.Kind == MedVar::Temp) {
        const ValueKey Key{Address.Id, Address.SSAVer};
        const auto Def = Defs.find(Key);
        if (Uses[Key] != 1 || Def == Defs.end())
          break;
        const MedOp &Op = *Def->second.Op;
        const bool Forwards =
            Op.NumInputs >= 1 &&
            (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
             Op.Opcode == NdOp::INT_SEXT ||
             (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
              Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0));
        const bool AddsBase =
            (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
            Op.NumInputs == 2 &&
            (Op.Inputs[0].isConst() || Op.Inputs[1].isConst());
        if (!Forwards && !AddsBase)
          break;
        SuppressedTableAddressOps.insert(
            {Def->second.Block, Def->second.Index});
        if (AddsBase)
          break;
        Address = Op.Inputs[0];
      }
    }
}

llvm::Value *MedLLVMEmitter::tryResolveCodePtrTablePtr(
    const MedVar &AddrVar, llvm::IRBuilder<> &Builder,
    bool AllowImplicitZeroBase, const MedVar *LoadedValue) {
  if (!CurMedFunc || !Img || AddrVar.isConst())
    return nullptr;
  // i386 PIC data at a displacement from the GOT is a pointer-table access
  // only where that sum lies in a table of relocated pointers.  The GOT's own
  // segment holds the PLT's slots, which must not claim the read.
  if (const auto Got = matchI386GotRelative(AddrVar);
      Got && !segHasPtrRelocSlots(Img->getSegmentFor(Got->Base)))
    return nullptr;

  const MedOp *LoadedOp = LoadedValue ? lookupDef(*LoadedValue) : nullptr;
  const JumpTable *RecoveredJumpTable =
      LoadedOp ? authenticatedJumpTableForLoad(*LoadedOp) : nullptr;

  // The relocation mirror owns the memory representation of its complete
  // read-only run, including adjacent narrow scalar fields.  Do not confuse
  // that container role with the loaded value's callable role: indirect-call
  // and indirect-branch consumers validate the exact LOAD domain separately.
  // RecoveredJumpTable is used below only to discharge an otherwise unsafe
  // indexed term for the exact switch table that feeds its terminal branch.
  if (LoadedValue && LoadedValue->Size != 0 && Img->getPointerSize() != 0 &&
      LoadedValue->Size != Img->getPointerSize() && !RecoveredJumpTable) {
    const PointerTableLoadRoleSummary MemoryRoles =
        classifyPointerTableLoadRoles(*LoadedValue,
                                      /*RequirePointerWidth=*/false);
    const bool RelocationOwnedAccess =
        MemoryRoles.Complete && !MemoryRoles.SawConflict &&
        (MemoryRoles.SawCode || MemoryRoles.SawData || MemoryRoles.SawImport);
    if (!RelocationOwnedAccess)
      return nullptr;
  }

  // Path 1: one constant base + runtime index addends, the common
  // `lea table; mov (table,idx)` shape.  The base is a direct constant (x86-64
  // rip-relative / AArch64 ADRP / i386 GOTOFF) or folds through an ARM literal-
  // pool load (`ldr rN,[pc]; add rN,pc`).
  uint64_t Base = 0;
  bool HaveBase = false;
  std::vector<MedVar> IdxTerms;
  bool HaveConst =
      collectIndexedGlobalBase(AddrVar, Base, HaveBase, IdxTerms) && HaveBase &&
      !IdxTerms.empty();
  if (!HaveConst) {
    Base = 0;
    HaveBase = false;
    IdxTerms.clear();
    HaveConst = collectLiteralPoolBase(AddrVar, Base, HaveBase, IdxTerms) &&
                HaveBase && !IdxTerms.empty();
  }

  // In an ET_REL/MH_OBJECT image the first pointer table may start at VA 0.
  // The linked expression `table + index*stride` then contains no observable
  // base term at all: it is just `index*stride`.  Recover that algebraic zero
  // only from a relocation-proven pointer slot at zero and a fully numeric,
  // non-frame address expression.  This is occurrence proof, not a general
  // invitation to reinterpret integer zero as an address.
  if (!HaveConst && AllowImplicitZeroBase &&
      Img->hasRelocationProvenanceAt(0) && !varIsFrameDerived(AddrVar) &&
      valueIsStableAddressOffset(AddrVar)) {
    const Segment *ZeroSeg = Img->getSegmentFor(0);
    const bool PointerSlotAtZero = Img->CodePtrRelocSlots.count(0) ||
                                   Img->DataPtrRelocSlots.count(0) ||
                                   EffectiveImportStorageSlots.count(0) ||
                                   ExternalFunctionPointerSlots.count(0);
    if (ZeroSeg && !ZeroSeg->isExecutable() && PointerSlotAtZero) {
      Base = 0;
      HaveBase = true;
      IdxTerms = {AddrVar};
      HaveConst = true;
    }
  }
  const bool RecoveredIndexedJumpTable =
      RecoveredJumpTable && RecoveredJumpTable->HasBaseAddr && HaveConst &&
      Base == RecoveredJumpTable->BaseAddr;
  // A single recognized pointer-table base does not make every remaining term
  // an index.  Prove each term stays scalar in rebuilt IR before Path 1 may
  // claim the access; otherwise a recurrent rodata pointer (or another mapped
  // base) can be hidden in IdxTerms and added to the mirror address.  Do not
  // fall through to Path 2 after this concrete decomposition failed its
  // uniqueness proof, because ptrTableUniqueSegment intentionally reports only
  // the pointer-table component and would hide the same unsafe term again.
  bool UnsafeIndexedTerms = false;
  if (HaveConst)
    for (const MedVar &Term : IdxTerms)
      if (!valueIsStableAddressOffset(Term)) {
        UnsafeIndexedTerms = true;
        break;
      }
  if (HaveConst && (!UnsafeIndexedTerms || RecoveredIndexedJumpTable)) {
    // Redirect only into a segment that holds pointer slots; also gate out
    // frame-derived "indices" that would be stack-pointer arithmetic.
    uint64_t SegVA = 0;
    if (auto *G = buildCodePtrSegmentGlobal(Base, SegVA, Base)) {
      bool FrameIdx = false;
      for (const auto &T : IdxTerms)
        if (varIsFrameDerived(T)) {
          FrameIdx = true;
          break;
        }
      if (!FrameIdx) {
        // Byte offset into the mirror = (base - segment base) + runtime index.
        unsigned AddrBits = AddrVar.Size > 0 ? AddrVar.Size * 8 : 64;
        auto *IdxTy = llvm::IntegerType::get(*Ctx, AddrBits);
        llvm::Value *IdxVal = llvm::ConstantInt::get(IdxTy, Base - SegVA);
        bool Ok = true;
        for (const auto &T : IdxTerms) {
          llvm::Value *TV = getVar(T, Builder);
          if (!TV) {
            Ok = false;
            break;
          }
          if (TV->getType()->isPointerTy())
            TV = Builder.CreatePtrToInt(TV, IdxTy);
          else if (TV->getType() != IdxTy)
            TV = Builder.CreateZExtOrTrunc(TV, IdxTy);
          IdxVal = Builder.CreateAdd(IdxVal, TV, "cptidx");
        }
        if (Ok)
          return Builder.CreateGEP(llvm::Type::getInt8Ty(*Ctx), G, IdxVal,
                                   "cptptr");
      }
    }
  }
  if (UnsafeIndexedTerms && !RecoveredIndexedJumpTable)
    return nullptr;

  // Path 2: the base is a SELECT/PHI or branchless AND/OR mask of several base
  // constants (a `cond ? A[i] : B[j]` pointer select), so path 1 cannot isolate
  // a single constant base.  When every base-like constant in the address lands
  // in ONE pointer-table segment, the whole address provably indexes that
  // segment, so redirect by the address's own value: GEP(@seg, addr - segVA).
  auto SelSegOpt =
      ptrTableUniqueSegment(AddrVar, /*IncludeSymbolizedEvidence=*/true);
  if (SelSegOpt) {
    const uint64_t SelSeg = *SelSegOpt;
    // Recovered switch metadata deliberately keeps ordinary, dead residual
    // jump-table loads out of generic constant symbolization.  A residual
    // LOAD whose complete address domain reaches only code/import relocation
    // slots is different: it is the live computed-goto/function-pointer
    // access itself and must use the relocation mirror.  Let the shared
    // occurrence-level lane classifier grant that narrow ownership instead of
    // making this address-role walk rediscover slot semantics independently.
    bool HasCompleteCallableLoadDomain = false;
    if (LoadedValue) {
      const PointerTableLoadRoleSummary Roles =
          classifyPointerTableLoadRoles(*LoadedValue);
      HasCompleteCallableLoadDomain =
          Roles.Load && Roles.Load->NumInputs >= 1 && Roles.isCallableOnly() &&
          addressProvenanceVarKey(Roles.Load->Inputs[0]) ==
              addressProvenanceVarKey(AddrVar);
      if (HasCompleteCallableLoadDomain)
        for (uint64_t Slot : Roles.Slots) {
          const Segment *SlotSeg = Img->getSegmentFor(Slot);
          uint64_t RunStart = 0, RunEnd = 0;
          if (!SlotSeg || SlotSeg->isExecutable()) {
            HasCompleteCallableLoadDomain = false;
            break;
          }
          readOnlyAfterRelocRun(SlotSeg, RunStart, RunEnd);
          if (RunStart != SelSeg || Slot < RunStart || Slot >= RunEnd) {
            HasCompleteCallableLoadDomain = false;
            break;
          }
        }
    }
    // The role proof below admits an address only inside a run that the
    // lockstep mirror predicate owns, or through the callable load domain.
    // A run whose only code slots belong to recovered switches, which dispatch
    // without the mirror, owns no address here.  Its accesses are ordinary
    // read-only data and belong to the read-only resolver, which still fails
    // closed on its own provenance proof.
    if (!HasCompleteCallableLoadDomain && !addrInCodePtrMirrorRun(SelSeg))
      return nullptr;
    auto belongsToClaimedCodeTableRun = [&](uint64_t Address) {
      if (addrInCodePtrMirrorRun(Address))
        return true;
      if (!HasCompleteCallableLoadDomain)
        return false;
      const Segment *Seg = Img->getSegmentFor(Address);
      if (!Seg || Seg->isExecutable() || !segHasPtrRelocSlots(Seg))
        return false;
      uint64_t RunStart = 0, RunEnd = 0;
      readOnlyAfterRelocRun(Seg, RunStart, RunEnd);
      return RunStart == SelSeg && Address >= RunStart && Address < RunEnd;
    };
    // ptrTableUniqueSegment deliberately discovers segment evidence in a broad
    // arithmetic DAG; uniqueness alone is not proof that the RESULT carries a
    // pointer. Prove value roles structurally before Path 2 claims the access:
    // a table component may flow only through a complete-width forwarder, every
    // value arm of a selection/PHI, or the unique pointer side of ADD/SUB.
    // Merely appearing in a condition, mask, multiplier, shift, or other scalar
    // input is invalid provenance.
    enum class AddressRole { Invalid, Scalar, PointerTable };
    enum class AddressModel { Raw, Symbolized };
    struct AddressProof {
      AddressRole Role = AddressRole::Invalid;
      uint64_t Segment = 0;
      AddressModel Model = AddressModel::Raw;
      va_t ExactBase = InvalidVA;
    };
    auto invalidProof = []() { return AddressProof{}; };
    auto scalarProof = []() {
      return AddressProof{AddressRole::Scalar, 0, AddressModel::Raw};
    };
    auto tableProof = [](uint64_t Segment,
                         AddressModel Model = AddressModel::Raw) {
      return AddressProof{AddressRole::PointerTable, Segment, Model};
    };
    auto pointerTableRunStart = [&](const Segment *Seg) {
      uint64_t RunStart = Seg->VA, RunEnd = Seg->VA + Seg->Data.size();
      readOnlyAfterRelocRun(Seg, RunStart, RunEnd);
      return RunStart;
    };
    // A masked runtime word can select only a bounded byte range of the
    // original mirror. This says nothing about which slots are callable:
    // the dispatch still checks the value loaded from the selected slot.
    auto boundedMirrorIndex = [&](const MedVar &Offset,
                                  const AddressProof &Pointer) {
      constexpr unsigned WordBytes = sizeof(uint32_t);
      if (TargetArch != Arch::ARM || !Img->isELF() || Img->IsRelocatable ||
          !LoadedOp || LoadedOp->Output.Size != WordBytes ||
          Pointer.ExactBase == InvalidVA || Pointer.ExactBase > UINT32_MAX ||
          Pointer.Model != AddressModel::Raw || Offset.isConst() ||
          Offset.Size != WordBytes)
        return false;
      const auto *Scale = lookupDef(Offset);
      if (!Scale || Scale->Opcode != NdOp::INT_LEFT || Scale->NumInputs != 2 ||
          !Scale->Inputs[1].isConst() ||
          Scale->Inputs[1].ConstVal != llvm::Log2_32(WordBytes) ||
          Scale->Inputs[0].isConst() || Scale->Inputs[0].Size != WordBytes)
        return false;
      const auto *Mask = lookupDef(Scale->Inputs[0]);
      if (!Mask || Mask->Opcode != NdOp::INT_AND || Mask->NumInputs != 2 ||
          !Mask->Inputs[1].isConst() ||
          !constantIsStableAddressOffset(Mask->Inputs[1]) ||
          Mask->Inputs[1].ConstVal >= limits::kMaxJumpTableEntries ||
          Mask->Inputs[0].isConst() || Mask->Inputs[0].Size != WordBytes)
        return false;
      const auto *Word = lookupDef(Mask->Inputs[0]);
      if (!Word || Word->Opcode != NdOp::LOAD || Word->NumInputs != 1 ||
          Word->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Word->Output.Size != WordBytes || traceValueVA(Word->Inputs[0]) ||
          varIsFrameDerived(Word->Inputs[0]))
        return false;
      const uint64_t Last = Pointer.ExactBase +
                            Mask->Inputs[1].ConstVal * WordBytes + WordBytes -
                            1;
      return Last <= UINT32_MAX &&
             completePointerMirrorRun(Pointer.ExactBase) == Pointer.Segment &&
             completePointerMirrorRun(Last) == Pointer.Segment;
    };
    // Prove the entire recurrence graph before accepting any cycle. A PHI
    // inside a multi-header recurrence need not have an initializer among its
    // own incoming arms. Every transport must preserve a full pointer, all
    // external leaves must agree, and every node must reach an initializer.
    // The last check excludes a disconnected uninitialized cycle hidden in
    // one arm of an otherwise anchored PHI.
    auto proveTableRecurrence = [&](const MedVar &Root) -> AddressProof {
      using Key = std::pair<AddressProvenanceVarKey, bool>;
      std::map<Key, std::vector<Key>> Users;
      std::set<Key> Visited, Anchored;
      std::vector<std::pair<MedVar, bool>> Work{{Root, false}};
      std::vector<Key> Anchors;
      std::optional<DataBaseIdentity> Base;
      size_t Budget = limits::kMaxPointerRecurrenceEvidenceWork;
      bool Advances = false;
      while (!Work.empty()) {
        auto [Value, Direct] = Work.back();
        Work.pop_back();
        if (!Budget--)
          return invalidProof();
        const Key K{addressProvenanceVarKey(Value), Direct && Value.isConst()};
        if (!Visited.insert(K).second)
          continue;
        auto Identity = pureReadOnlyBaseIdentity(Value, Direct);
        // A linked A32 routine may rematerialize the same table with a
        // different PC-relative literal on each path through the loop.
        // Each leaf needs its own immutable word, not just a matching VA.
        if (!Identity && TargetArch == Arch::ARM && Img->isELF() &&
            !Img->IsRelocatable && !Value.isConst() &&
            Value.Size == Img->getPointerSize()) {
          const auto *Op = lookupDef(Value);
          if (Op && Op->Opcode == NdOp::INT_ADD && Op->NumInputs == 2) {
            bool Loaded = false, Arithmetic = false;
            auto VA =
                traceTableBaseConst(Value, 0, &Loaded, nullptr, &Arithmetic);
            std::set<uint64_t> Pointers;
            if (VA && Loaded && Arithmetic &&
                belongsToClaimedCodeTableRun(*VA) &&
                !recoverAbsoluteDataPointerLoadTargets(Value, Pointers))
              Identity = DataBaseIdentity{*VA, Value.Size, false,
                                          Img->layoutAddressOwner(*VA)};
          }
        }
        // The address of a complete mutable mirror is stable even when its
        // cells change. Only an exact constant occurrence already materialized
        // through that mirror can anchor this case. A load from mutable bytes
        // cannot establish an initializer, and the immutable-data proofs keep
        // their separate storage requirement.
        if (!Identity && Value.isConst() &&
            Value.Size == Img->getPointerSize() &&
            dataOccurrenceSymbolizes(Value, Direct)) {
          uint64_t Address = 0, Owner = InvalidVA;
          if (resolveMaterializableDataAddress(Value, Address, &Owner)) {
            const uint64_t OwnerAddress = Owner == InvalidVA ? Address : Owner;
            if (completePointerMirrorRun(OwnerAddress)) {
              if (const auto *Sec = Img->getSectionFor(OwnerAddress))
                Owner = Sec->VA;
              else
                Owner = Img->getSegmentFor(OwnerAddress)->VA;
              Identity = DataBaseIdentity{Address, Value.Size,
                                          /*Symbolized=*/true, Owner};
            }
          }
        }
        if (Identity) {
          if (Base && *Base != *Identity)
            return invalidProof();
          Base = Identity;
          Anchors.push_back(K);
          continue;
        }
        if (Value.isConst() || Value.Size != Img->getPointerSize())
          return invalidProof();
        auto Add = [&](const MedVar &Input, bool DirectPhi = false) {
          Users[{addressProvenanceVarKey(Input), DirectPhi && Input.isConst()}]
              .push_back(K);
          Work.emplace_back(Input, DirectPhi);
        };
        if (const auto *Phi = lookupPhi(Value)) {
          bool HaveEdge = false;
          for (const auto &[Pred, Arg] : Phi->Args) {
            const auto Edge = classifyPhiIncomingEdge(*Phi, Pred);
            if (Edge == PhiEdgeFeasibility::Infeasible)
              continue;
            if (Edge != PhiEdgeFeasibility::ProvenFeasible)
              return invalidProof();
            HaveEdge = true;
            Add(Arg, Arg.isConst());
          }
          if (!HaveEdge)
            return invalidProof();
          continue;
        }
        const auto *Def = lookupDef(Value);
        if (!Def)
          return invalidProof();
        if (auto Forwarded = pointerPreservingInput(*Def);
            Forwarded && Forwarded->Size == Value.Size) {
          Add(*Forwarded);
        } else if ((Def->Opcode == NdOp::INT_ADD ||
                    Def->Opcode == NdOp::INT_SUB) &&
                   Def->NumInputs == 2 && Def->Inputs[1].isConst() &&
                   constantIsStableAddressOffset(Def->Inputs[1]) &&
                   Def->Inputs[0].Size == Value.Size) {
          Advances = true;
          Add(Def->Inputs[0]);
        } else if (selectPreservesPointerValues(*Def)) {
          Add(Def->Inputs[1]);
          Add(Def->Inputs[2]);
        } else {
          return invalidProof();
        }
      }
      while (!Anchors.empty()) {
        Key K = Anchors.back();
        Anchors.pop_back();
        if (!Budget--)
          return invalidProof();
        if (Anchored.insert(K).second)
          if (auto It = Users.find(K); It != Users.end())
            Anchors.insert(Anchors.end(), It->second.begin(), It->second.end());
      }
      if (!Base || Anchored.size() != Visited.size() ||
          !belongsToClaimedCodeTableRun(Base->VA))
        return invalidProof();
      const auto *Seg = Img->getSegmentFor(Base->VA);
      // A one-past address may numerically land in the next table, while its
      // rebuilt pointer still belongs to the preceding object. This proof
      // selects a table by the numeric address and cannot own that case.
      if (Base->Symbolized && Img->getSegmentFor(Base->OwnerVA) != Seg)
        return invalidProof();
      if (!Seg)
        return invalidProof();
      return AddressProof{AddressRole::PointerTable, pointerTableRunStart(Seg),
                          Base->Symbolized ? AddressModel::Symbolized
                                           : AddressModel::Raw,
                          Advances ? InvalidVA : Base->VA};
    };
    using AuditSeen = std::set<std::tuple<int, int, int>>;
    std::function<AddressProof(const MedVar &, int, AuditSeen, bool)>
        proveAddressRole = [&](const MedVar &Value, int Depth, AuditSeen Seen,
                               bool DirectPhiConstant) -> AddressProof {
      if (Depth >
          ::neverd::limits::backend::
              kMedLLVMCodePtrResolveMedLLVMEmitterTryResolveCodePtrTablePtrProveAddressRoleDepthLimit)
        return invalidProof();
      if (Value.isConst()) {
        // An exact relocation occurrence may name a real pointer-table slot at
        // VA zero in ET_REL/MH_OBJECT.  Numeric/scalar zero remains the null
        // value; only the occurrence tag grants zero an address owner.
        const Segment *Seg =
            (Value.ConstVal != 0 || isExactAddressProvenance(Value.Provenance))
                ? Img->getSegmentFor(Value.ConstVal)
                : nullptr;
        if (!Seg || Seg->isExecutable() ||
            !belongsToClaimedCodeTableRun(Value.ConstVal))
          return scalarProof();
        // A pointer-table constant is valid provenance in either address
        // model. Operation inputs pass through getVar and may already carry
        // the mirror, while a direct PHI constant bypasses getVar and remains
        // an original numeric VA. Preserve that distinction through the same
        // role proof so the emitter can choose direct use versus raw rebasing.
        AddressModel Model = dataOccurrenceSymbolizes(Value, DirectPhiConstant)
                                 ? AddressModel::Symbolized
                                 : AddressModel::Raw;
        return tableProof(pointerTableRunStart(Seg), Model);
      }
      auto Key =
          std::make_tuple(static_cast<int>(Value.Kind), Value.Id, Value.SSAVer);
      if (!Seen.insert(Key).second)
        return invalidProof();

      if (const PhiNode *Phi = lookupPhi(Value)) {
        if (auto Recurrence = proveTableRecurrence(Value);
            Recurrence.Role == AddressRole::PointerTable)
          return Recurrence;
        std::optional<AddressProof> Merged;
        bool SawInitialization = false;
        for (const auto &[Pred, Arg] : Phi->Args) {
          PhiEdgeFeasibility Edge = classifyPhiIncomingEdge(*Phi, Pred);
          if (Edge == PhiEdgeFeasibility::Infeasible)
            continue;
          if (Edge != PhiEdgeFeasibility::ProvenFeasible)
            return invalidProof();
          if (phiIncomingIsRecurrent(*Phi, Pred, Arg))
            continue;
          SawInitialization = true;
          AddressProof Arm = proveAddressRole(
              Arg, Depth + 1, Seen, /*DirectPhiConstant=*/Arg.isConst());
          if (Arm.Role == AddressRole::Invalid)
            return invalidProof();
          if (!Merged)
            Merged = Arm;
          else if (Merged->Role != Arm.Role ||
                   (Arm.Role == AddressRole::PointerTable &&
                    (Merged->Segment != Arm.Segment ||
                     Merged->Model != Arm.Model)))
            return invalidProof();
        }
        return SawInitialization && Merged ? *Merged : invalidProof();
      }

      const MedOp *Def = lookupDef(Value);
      if (!Def)
        return scalarProof();
      if (auto Forwarded = pointerPreservingInput(*Def))
        return proveAddressRole(*Forwarded, Depth + 1, Seen,
                                /*DirectPhiConstant=*/false);

      auto mergeChosenArms = [&](const MedVar &Left, const MedVar &Right,
                                 bool PreservesPointer) {
        AddressProof L = proveAddressRole(Left, Depth + 1, Seen,
                                          /*DirectPhiConstant=*/false);
        AddressProof R = proveAddressRole(Right, Depth + 1, Seen,
                                          /*DirectPhiConstant=*/false);
        if (L.Role == AddressRole::Invalid || R.Role == AddressRole::Invalid ||
            L.Role != R.Role)
          return invalidProof();
        if (L.Role == AddressRole::PointerTable &&
            (!PreservesPointer || L.Segment != R.Segment || L.Model != R.Model))
          return invalidProof();
        return L;
      };
      if (Def->Opcode == NdOp::SELECT) {
        if (Def->NumInputs < 3)
          return invalidProof();
        return mergeChosenArms(Def->Inputs[1], Def->Inputs[2],
                               selectPreservesPointerValues(*Def));
      }
      if (Def->Opcode == NdOp::INT_OR) {
        MedVar Cond, ArmT, ArmF;
        if (isMaskedSelectOr(*Def, Cond, ArmT, ArmF))
          return mergeChosenArms(ArmT, ArmF, /*PreservesPointer=*/true);
      }
      if ((Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
          Def->NumInputs >= 2) {
        // ARM32 materializes a PIC table base as `literal-load + PC-bias`.
        // Both operands look scalar in isolation, but the complete arithmetic
        // expression is a loader-proven pointer value. Recognize that idiom in
        // the pointer-producing ADD/SUB role before requiring both operands to
        // be stable scalar offsets. Absolute pointer loads are excluded: they
        // already produce symbolized pointers and must not be anchored again.
        bool SawLiteralLoad = false;
        bool SawArithmetic = false;
        auto FoldedLiteralBase = traceTableBaseConst(Value, 0, &SawLiteralLoad,
                                                     nullptr, &SawArithmetic);
        std::set<DataAddressIdentity> LoadedTargets;
        if (FoldedLiteralBase && SawLiteralLoad && SawArithmetic &&
            Def->Output.Size == Img->getPointerSize() &&
            !recoverAbsoluteDataPointerLoadIdentities(Value, LoadedTargets)) {
          const Segment *Seg = Img->getSegmentFor(*FoldedLiteralBase);
          if (Seg && !Seg->isExecutable() &&
              belongsToClaimedCodeTableRun(*FoldedLiteralBase))
            return tableProof(pointerTableRunStart(Seg));
        }

        AddressProof L = proveAddressRole(Def->Inputs[0], Depth + 1, Seen,
                                          /*DirectPhiConstant=*/false);
        AddressProof R = proveAddressRole(Def->Inputs[1], Depth + 1, Seen,
                                          /*DirectPhiConstant=*/false);
        bool LeftTable = L.Role == AddressRole::PointerTable;
        bool RightTable = R.Role == AddressRole::PointerTable;
        auto offsetPreservesAddress = [&](const MedVar &Offset,
                                          const AddressProof &Pointer) {
          if (valueIsStableAddressOffset(Offset))
            return true;
          if (Depth == 0 && Def->Opcode == NdOp::INT_ADD &&
              R.Role == AddressRole::Scalar &&
              boundedMirrorIndex(Offset, Pointer))
            return true;
          // The complete run already owns every selected static arm. Preserve
          // its emitted pointer plus unchanged runtime bits; do not rebase an
          // unbounded raw address or grant callable identity to the LOAD.
          return Pointer.Model == AddressModel::Symbolized &&
                 completePointerMirrorRun(Pointer.Segment) ==
                     std::optional<uint64_t>(Pointer.Segment) &&
                 valueIsOpaqueRuntimeOffset(
                     Offset, pointerRunHasOriginalStorage(Pointer.Segment));
        };
        if (RightTable && (Def->Opcode == NdOp::INT_SUB || LeftTable))
          return invalidProof();
        if (LeftTable) {
          if (!offsetPreservesAddress(Def->Inputs[1], L) ||
              Def->Output.Size == 0 || Def->Inputs[0].Size == 0 ||
              Def->Output.Size < Def->Inputs[0].Size)
            return invalidProof();
          L.ExactBase = InvalidVA;
          return L;
        }
        if (RightTable) {
          if (Def->Opcode != NdOp::INT_ADD ||
              !offsetPreservesAddress(Def->Inputs[0], R) ||
              Def->Output.Size == 0 || Def->Inputs[1].Size == 0 ||
              Def->Output.Size < Def->Inputs[1].Size)
            return invalidProof();
          R.ExactBase = InvalidVA;
          return R;
        }

        // Scalar arithmetic may contain deep PHI/flag-expanded DAGs whose
        // control cycles are not pointer recurrences. Use the shared scalar
        // proof for the non-pointer case instead of demanding that the
        // pointer-role walk classify every implementation detail as acyclic.
        if (!valueIsStableAddressOffset(Def->Inputs[0]) ||
            !valueIsStableAddressOffset(Def->Inputs[1]))
          return invalidProof();

        // Low-VA PIC object code can materialize a fixed data address as the
        // sum of two scalar immediates that individually live in .text (for
        // example, the call/pop PC plus a SECTDIFF displacement). When the
        // complete value lands inside the one relocation-backed mirror run
        // already discovered by ptrTableUniqueSegment, the result is a raw
        // address into that run even though neither operand is pointer-valued.
        if (auto Folded = traceValueVA(Value)) {
          const Segment *Seg = Img->getSegmentFor(*Folded);
          if (Seg && !Seg->isExecutable() &&
              belongsToClaimedCodeTableRun(*Folded)) {
            uint64_t RunStart = Seg->VA;
            uint64_t RunEnd = Seg->VA + Seg->Data.size();
            readOnlyAfterRelocRun(Seg, RunStart, RunEnd);
            if (RunStart == SelSeg && *Folded >= RunStart && *Folded < RunEnd)
              return tableProof(RunStart);
          }
        }

        return scalarProof();
      }

      if (Def->Opcode == NdOp::LOAD) {
        // MinGW reaches another object's data through a read-only pointer
        // slot (`.refptr.__imp__fmode`), as ARM reaches a PIC table base
        // through its literal pool.  Where a relocation names the slot, the
        // load is an absolute data-pointer load whose value is already the
        // symbolized pointer to its targets; otherwise the loaded word is the
        // table address itself, a raw VA.
        // A relocated data pointer may name a writable callback table. The
        // mirror supplies the address in either case. Requiring read-only
        // target bytes would add the mirror base to that address twice.
        std::set<DataAddressIdentity> LoadedTargets;
        if (recoverAbsoluteDataPointerLoadIdentities(Value, LoadedTargets)) {
          std::optional<uint64_t> Run;
          for (const auto &[Target, Owner] : LoadedTargets) {
            const Segment *Seg = Img->getSegmentFor(Target);
            // A pointer one past its owner must not claim the next table.
            if (Owner != InvalidVA &&
                (Img->getSegmentFor(Owner) != Seg ||
                 Img->getSectionFor(Owner) != Img->getSectionFor(Target)))
              return invalidProof();
            if (!Seg || Seg->isExecutable() ||
                !belongsToClaimedCodeTableRun(Target) ||
                (Run && *Run != pointerTableRunStart(Seg))) {
              Run.reset();
              break;
            }
            Run = pointerTableRunStart(Seg);
          }
          if (Run)
            return tableProof(*Run, AddressModel::Symbolized);
        } else {
          bool SawLiteralLoad = false;
          auto LiteralBase = traceTableBaseConst(Value, 0, &SawLiteralLoad);
          if (LiteralBase && SawLiteralLoad &&
              Def->Output.Size == Img->getPointerSize()) {
            const Segment *Seg = Img->getSegmentFor(*LiteralBase);
            if (Seg && !Seg->isExecutable() &&
                belongsToClaimedCodeTableRun(*LiteralBase))
              return tableProof(pointerTableRunStart(Seg));
          }
        }
        std::vector<MedVar> Sources;
        if (!collectFrameReloadSources(*Def, Sources) || Sources.empty())
          return scalarProof();
        // The slot holds one of the values stored to it, as a PHI holds one
        // of its arms.  A stored value that is this reload advanced by a
        // stable offset (`slot = init; ...; slot = slot + 4`, a loop's pointer
        // spilled across the calls in its body) is the recurrence of a PHI
        // arm: the initializers give it their role and alone prove it.
        auto reloadRecurs = [&](MedVar Source) {
          for (int Step = 0;
               Step < ::neverd::limits::backend::
                          kMedLLVMCodePtrResolveReloadRecursStepLimit &&
               !Source.isConst();
               ++Step) {
            if (addressProvenanceVarKey(Source) ==
                addressProvenanceVarKey(Value))
              return true;
            const MedOp *SourceDef = lookupDef(Source);
            if (!SourceDef)
              return false;
            if (auto Forwarded = pointerPreservingInput(*SourceDef);
                Forwarded && Forwarded->Size == Source.Size) {
              Source = *Forwarded;
              continue;
            }
            if ((SourceDef->Opcode != NdOp::INT_ADD &&
                 SourceDef->Opcode != NdOp::INT_SUB) ||
                SourceDef->NumInputs != 2)
              return false;
            const bool OffsetFirst = SourceDef->Opcode == NdOp::INT_ADD &&
                                     SourceDef->Inputs[0].isConst();
            const MedVar &Offset = SourceDef->Inputs[OffsetFirst ? 0 : 1];
            const MedVar &Pointer = SourceDef->Inputs[OffsetFirst ? 1 : 0];
            if (!Offset.isConst() || !constantIsStableAddressOffset(Offset) ||
                Pointer.Size != Source.Size)
              return false;
            Source = Pointer;
          }
          return false;
        };
        std::optional<AddressProof> Merged;
        bool SawInitialization = false;
        for (const MedVar &Source : Sources) {
          if (reloadRecurs(Source))
            continue;
          SawInitialization = true;
          AddressProof SourceProof = proveAddressRole(
              Source, Depth + 1, Seen, /*DirectPhiConstant=*/false);
          if (SourceProof.Role == AddressRole::Invalid)
            return invalidProof();
          if (SourceProof.Role == AddressRole::PointerTable &&
              rebuiltStoredAddress(Def->Inputs[0], Source))
            SourceProof.Model = AddressModel::Symbolized;
          if (!Merged)
            Merged = SourceProof;
          else if (Merged->Role != SourceProof.Role ||
                   (SourceProof.Role == AddressRole::PointerTable &&
                    (Merged->Segment != SourceProof.Segment ||
                     Merged->Model != SourceProof.Model)))
            return invalidProof();
        }
        if (!SawInitialization)
          return invalidProof();
        return Merged ? *Merged : scalarProof();
      }

      // Every remaining opcode is scalar/destructive for address provenance.
      // Audit all inputs so a table used only as a mask, multiplier, condition,
      // shift operand, or boolean source poisons the proof instead of granting
      // it to the result.
      for (uint8_t I = 0; I < Def->NumInputs; ++I) {
        AddressProof Input = proveAddressRole(Def->Inputs[I], Depth + 1, Seen,
                                              /*DirectPhiConstant=*/false);
        if (Input.Role != AddressRole::Scalar)
          return invalidProof();
      }
      return scalarProof();
    };

    AddressProof Proven =
        proveAddressRole(AddrVar, 0, {}, /*DirectPhiConstant=*/false);
    if (Proven.Role != AddressRole::PointerTable || Proven.Segment != SelSeg) {
      // A pointer consumer can select an external/runtime address instead of
      // this mirror. The read-only selection owner can rebuild each exact
      // static arm separately; a uniform run-relative anchor cannot do that.
      // Keep malformed blends and arbitrary arithmetic on this proof's
      // fail-closed path.
      const MedOp *Selection = lookupDef(AddrVar);
      MedVar Condition, True, False;
      if (Selection && (selectPreservesPointerValues(*Selection) ||
                        isMaskedSelectOr(*Selection, Condition, True, False))) {
        if (llvm::Value *Pointer =
                tryResolveSelectMergeTable(AddrVar, 0, true, Builder))
          return Pointer;
      }
      // A pointer the code chooses between a runtime value and a static
      // object of a mirrored segment (`p = i < n ? &buf[i] : &empty`) is
      // no table address.  Each mirrored static arm is already the mirror's
      // own pointer (the Symbolized model), another proved address keeps
      // its own route, and a runtime arm, one memory holds, a call returns
      // or the code computes from those, is the program's own value.  The
      // address stands as the code formed it when no arm carries an image
      // address the emitter would not rebuild.
      bool SawMirroredStatic = false;
      bool SawRuntime = false;
      unsigned MergeBudget =
          ::neverd::limits::backend::kMedLLVMCodePtrResolveMergeBudget;
      enum class MergeRole { Pointer, RuntimePointer, Scalar };
      std::set<std::tuple<int, int, int, MergeRole>> MergeSeen;
      enum class MergeOccurrence { Input, PhiConstant, OperationConstant };
      std::function<bool(const MedVar &, MergeOccurrence, MergeRole)>
          isRuntimeOrMirrored = [&](const MedVar &V, MergeOccurrence Occurrence,
                                    MergeRole Role) -> bool {
        if (!MergeBudget--)
          return false;
        if (V.isConst()) {
          // Numeric strides and null pointer arms keep their bits even in an
          // image mapped at zero. An exact address occurrence at VA zero is
          // still an address, not null; the shared scalar proof distinguishes
          // them without relying on the segment range.
          if ((Role == MergeRole::Scalar || V.ConstVal == 0) &&
              constantIsStableAddressOffset(V))
            return true;
          // A table base buried in arithmetic (a narrowing slice, a masked
          // coincidence) is not the mirror's pointer; only a constant the
          // code chose directly as an arm is. A stored or forwarded constant
          // passes through getVar at its operation; a direct PHI constant has
          // its own occurrence policy. Keep those address models distinct.
          if (Role == MergeRole::Pointer &&
              Occurrence != MergeOccurrence::Input) {
            const AddressProof Static = proveAddressRole(
                V, 1, {}, Occurrence == MergeOccurrence::PhiConstant);
            if (Static.Role == AddressRole::PointerTable) {
              if (Static.Model != AddressModel::Symbolized)
                return false;
              SawMirroredStatic = true;
              return true;
            }
            // A constant the loader proved an address keeps its own route,
            // which rebuilds it or refuses.
            if (isExactAddressProvenance(V.Provenance))
              return true;
          }
          // An unproved constant is a number, unless it lands in the image
          // as an original address would.
          return !isExactAddressProvenance(V.Provenance) &&
                 !Img->getSegmentFor(V.ConstVal);
        }
        if (!MergeSeen
                 .insert(std::make_tuple(static_cast<int>(V.Kind), V.Id,
                                         V.SSAVer, Role))
                 .second)
          return true;
        if (const PhiNode *Phi = lookupPhi(V)) {
          for (const auto &[Pred, Arg] : Phi->Args)
            if (!isRuntimeOrMirrored(Arg,
                                     Arg.isConst()
                                         ? MergeOccurrence::PhiConstant
                                         : MergeOccurrence::Input,
                                     Role))
              return false;
          return true;
        }
        const MedOp *Def = lookupDef(V);
        if (Def && Def->Opcode == NdOp::LOAD) {
          std::vector<MedVar> Sources;
          if (collectFrameReloadSources(*Def, Sources)) {
            if (Sources.empty() || V.Size != Img->getPointerSize())
              return false;
            // A complete private-slot reload selects precisely these stored
            // values. Treating it as an opaque runtime leaf loses the static
            // arm that the address-role proof above already discovered.
            for (const MedVar &Source : Sources)
              if (!isRuntimeOrMirrored(Source,
                                       Source.isConst()
                                           ? MergeOccurrence::OperationConstant
                                           : MergeOccurrence::Input,
                                       Role))
                return false;
            return true;
          }
        }
        // SSA declares an incoming architectural register with an exact
        // self-copy. It supplies a runtime value just as an explicit parameter
        // does; following the edge would merely revisit the same node without
        // recording the runtime arm of this pointer merge.
        const bool EntrySeed = Def && V.Kind == MedVar::Reg && V.SSAVer == 0 &&
                               Def->Opcode == NdOp::COPY &&
                               Def->NumInputs == 1 &&
                               addressProvenanceVarKey(Def->Output) ==
                                   addressProvenanceVarKey(V) &&
                               addressProvenanceVarKey(Def->Inputs[0]) ==
                                   addressProvenanceVarKey(V);
        if (!Def || EntrySeed || Def->Opcode == NdOp::LOAD ||
            Def->Opcode == NdOp::CALL || Def->Opcode == NdOp::INDIR_CALL) {
          // A register with no definition in this function (a live-in or an
          // argument), a loaded word and a call result are the program's own
          // runtime values.
          // A runtime index or selection predicate is not a runtime pointer
          // arm. It cannot turn an otherwise static recurrence into a mixed
          // address model and bypass that recurrence's own proof.
          SawRuntime |= Role != MergeRole::Scalar;
          return true;
        }
        if (auto Forwarded = pointerPreservingInput(*Def))
          return isRuntimeOrMirrored(*Forwarded,
                                     Forwarded->isConst()
                                         ? MergeOccurrence::OperationConstant
                                         : MergeOccurrence::Input,
                                     Role);
        // A forwarding COPY does not license a later mask, narrowing, or
        // combination of two addresses. Only pointer-valued operands of a
        // preserving operation may carry a mirrored static through this walk.
        // Include that context in MergeSeen: a shared value can also appear
        // as a destructive operand, which must be audited independently.
        MedVar Predicate, TrueArm, FalseArm;
        if (Role != MergeRole::Scalar &&
            (selectPreservesPointerValues(*Def) ||
             isMaskedSelectOr(*Def, Predicate, TrueArm, FalseArm))) {
          if (Def->Opcode == NdOp::SELECT) {
            Predicate = Def->Inputs[0];
            TrueArm = Def->Inputs[1];
            FalseArm = Def->Inputs[2];
          }
          // Comparisons can inspect relocated pointers while still producing
          // a scalar predicate. Reuse the scalar-result proof; its operands
          // are not selected pointer arms and supply neither merge anchor.
          return valueIsStableAddressOffset(Predicate) &&
                 isRuntimeOrMirrored(
                     TrueArm, MergeOccurrence::OperationConstant, Role) &&
                 isRuntimeOrMirrored(FalseArm,
                                     MergeOccurrence::OperationConstant, Role);
        }
        auto scalarOffset = [&](const MedVar &Offset) {
          return valueIsStableAddressOffset(Offset) ||
                 valueIsOpaqueRuntimeOffset(
                     Offset, pointerRunHasOriginalStorage(SelSeg));
        };
        const bool PointerArithmetic =
            Role != MergeRole::Scalar && Def->NumInputs == 2 &&
            Def->Output.Size >= Img->getPointerSize() &&
            (Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB);
        const bool LeftPointer = PointerArithmetic &&
                                 Def->Inputs[0].Size >= Img->getPointerSize() &&
                                 scalarOffset(Def->Inputs[1]);
        const bool RightPointer =
            PointerArithmetic && Def->Opcode == NdOp::INT_ADD &&
            Def->Inputs[1].Size >= Img->getPointerSize() &&
            scalarOffset(Def->Inputs[0]);
        for (uint8_t I = 0; I < Def->NumInputs; ++I) {
          // Destructive arithmetic on an entirely runtime pointer (for
          // example, aligning the incoming SP) keeps its actual bits. It
          // remains a runtime pointer arm, but cannot carry a static mirror.
          MergeRole InputRole = Role == MergeRole::Scalar
                                    ? MergeRole::Scalar
                                    : MergeRole::RuntimePointer;
          if (LeftPointer || RightPointer)
            InputRole = (I == 0 ? LeftPointer : RightPointer)
                            ? Role
                            : MergeRole::Scalar;
          if (!isRuntimeOrMirrored(Def->Inputs[I],
                                   MergeOccurrence::OperationConstant,
                                   InputRole))
            return false;
        }
        return true;
      };
      // Only a genuine mix applies: every arm a static image needs no mirror
      // (every arm the existing proof already decides), and the existing proof
      // refuses a recurrence whose arms rematerialize different tables.
      if (isRuntimeOrMirrored(AddrVar, MergeOccurrence::Input,
                              MergeRole::Pointer) &&
          SawMirroredStatic && SawRuntime)
        if (llvm::Value *A = getVar(AddrVar, Builder))
          return A->getType()->isPointerTy()
                     ? A
                     : Builder.CreateIntToPtr(
                           A, llvm::PointerType::getUnqual(*Ctx),
                           "cptsel.merge");
      if (!FatalDataPointerResolution) {
        detail::failure_snapshot::capture(
            Img, CurMedFunc, "ambiguous-pointer-table-merge", AddrVar,
            FatalCodePointerResolution, nullptr, {{"selected_run", SelSeg}});
        syncError() << "med_llvm_emitter: ambiguous pointer-table address "
                    << AddrVar.display() << " in " << CurMedFunc->Name
                    << "; refusing stale-address fallback\n";
      }
      FatalDataPointerResolution = true;
      return nullptr;
    }

    uint64_t OutSeg = 0;
    if (auto *G = buildCodePtrSegmentGlobal(SelSeg, OutSeg)) {
      if (llvm::Value *A = getVar(AddrVar, Builder)) {
        if (Proven.Model == AddressModel::Symbolized) {
          if (A->getType()->isPointerTy())
            return A;
          return Builder.CreateIntToPtr(A, llvm::PointerType::getUnqual(*Ctx),
                                        "cptsel.direct");
        }
        unsigned AddrBits = AddrVar.Size > 0 ? AddrVar.Size * 8 : 64;
        auto *IdxTy = llvm::IntegerType::get(*Ctx, AddrBits);
        if (A->getType()->isPointerTy())
          A = Builder.CreatePtrToInt(A, IdxTy);
        else if (A->getType() != IdxTy)
          A = Builder.CreateZExtOrTrunc(A, IdxTy);
        llvm::Value *Off =
            Builder.CreateSub(A, llvm::ConstantInt::get(IdxTy, OutSeg));
        return Builder.CreateGEP(llvm::Type::getInt8Ty(*Ctx), G, Off, "cptsel");
      }
    }
  }
  return nullptr;
}

llvm::Value *
MedLLVMEmitter::tryResolveCodeRefValue(const MedVar &V,
                                       llvm::IRBuilder<> &Builder) {
  if (!Img || !CurMedFunc || V.isConst())
    return nullptr;
  std::set<DataAddressIdentity> DataIdentities;
  if (recoverAbsoluteDataPointerLoadIdentities(V, DataIdentities))
    return nullptr;
  bool SawLoad = false;
  auto VA = traceTableBaseConst(V, 0, &SawLoad);
  // Only a literal-pool-derived value (a genuine PC-relative address-of) is a
  // function pointer; a plain computed value must not be reinterpreted.
  if (!VA || !SawLoad)
    return nullptr;
  llvm::Constant *Target = resolveLiftedCodeAddress(*VA);
  if (!Target)
    return nullptr;
  unsigned PtrSz = Img->getPointerSize() ? Img->getPointerSize() : 8;
  return Builder.CreatePtrToInt(
      Target, sizeToType(V.Size > 0 ? V.Size : static_cast<uint16_t>(PtrSz)),
      "fnptr");
}

bool MedLLVMEmitter::operationUsesRelocatableCodeIdentity(NdOp Opcode) const {
  switch (Opcode) {
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NOT:
  case NdOp::INT_NEG2:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
  case NdOp::POPCOUNT:
  case NdOp::LZCOUNT:
    return true;
  default:
    return false;
  }
}

bool MedLLVMEmitter::currentJumpTableOwnsStorageAddress(va_t Addr) const {
  for (const JumpTableStorageRange &Range : ModuleJumpTableStorageRanges)
    if (Range.ownsStorageAddress(Addr))
      return true;
  return false;
}

bool MedLLVMEmitter::currentJumpTableSuppressesRelocationSlot(va_t Addr) const {
  return ModuleSuppressibleJumpTableRelocationSlots.count(Addr) != 0;
}

bool MedLLVMEmitter::codeIdentityOccurrenceMayRelocate(
    const MedVar &V, bool IncludeLayoutCodeOwners) const {
  if (!Img || !CurMedFunc || !Mod)
    return false;

  if (CodeIdentityOccurrenceCacheFor != CurMedFunc) {
    CodeIdentityOccurrenceCacheFor = CurMedFunc;
    CodeIdentityOccurrenceCache.clear();
  }

  const AddressProvenanceVarKey RootKey = addressProvenanceVarKey(V);
  const auto RootCacheKey = std::make_pair(RootKey, IncludeLayoutCodeOwners);
  if (auto It = CodeIdentityOccurrenceCache.find(RootCacheKey);
      It != CodeIdentityOccurrenceCache.end())
    return It->second;

  // Build the uncached dependency subgraph iteratively, then solve the
  // reachability property from genuine identity leaves back to their users.
  // Publishing only after the whole graph is known makes false results safe
  // for SCCs: a recurrent edge is neither negative evidence nor a reason to
  // revisit the same exponentially branching graph.
  std::set<AddressProvenanceVarKey> Discovered{RootKey};
  std::map<AddressProvenanceVarKey, std::vector<AddressProvenanceVarKey>>
      ReverseEdges;
  std::set<AddressProvenanceVarKey> ContainsIdentity;
  std::vector<AddressProvenanceVarKey> IdentityWorklist;
  std::vector<MedVar> Worklist{V};

  auto MarkIdentity = [&](const AddressProvenanceVarKey &Key) {
    if (ContainsIdentity.insert(Key).second)
      IdentityWorklist.push_back(Key);
  };
  auto AddDependency = [&](const AddressProvenanceVarKey &UserKey,
                           const MedVar &Dependency) {
    const AddressProvenanceVarKey DependencyKey =
        addressProvenanceVarKey(Dependency);
    ReverseEdges[DependencyKey].push_back(UserKey);
    if (auto It = CodeIdentityOccurrenceCache.find(
            std::make_pair(DependencyKey, IncludeLayoutCodeOwners));
        It != CodeIdentityOccurrenceCache.end()) {
      if (It->second)
        MarkIdentity(DependencyKey);
      return;
    }
    if (Discovered.insert(DependencyKey).second)
      Worklist.push_back(Dependency);
  };

  while (!Worklist.empty()) {
    MedVar Current = Worklist.back();
    Worklist.pop_back();
    const AddressProvenanceVarKey Key = addressProvenanceVarKey(Current);

    if (Current.isConst()) {
      const va_t Normalized =
          normalizeCodeAddress(Current.ConstVal, Img->Arch, Img->Mode);
      if (Current.Provenance == ConstantAddressProvenance::Address &&
          currentJumpTableOwnsStorageAddress(Normalized))
        continue;
      // Match the precise proof's null boundary.  In low-VA relocatable
      // objects, address-level CodeRefTargets may legitimately contain zero,
      // but an untagged zero occurrence is still a scalar/null value.  Using
      // the address map alone here would seed every arithmetic zero in the
      // function and send otherwise scalar SCCs into the rich code proof.
      if (Current.ConstVal == 0 &&
          !isExactAddressProvenance(Current.Provenance))
        continue;
      const bool HasStrongCodeProvenance =
          isCodeAddressProvenance(Current.Provenance) ||
          (Current.Provenance == ConstantAddressProvenance::Unknown &&
           Img->CodeRefTargets.count(Normalized) != 0);
      const bool HasAuthenticatedFunctionEntry =
          hasAuthenticatedFunctionEntryVA(Normalized);
      const bool HasLiftedFunctionIdentity =
          resolveLiftedFunctionEntry(Normalized) != nullptr;
      const bool HasLayoutCodeOwner =
          IncludeLayoutCodeOwners &&
          Current.Provenance == ConstantAddressProvenance::Address &&
          Img->hasExecutableCodeOwnerAt(Normalized);
      bool HasLiftedBlockIdentity = false;
      // A generic Address occurrence can name an exact emitted block on
      // targets without an architecturally readable PC GPR. AArch32 PC seeds
      // remain numeric in the narrow arithmetic role. X86 base-less indexed
      // displacements are tagged Scalar by the lifter, so numeric equality
      // with a lifted block cannot authorize them here.
      const bool AllowExactLiftedBlock =
          IncludeLayoutCodeOwners || TargetArch == Arch::X86 ||
          TargetArch == Arch::X64 || TargetArch == Arch::AArch64;
      if (AllowExactLiftedBlock)
        if (auto It = LiftedCodeBlocks.find(Normalized);
            It != LiftedCodeBlocks.end())
          HasLiftedBlockIdentity = It->second && It->second->getParent();
      if (!HasLiftedFunctionIdentity && !HasLiftedBlockIdentity &&
          !HasLayoutCodeOwner && !HasStrongCodeProvenance &&
          !HasAuthenticatedFunctionEntry)
        continue;
      const unsigned PointerSize = Img->getPointerSize();
      if (Current.Size != 0 && PointerSize != 0 && Current.Size < PointerSize)
        continue;
      if (HasStrongCodeProvenance ||
          (Current.Provenance == ConstantAddressProvenance::Address &&
           (HasAuthenticatedFunctionEntry || HasLiftedFunctionIdentity ||
            HasLiftedBlockIdentity || HasLayoutCodeOwner)) ||
          (Current.Provenance == ConstantAddressProvenance::Unknown &&
           constantOccurrenceMayRelocate(Current))) {
        MarkIdentity(Key);
      }
      continue;
    }

    if (const PhiNode *Phi = lookupPhi(Current)) {
      for (const auto &[Pred, Arg] : Phi->Args) {
        (void)Pred;
        AddDependency(Key, Arg);
      }
      continue;
    }

    const MedOp *Def = lookupDef(Current);
    if (!Def)
      continue;
    if (std::optional<MedVar> Forwarded = pointerPreservingInput(*Def)) {
      AddDependency(Key, *Forwarded);
      continue;
    }
    if (Def->Opcode == NdOp::SELECT && Def->NumInputs >= 3) {
      AddDependency(Key, Def->Inputs[1]);
      AddDependency(Key, Def->Inputs[2]);
      continue;
    }
    if (Def->Opcode == NdOp::LOAD) {
      std::vector<MedVar> Sources;
      if (collectFrameReloadSources(*Def, Sources))
        for (const MedVar &Source : Sources)
          AddDependency(Key, Source);
      continue;
    }

    switch (Def->Opcode) {
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG:
      continue;
    case NdOp::INTRINSIC:
      if (atomicIntrinsicAddressInput(*Def) ||
          aarch64PAuthMedShapeIsValid(*Def))
        continue;
      break;
    default:
      break;
    }
    for (uint8_t I = 0; I < Def->NumInputs; ++I) {
      if (isRepStoreFill(*Def, I, TargetArch))
        continue;
      // Layout membership is final-sink evidence for an identity-preserving
      // value, not proof that every numeric operand of an arithmetic result
      // is a code address.  This distinction matters for low-VA ET_REL: an
      // index-only x86 LEA may contain a scalar displacement whose number also
      // lands inside .text.  Arithmetic emitters audit their operands through
      // the narrow role, so descend to that role at the operation boundary.
      if (IncludeLayoutCodeOwners) {
        if (codeIdentityOccurrenceMayRelocate(
                Def->Inputs[I], /*IncludeLayoutCodeOwners=*/false))
          MarkIdentity(Key);
      } else {
        AddDependency(Key, Def->Inputs[I]);
      }
    }
  }

  while (!IdentityWorklist.empty()) {
    AddressProvenanceVarKey Key = IdentityWorklist.back();
    IdentityWorklist.pop_back();
    auto It = ReverseEdges.find(Key);
    if (It == ReverseEdges.end())
      continue;
    for (const AddressProvenanceVarKey &UserKey : It->second)
      MarkIdentity(UserKey);
  }

  for (const AddressProvenanceVarKey &Key : Discovered)
    CodeIdentityOccurrenceCache.insert_or_assign(
        std::make_pair(Key, IncludeLayoutCodeOwners),
        ContainsIdentity.count(Key) != 0);
  return ContainsIdentity.count(RootKey) != 0;
}

llvm::Value *
MedLLVMEmitter::tryResolveCodeIdentityOperand(const MedVar &V,
                                              llvm::IRBuilder<> &Builder) {
  if (usesOriginalImageStorage())
    return getVar(V, Builder);
  if (!codeIdentityOccurrenceMayRelocate(V))
    return nullptr;
  return tryResolveCodeAddressValue(V, /*RequireCodeRole=*/false, Builder);
}

MedVar MedLLVMEmitter::phiEdgeIdentity(MedVar V, uint16_t OutputSize) {
  // An x64 LEA supplies a complete address without classifying it as
  // code or data. A source selection can include one callback but leave
  // another out. Each predecessor must supply its own relocated entry.
  if (!V.isConst() || V.Provenance != ConstantAddressProvenance::Address ||
      TargetArch != Arch::X64 || !PreserveUnknownSourceValues || !Img ||
      V.Size != Img->getPointerSize() || OutputSize != V.Size ||
      usesOriginalImageStorage() || EmittedFuncNames.count(V.ConstVal) ||
      ConflictingLiftedCodeBlocks.count(V.ConstVal) ||
      LiftedCodeBlocks.count(V.ConstVal) || !Img->isCodeAddress(V.ConstVal) ||
      currentJumpTableOwnsStorageAddress(V.ConstVal) ||
      isSlotTableInCode(V.ConstVal) ||
      !Img->hasAuthenticatedFunctionEntryAt(V.ConstVal))
    return V;
  // A declaration for an omitted image entry has no translated body.
  // A selected function with the same spelling already has its own VA.
  if (auto *Entry = resolveImageFunctionEntry(V.ConstVal);
      Entry && Entry->isDeclaration() &&
      !Entry->getMetadata(rewrite_source::FunctionAttachment))
    V.Provenance = ConstantAddressProvenance::CodeAddress;
  return V;
}

llvm::Value *MedLLVMEmitter::tryResolveCodeAddressValue(
    const MedVar &V, bool RequireCodeRole, llvm::IRBuilder<> &Builder) {
  if (!Img || !CurMedFunc)
    return nullptr;

  const unsigned PointerSize = Img->getPointerSize();
  if (occurrenceHasAddressFragmentTaint(V)) {
    rejectEscapingAddressFragment(V, "an observable code-address value");
    return nullptr;
  }
  // An address exported by assembly has a link identity even if the ELF
  // deliberately omits STT_FUNC. Do not drop its occurrence-local owner
  // when the generic address proof resolves a number against image storage.
  // This is not evidence for calling into a label.
  if (!RequireCodeRole && V.isConst() &&
      isCodeAddressProvenance(V.Provenance) &&
      linkedAssemblyLabel(Img, V.ConstVal, V.AddressOwnerVA))
    return getVar(V, Builder);
  // Live image code values already use runtime addresses. They can select
  // among several actual entry points without proving that all paths name
  // one rebuilt function or block; retain that value and its normal uses.
  if (usesOriginalImageStorage() && !V.isConst())
    return getVar(V, Builder);
  // A join of the continuations a Microsoft catch funclet returns is a
  // number its parent's switch compares (emitSourceMsvcCxx), as they are.
  if (!V.isConst() && isSourceMsvcContinuationValue(V))
    return getVar(V, Builder);
  // Most observable integer values are pure runtime scalars. Avoid running the
  // richer identity/convergence proof unless the complete structural graph
  // contains either an explicit code occurrence or, at a final sink, an exact
  // generic Address owned by executable layout. Arithmetic operands use the
  // narrower default role so an architectural ARM PC seed remains numeric.
  // A forced callable target always runs the precise proof: explicit scalar,
  // data, or null targets must fail closed rather than take the raw fallback.
  if (!RequireCodeRole &&
      !codeIdentityOccurrenceMayRelocate(V,
                                         /*IncludeLayoutCodeOwners=*/true))
    return nullptr;

  struct CodeProof {
    std::optional<va_t> CommonTarget;
    llvm::Function *CommonInteriorOwner = nullptr;
    bool SawCode = false;
    bool SawNonCode = false;
    bool SawNull = false;
    bool SawUnresolved = false;
    bool SawConflict = false;
    bool SawInteriorIdentity = false;
    bool SawNonInteriorIdentity = false;
    bool SawOwnerConflict = false;
    bool SawUnmaterializableCodeIdentity = false;
    bool SawExplicit = false;
    bool SawCodeDependency = false;
    bool SawFunctionIdentity = false;
    bool SawLiftedCodeIdentity = false;
    bool SawStrongCodeProvenance = false;
    bool SawUnsafeCodeDependency = false;
    // A dynamic target need not have one identity, but every value arm must
    // still denote an emitted function entry without pointer arithmetic.
    bool AllFunctionEntries = false;
    bool SawRuntimeValue = false;
    bool AllCallableLeaves = false;
  };
  auto mergeProof = [](CodeProof A, const CodeProof &B) {
    A.SawCode |= B.SawCode;
    A.SawNonCode |= B.SawNonCode;
    A.SawNull |= B.SawNull;
    A.SawUnresolved |= B.SawUnresolved;
    A.SawConflict |= B.SawConflict;
    A.SawInteriorIdentity |= B.SawInteriorIdentity;
    A.SawNonInteriorIdentity |= B.SawNonInteriorIdentity;
    A.SawOwnerConflict |= B.SawOwnerConflict;
    A.SawUnmaterializableCodeIdentity |= B.SawUnmaterializableCodeIdentity;
    A.SawExplicit |= B.SawExplicit;
    A.SawCodeDependency |= B.SawCodeDependency;
    A.SawFunctionIdentity |= B.SawFunctionIdentity;
    A.SawLiftedCodeIdentity |= B.SawLiftedCodeIdentity;
    A.SawStrongCodeProvenance |= B.SawStrongCodeProvenance;
    A.SawUnsafeCodeDependency |= B.SawUnsafeCodeDependency;
    A.AllFunctionEntries &= B.AllFunctionEntries;
    A.SawRuntimeValue |= B.SawRuntimeValue;
    A.AllCallableLeaves &= B.AllCallableLeaves;
    if (A.CommonTarget && B.CommonTarget && *A.CommonTarget != *B.CommonTarget)
      A.SawConflict = true;
    else if (!A.CommonTarget)
      A.CommonTarget = B.CommonTarget;
    if (A.CommonInteriorOwner && B.CommonInteriorOwner &&
        A.CommonInteriorOwner != B.CommonInteriorOwner)
      A.SawOwnerConflict = true;
    else if (!A.CommonInteriorOwner)
      A.CommonInteriorOwner = B.CommonInteriorOwner;
    return A;
  };

  // A loop-carried value that only forwards the PHI output, through copies and
  // the joins on its way round, still denotes one exact identity and may
  // collapse to its initializer.  Address arithmetic such as
  // `p = PHI(&f, p + 4)` is a different invariant: it is a dynamic,
  // relocation-aware relation and must retain the current SSA value.
  auto isPureIdentityRecurrence = [&](const PhiNode &Root,
                                      const MedVar &Start) {
    const AddressProvenanceVarKey RootKey =
        addressProvenanceVarKey(Root.Output);
    std::set<AddressProvenanceVarKey> Seen;
    std::vector<MedVar> Work{Start};
    while (!Work.empty()) {
      const MedVar Current = Work.back();
      Work.pop_back();
      if (Current.isConst())
        return false;
      const AddressProvenanceVarKey Key = addressProvenanceVarKey(Current);
      if (Key == RootKey || !Seen.insert(Key).second)
        continue;
      if (const PhiNode *Join = lookupPhi(Current)) {
        if (Join->ExceptionalEntry)
          return false;
        for (const auto &[Pred, Arg] : Join->Args) {
          if (classifyPhiIncomingEdge(*Join, Pred) ==
              PhiEdgeFeasibility::Infeasible)
            continue;
          if (Arg.Size != Current.Size)
            return false;
          Work.push_back(Arg);
        }
        continue;
      }
      const MedOp *Def = lookupDef(Current);
      const std::optional<MedVar> Forwarded =
          Def ? pointerPreservingInput(*Def) : std::nullopt;
      // An entry register's own copy forwards nothing.
      if (!Forwarded || Forwarded->Size != Current.Size ||
          addressProvenanceVarKey(*Forwarded) == Key)
        return false;
      Work.push_back(*Forwarded);
    }
    return true;
  };

  auto finishValueMerge = [](CodeProof Result) {
    // Every exact arm is materialized by SELECT/PHI emission and every
    // dependency arm was produced by an operation that materializes its code
    // leaves.  The merged value is therefore relocation-aware but no longer a
    // single identity that may be replaced with its initializer.
    // Function-entry alternatives retain their runtime selection. Interior
    // labels may merge only within one LLVM function, and are never callable.
    const bool SameOwnerInteriorAlternatives =
        Result.SawConflict && Result.SawInteriorIdentity &&
        !Result.SawNonInteriorIdentity && Result.CommonInteriorOwner &&
        !Result.SawOwnerConflict;
    const bool ConflictIsMaterializable = !Result.SawConflict ||
                                          SameOwnerInteriorAlternatives ||
                                          Result.AllFunctionEntries;
    if (Result.SawCode &&
        (Result.SawCodeDependency || Result.SawNull ||
         SameOwnerInteriorAlternatives ||
         (Result.SawConflict && Result.AllFunctionEntries) ||
         (Result.SawRuntimeValue && !Result.SawUnresolved)) &&
        !Result.SawNonCode && ConflictIsMaterializable &&
        !Result.SawOwnerConflict && !Result.SawUnmaterializableCodeIdentity &&
        !Result.SawUnsafeCodeDependency) {
      Result.SawCodeDependency = true;
      Result.SawCode = false;
      Result.SawUnresolved = false;
      Result.SawConflict = false;
      Result.CommonTarget.reset();
    }
    return Result;
  };

  using CodeProofKey = std::pair<AddressProvenanceVarKey, bool>;

  auto isRuntimeCallClobber = [&](const MedVar &Current) {
    if (Current.Kind != MedVar::Reg || Current.TheArch != TargetArch ||
        Current.Id < 0 || Current.SSAVer <= 0 || Current.Size != PointerSize)
      return false;
    const MedCallClobber *Record = lookupCallClobber(Current, true);
    // getVar reads the declared clobber's storage. A different-width view,
    // a partial preservation, or competing definitions cannot establish
    // that every bit of this occurrence is an independent runtime value.
    if (!Record || Record->CallSiteId == 0 ||
        Record->PreservedPrefixSize != 0 ||
        addressProvenanceVarKey(Record->Value) !=
            addressProvenanceVarKey(Current))
      return false;
    const MedOp *Owner = lookupUniqueCallOperation(Record->CallSiteId);
    const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
    return Owner &&
           (Owner->Opcode == NdOp::CALL || Owner->Opcode == NdOp::INDIR_CALL) &&
           !Owner->DoesNotReturn &&
           callClobbersRegister(*Owner, Current.RegOff, Current.Size, TRI,
                                TargetFormat) &&
           goCallKeptBytes(*Owner, TRI, Current.RegOff, Current.Size)
                   .value_or(TRI.callPreservedPrefixSize(
                       Current.RegOff, Current.Size, TargetFormat)) == 0;
  };

  auto classifyCodeConstant = [&](const MedVar &Current,
                                  bool IncludeLayoutCodeOwners) -> CodeProof {
    if (Current.Provenance == ConstantAddressProvenance::AddressFragment)
      return {.SawUnresolved = true, .SawExplicit = true};
    if (Current.ConstVal == 0 && !isExactAddressProvenance(Current.Provenance))
      return {.SawNull = true,
              .SawExplicit = true,
              .AllCallableLeaves = Current.Size == PointerSize};
    if (Current.Provenance == ConstantAddressProvenance::Scalar ||
        Current.Provenance == ConstantAddressProvenance::DataAddress)
      return {.SawNonCode = true, .SawExplicit = true};
    const va_t Normalized =
        normalizeCodeAddress(Current.ConstVal, Img->Arch, Img->Mode);
    if ((Img->Arch == Arch::ARM &&
         isCodeAddressProvenance(Current.Provenance) &&
         !armCodeConstant(*Img, Current.ConstVal)) ||
        !mips::serializedCodeTarget(*Img, Current.ConstVal))
      return {.SawUnresolved = true, .SawExplicit = true};
    if (Current.Provenance == ConstantAddressProvenance::Address &&
        currentJumpTableOwnsStorageAddress(Normalized))
      return {.SawNonCode = true, .SawExplicit = true};
    const bool HasLoaderCodeProvenance =
        Current.Provenance == ConstantAddressProvenance::Unknown &&
        Img->CodeRefTargets.count(Normalized) != 0;
    if (Current.Provenance == ConstantAddressProvenance::Unknown &&
        !HasLoaderCodeProvenance)
      return {.SawUnresolved = true};
    llvm::Function *LiftedFunction =
        ConflictingLiftedCodeBlocks.count(Normalized)
            ? nullptr
            : resolveLiftedFunctionEntry(Normalized);
    // A numeric expression may use an authenticated image function that the
    // current request did not select. Materialize the same declaration used
    // for a whole address before classifying its arithmetic dependencies.
    if (!LiftedFunction && !ConflictingLiftedCodeBlocks.count(Normalized) &&
        Current.Provenance == ConstantAddressProvenance::CodeAddress)
      LiftedFunction = resolveImageFunctionEntry(Normalized);
    const bool HasFunctionIdentity = LiftedFunction != nullptr;
    const bool HasAuthenticatedFunctionEntry =
        hasAuthenticatedFunctionEntryVA(Normalized);
    llvm::Constant *LiftedCodeIdentity = LiftedFunction;
    const bool AllowExactLiftedBlock =
        IncludeLayoutCodeOwners || TargetArch == Arch::X86 ||
        TargetArch == Arch::X64 || TargetArch == Arch::AArch64;
    if (AllowExactLiftedBlock && !LiftedCodeIdentity)
      LiftedCodeIdentity = resolveLiftedCodeAddress(Normalized);
    const bool HasLiftedCodeIdentity = LiftedCodeIdentity != nullptr;
    llvm::Function *InteriorOwner = nullptr;
    if (auto *BlockAddress =
            llvm::dyn_cast_or_null<llvm::BlockAddress>(LiftedCodeIdentity))
      InteriorOwner = BlockAddress->getFunction();
    // A returned Darwin text address can be a byte offset from its owning
    // function. PHI/SELECT emission materializes each arm separately. Keep
    // that selection for storage uses under the same ownership rule as labels.
    if (!RequireCodeRole && !InteriorOwner && Img->isArm64e())
      if (const auto *Offset =
              llvm::dyn_cast_or_null<llvm::ConstantExpr>(LiftedCodeIdentity);
          Offset && Offset->getOpcode() == llvm::Instruction::GetElementPtr)
        InteriorOwner = llvm::dyn_cast<llvm::Function>(Offset->getOperand(0));
    // Data the debug information places among the code is no code, though
    // its section is.
    const bool HasLayoutCodeOwner =
        IncludeLayoutCodeOwners &&
        Current.Provenance == ConstantAddressProvenance::Address &&
        Img->hasExecutableCodeOwnerAt(Normalized) &&
        !Img->DataInCode.count(Normalized);
    const bool IsCode =
        Current.Provenance == ConstantAddressProvenance::CodeAddress ||
        HasLoaderCodeProvenance ||
        (Current.Provenance == ConstantAddressProvenance::Address &&
         (HasLayoutCodeOwner || HasAuthenticatedFunctionEntry ||
          HasLiftedCodeIdentity));
    if (!IsCode)
      return {.SawNonCode = true, .SawExplicit = true};
    if (Current.Size != 0 && PointerSize != 0 && Current.Size < PointerSize)
      return {.SawCode = true, .SawUnresolved = true, .SawExplicit = true};
    return {.CommonTarget = Normalized,
            .CommonInteriorOwner = InteriorOwner,
            .SawCode = true,
            .SawInteriorIdentity = InteriorOwner != nullptr,
            .SawNonInteriorIdentity = InteriorOwner == nullptr,
            .SawUnmaterializableCodeIdentity = !HasLiftedCodeIdentity,
            .SawExplicit = true,
            .SawFunctionIdentity = HasFunctionIdentity,
            .SawLiftedCodeIdentity = HasLiftedCodeIdentity,
            .SawStrongCodeProvenance =
                isCodeAddressProvenance(Current.Provenance) ||
                HasLoaderCodeProvenance || HasAuthenticatedFunctionEntry,
            .AllFunctionEntries = HasFunctionIdentity,
            .AllCallableLeaves = HasFunctionIdentity};
  };

  struct CodeProofResult {
    CodeProof Proof;
    bool Complete = true;
  };
  auto completeProof = [](CodeProof Proof) {
    return CodeProofResult{std::move(Proof), true};
  };

  // Some targets materialize one exact function address as arithmetic before
  // spilling it: i386 uses call/pop + GOTOFF, while ARM32 loads a relocated
  // PC-relative displacement from the literal pool and adds PC.  The generic
  // arithmetic proof correctly treats arbitrary code-address arithmetic as a
  // relation rather than a callable identity, so recognize this narrower
  // occurrence here only when the complete expression folds to an emitted
  // function entry and the expression itself contains occurrence-level code
  // evidence.  Local ARM literal pools can encode a resolved PC displacement
  // without a loader relocation, so an exact executable literal occurrence is
  // also evidence; a same-valued scalar/data word is not.
  auto exactFunctionMaterialization =
      [&](const MedVar &Root) -> std::optional<va_t> {
    bool SawLiteralLoad = false;
    bool SawArithmetic = false;
    auto Folded =
        traceTableBaseConst(Root, 0, &SawLiteralLoad, nullptr, &SawArithmetic);
    if (!Folded || !SawArithmetic)
      return std::nullopt;
    const auto Qualified = mips::serializedCodeTarget(*Img, *Folded);
    if (!Qualified)
      return std::nullopt;
    const va_t Target = *Qualified;
    if (!resolveLiftedFunctionEntry(Target))
      return std::nullopt;

    using EvidenceKey = std::tuple<int, int, int, uint16_t>;
    std::function<bool(const MedVar &, int, std::set<EvidenceKey>)>
        hasOccurrenceEvidence = [&](const MedVar &Value, int Depth,
                                    std::set<EvidenceKey> Seen) {
          if (Depth >
              ::neverd::limits::backend::
                  kMedLLVMCodePtrResolveMedLLVMEmitterTryResolveCodeAddressValueExactFunctionMaterializationHasOccurrenceEvidenceDepthLimit)
            return false;
          if (Value.isConst())
            return codeIdentityOccurrenceMayRelocate(
                Value, /*IncludeLayoutCodeOwners=*/false);
          EvidenceKey Key{static_cast<int>(Value.Kind), Value.Id, Value.SSAVer,
                          Value.Size};
          if (!Seen.insert(Key).second)
            return false;
          const MedOp *Def = lookupDef(Value);
          if (!Def)
            return false;
          if (Def->Opcode == NdOp::LOAD && Def->NumInputs >= 1) {
            auto Slot = traceValueVA(Def->Inputs[0]);
            if (!Slot)
              return false;
            if (Img->hasRelocationProvenanceAt(*Slot))
              return true;
            const Segment *SlotSegment = Img->getSegmentFor(*Slot);
            return SawLiteralLoad && SlotSegment &&
                   SlotSegment->isExecutable() && !SlotSegment->isWritable();
          }
          if (auto Forwarded = pointerPreservingInput(*Def))
            return hasOccurrenceEvidence(*Forwarded, Depth + 1, Seen);
          if (Def->Opcode != NdOp::INT_ADD || Def->NumInputs < 2)
            return false;
          return hasOccurrenceEvidence(Def->Inputs[0], Depth + 1, Seen) ||
                 hasOccurrenceEvidence(Def->Inputs[1], Depth + 1, Seen);
        };
    return hasOccurrenceEvidence(Root, 0, {}) ? std::optional<va_t>(Target)
                                              : std::nullopt;
  };

  // Classify code identity through the SSA value graph without changing the
  // generic getVar policy.  Only pointer-preserving forwarders and value
  // merges can publish a unique identity.  Other operations are scanned for a
  // code-bearing leaf so relocation-dependent arithmetic cannot silently fall
  // back to its old numeric result.
  // The proof role is part of node identity. Layout ownership is valid at an
  // observable value/target and through identity-preserving transports, but a
  // generic arithmetic operand needs occurrence-level code evidence. Keeping
  // the roles separate prevents a low-VA scalar displacement that merely
  // lands in .text from poisoning the code-identity proof.
  std::set<CodeProofKey> Active;
  std::map<CodeProofKey, CodeProof> ProofCache;
  std::function<CodeProofResult(const MedVar &, bool)> proveCodeValue =
      [&](const MedVar &Current,
          bool IncludeLayoutCodeOwners) -> CodeProofResult {
    if (Current.isConst())
      return completeProof(
          classifyCodeConstant(Current, IncludeLayoutCodeOwners));

    const AddressProvenanceVarKey Key = addressProvenanceVarKey(Current);
    const CodeProofKey ProofKey{Key, IncludeLayoutCodeOwners};
    if (auto It = ProofCache.find(ProofKey); It != ProofCache.end())
      return completeProof(It->second);
    if (!Active.insert(ProofKey).second) {
      // Residual cycles are those not already discharged by the PHI
      // recurrence proof below. Cut them with a conservative, cacheable
      // summary so a shared recurrent DAG is linear rather than exponential.
      // The backedge itself contributes only a runtime, non-code value. Any
      // actual code initializer or other exit from the SCC is still visited on
      // the active DFS stack and merged by its owning transfer. Keeping this
      // cut neutral is essential: a graph-reachability upper bound cannot tell
      // code inside the residual cycle from a legitimate initializer entering
      // `PHI(&f, COPY^N(phi))`. NonCode keeps PHI/SELECT merges conservative;
      // a supported arithmetic user may clear it only while rebuilding every
      // code-bearing operand through the same relocation-aware emitter path.
      return completeProof({.SawNonCode = true, .SawUnresolved = true});
    }
    auto Finish = [&](CodeProofResult Result) {
      Active.erase(ProofKey);
      if (Result.Complete)
        ProofCache.insert_or_assign(ProofKey, Result.Proof);
      return Result;
    };

    if (const PhiNode *Phi = lookupPhi(Current)) {
      CodeProof Combined{.AllFunctionEntries = true, .AllCallableLeaves = true};
      bool SawArm = false;
      bool Complete = true;
      for (const auto &[Pred, Arg] : Phi->Args) {
        if (classifyPhiIncomingEdge(*Phi, Pred) ==
            PhiEdgeFeasibility::Infeasible)
          continue;
        if (phiIncomingIsRecurrent(*Phi, Pred, Arg)) {
          if (!isPureIdentityRecurrence(*Phi, Arg)) {
            Combined.SawCodeDependency = true;
            Combined.AllFunctionEntries = false;
            Combined.AllCallableLeaves = false;
            SawArm = true;
          }
          continue;
        }
        CodeProofResult Arm = proveCodeValue(
            phiEdgeIdentity(Arg, Phi->Output.Size), IncludeLayoutCodeOwners);
        Combined = mergeProof(std::move(Combined), Arm.Proof);
        Complete &= Arm.Complete;
        SawArm = true;
      }
      if (!SawArm) {
        Combined.SawUnresolved = true;
        Combined.AllFunctionEntries = false;
        Combined.AllCallableLeaves = false;
      }
      return Finish({finishValueMerge(std::move(Combined)), Complete});
    }

    const MedOp *Def = lookupDef(Current);
    if (!Def) {
      // SSA publishes caller-saved register writes as implicit definitions.
      // Their whole-view clobbers are emitted as frozen unknown values. Keep
      // that runtime arm when it meets a rebuilt code identity, without
      // turning a register clobber into an authenticated callable pointer.
      if (isRuntimeCallClobber(Current))
        return Finish(completeProof({.SawRuntimeValue = true}));
      return Finish(completeProof({.SawUnresolved = true}));
    }
    if (auto ExactTarget = exactFunctionMaterialization(Current))
      return Finish(completeProof({.CommonTarget = *ExactTarget,
                                   .SawCode = true,
                                   .SawExplicit = true,
                                   .SawFunctionIdentity = true,
                                   .SawLiftedCodeIdentity = true,
                                   .SawStrongCodeProvenance = true,
                                   .AllFunctionEntries = true,
                                   .AllCallableLeaves = true}));
    if (std::optional<MedVar> Forwarded = pointerPreservingInput(*Def)) {
      // Low-to-Med publishes entry-state registers as COPY R,R. This is a
      // runtime input boundary, not an incomplete SSA recurrence. Treat the
      // exact self-forwarder as one stable unknown leaf so every dependent
      // arithmetic node can be memoized; following it through Active would
      // otherwise make a large acyclic consumer DAG exponentially expensive.
      if (addressProvenanceVarKey(*Forwarded) == Key)
        return Finish(completeProof({.SawUnresolved = true}));
      return Finish(proveCodeValue(*Forwarded, IncludeLayoutCodeOwners));
    }
    MedVar Condition, TrueValue, FalseValue;
    const bool MaskedSelect =
        isMaskedSelectOr(*Def, Condition, TrueValue, FalseValue);
    if (selectPreservesPointerValues(*Def) || MaskedSelect) {
      if (!MaskedSelect) {
        TrueValue = Def->Inputs[1];
        FalseValue = Def->Inputs[2];
      }
      CodeProofResult TrueArm =
          proveCodeValue(TrueValue, IncludeLayoutCodeOwners);
      CodeProofResult FalseArm =
          proveCodeValue(FalseValue, IncludeLayoutCodeOwners);
      CodeProof Combined = mergeProof(std::move(TrueArm.Proof), FalseArm.Proof);
      return Finish({finishValueMerge(std::move(Combined)),
                     TrueArm.Complete && FalseArm.Complete});
    }

    // A proven local-frame reload inherits the occurrences stored into that
    // slot. This is how an -O0 `fn_t p = target; p()` remains relocatable while
    // the intermediate STORE itself stays a local transport. An incomplete or
    // ambiguous reaching-store proof is intentionally unresolved.
    if (Def->Opcode == NdOp::LOAD) {
      std::vector<MedVar> Sources;
      if (!collectFrameReloadSources(*Def, Sources) || Sources.empty())
        return Finish(completeProof({.SawUnresolved = true}));
      CodeProof Combined{.AllFunctionEntries = true, .AllCallableLeaves = true};
      bool Complete = true;
      for (const MedVar &Source : Sources) {
        CodeProofResult SourceResult =
            proveCodeValue(Source, IncludeLayoutCodeOwners);
        Combined = mergeProof(std::move(Combined), SourceResult.Proof);
        Complete &= SourceResult.Complete;
      }
      return Finish({finishValueMerge(std::move(Combined)), Complete});
    }

    // An original AArch64 load's result is what it reads, as a LOAD's is. The
    // table its base names gives that value no identity of its own.
    if (aarch64AddressLoadMedShapeIsValid(*Def))
      return Finish(completeProof({.SawUnresolved = true}));

    // Calls, atomic old values and pointer authentication do not inherit a
    // static identity from all their operands. PAC keys/modifiers are scalar;
    // treating a zero modifier as a null target rejects valid arm64e calls.
    // Retain the produced runtime value so resolving its input cannot erase
    // the signing/authentication operation.
    switch (Def->Opcode) {
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG:
      return Finish(
          completeProof({.SawRuntimeValue = true,
                         .AllCallableLeaves = Current.Size == PointerSize}));
    case NdOp::INTRINSIC:
      if (atomicIntrinsicAddressInput(*Def) ||
          aarch64PAuthMedShapeIsValid(*Def))
        return Finish(
            completeProof({.SawRuntimeValue = true,
                           .AllCallableLeaves = Current.Size == PointerSize}));
      break;
    default:
      break;
    }

    // An ABI can expose a call result in several physical registers (EDX:EAX
    // on i386). Extracting its high word is a runtime value, not an unresolved
    // image address. A value merge must retain that arm alongside a relocated
    // function pointer; it must not collapse the merge to the known function.
    if (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs >= 2 &&
        Def->Inputs[1].isConst() &&
        !isAddressProvenance(Def->Inputs[1].Provenance) &&
        Def->Output.Size != 0 && Def->Output.Size <= Def->Inputs[0].Size &&
        Def->Inputs[1].ConstVal <= Def->Inputs[0].Size - Def->Output.Size) {
      CodeProofResult Input =
          proveCodeValue(Def->Inputs[0], IncludeLayoutCodeOwners);
      if (Input.Proof.SawRuntimeValue && !Input.Proof.SawCode &&
          !Input.Proof.SawCodeDependency && !Input.Proof.SawUnresolved &&
          !Input.Proof.SawNonCode) {
        // A high word of a wide return is a runtime integer, not a complete
        // returned pointer. Only pointer-preserving casts may retain that
        // stronger contract (handled above).
        Input.Proof.AllCallableLeaves = false;
        return Finish(std::move(Input));
      }
    }

    CodeProof Combined;
    bool Complete = true;
    for (uint8_t I = 0; I < Def->NumInputs; ++I) {
      if (isRepStoreFill(*Def, I, TargetArch))
        continue;
      // Operation results may carry a relocated relation, but mere executable
      // layout membership of one numeric operand is not code identity. The
      // operation emitter applies the same narrow role to each operand.
      CodeProofResult Input = proveCodeValue(Def->Inputs[I],
                                             /*IncludeLayoutCodeOwners=*/false);
      Combined = mergeProof(std::move(Combined), Input.Proof);
      Complete &= Input.Complete;
    }
    if (Combined.SawCode || Combined.SawCodeDependency) {
      // Arithmetic/bit operations may use a numeric architectural PC as an
      // offset base (ARM switch lowering). They depend on code layout but no
      // longer carry a code-pointer identity. A forced code use must reject
      // them; an ordinary scalar sink keeps its established owner instead of
      // reintroducing eager BlockAddress materialization.
      const bool RelocationAware =
          operationUsesRelocatableCodeIdentity(Def->Opcode);
      Combined.SawUnsafeCodeDependency |= (Combined.SawLiftedCodeIdentity ||
                                           Combined.SawStrongCodeProvenance) &&
                                          !RelocationAware;
      Combined.SawCodeDependency = true;
      Combined.SawCode = false;
      Combined.CommonTarget.reset();
      if (RelocationAware && !Combined.SawUnsafeCodeDependency) {
        // The emitter routes every operand of this operation through
        // tryResolveCodeIdentityOperand. Unknown/scalar operands remain
        // ordinary runtime values; only code leaves need rebuilding.
        Combined.SawNonCode = false;
        Combined.SawUnresolved = false;
        Combined.SawConflict = false;
      } else {
        Combined.SawUnresolved = true;
      }
    }
    return Finish({std::move(Combined), Complete});
  };

  const CodeProofResult ProofResult =
      proveCodeValue(V, /*IncludeLayoutCodeOwners=*/true);
  const CodeProof &Proof = ProofResult.Proof;
  const bool UniqueCode = Proof.SawCode && Proof.CommonTarget &&
                          !Proof.SawNonCode && !Proof.SawUnresolved &&
                          !Proof.SawConflict;
  if (UniqueCode) {
    llvm::Constant *Identity = nullptr;
    // A function this module does not lift, such as `main` when only
    // `_start` is decompiled, is still identified by the image's function
    // symbol at that address and becomes a declaration.
    if (RequireCodeRole) {
      // A CALL target must name a function entry.  An interior BlockAddress is
      // a relocatable code value, but calling it would bypass the lifted
      // function's ABI/prologue and is never a valid fallback.
      Identity = resolveImageFunctionEntry(*Proof.CommonTarget);
    } else {
      // Ordinary observable values (return/store/argument/identity relation)
      // may legitimately carry an interior label, for example x86
      // `lea 0(%rip), %rax`.  Preserve that identity as blockaddress while
      // keeping the stricter function-only policy above for indirect calls.
      Identity = resolveImageFunctionAddress(*Proof.CommonTarget);
    }
    if (Identity) {
      mips::requireNumericCodePointerSource(Img, *Proof.CommonTarget);
      return Builder.CreatePtrToInt(
          Identity,
          sizeToType(V.Size > 0 ? V.Size : static_cast<uint16_t>(PointerSize)),
          RequireCodeRole ? "icall.target" : "code.value");
    }
    // A string literal among the code is data a symbol names.
    if (!RequireCodeRole)
      if (llvm::Constant *Literal =
              resolveSymbolStringLiteral(*Proof.CommonTarget))
        return Builder.CreatePtrToInt(
            Literal,
            sizeToType(V.Size > 0 ? V.Size
                                  : static_cast<uint16_t>(PointerSize)),
            "literal");
    // A relocated pointer table the linker placed among the code (MinGW's
    // CRT tables live in .text) is likewise data at a code address. The
    // value's identity is the mirrored slot run, not a lifted function: a
    // table base has no callable identity to lose.
    if (!RequireCodeRole && isInCodePointerTableAddress(*Proof.CommonTarget)) {
      uint64_t TableSegVA = 0;
      if (llvm::Constant *Table = buildCodePtrSegmentGlobal(
              *Proof.CommonTarget, TableSegVA, *Proof.CommonTarget)) {
        llvm::Type *I8Ty = llvm::Type::getInt8Ty(*Ctx);
        llvm::Constant *Offset = llvm::ConstantInt::get(
            llvm::Type::getInt64Ty(*Ctx), *Proof.CommonTarget - TableSegVA);
        llvm::Constant *TableAddr =
            llvm::ConstantExpr::getGetElementPtr(I8Ty, Table, Offset);
        return Builder.CreatePtrToInt(
            TableAddr,
            sizeToType(V.Size > 0 ? V.Size
                                  : static_cast<uint16_t>(PointerSize)),
            "code.table.value");
      }
    }
  }

  if (Proof.AllFunctionEntries && Proof.SawFunctionIdentity &&
      !Proof.SawUnresolved && !Proof.SawNonCode && !Proof.SawNull &&
      !Proof.SawConflict && !Proof.SawOwnerConflict &&
      !Proof.SawUnmaterializableCodeIdentity && !Proof.SawUnsafeCodeDependency)
    return getVar(V, Builder);

  // A returned runtime pointer may select a lifted fallback implementation.
  // Preserve that selection only when every leaf is a complete native pointer
  // or emitted function entry; arithmetic, interior labels, narrow return
  // fragments and unresolved inputs cannot acquire callable identity here.
  if (ProofResult.Complete && Proof.AllCallableLeaves &&
      Proof.SawRuntimeValue && !Proof.SawUnresolved && !Proof.SawNonCode &&
      !Proof.SawNull && !Proof.SawConflict && !Proof.SawOwnerConflict &&
      !Proof.SawUnmaterializableCodeIdentity && !Proof.SawUnsafeCodeDependency)
    return getVar(V, Builder);

  // GetProcAddress/dlsym-style results often merge with a null fallback.
  // Null contributes explicit provenance but no original-image code identity.
  // Keep the runtime value only when every call of this SSA occurrence is
  // guarded against null; scalar/data/code alternatives and incomplete proofs
  // continue through the existing strict callable-target checks.
  if (RequireCodeRole && ProofResult.Complete && Proof.AllCallableLeaves &&
      Proof.SawRuntimeValue && Proof.SawNull && !Proof.SawCode &&
      !Proof.SawNonCode && !Proof.SawUnresolved && !Proof.SawConflict &&
      !Proof.SawOwnerConflict && !Proof.SawCodeDependency &&
      !Proof.SawUnmaterializableCodeIdentity &&
      !Proof.SawUnsafeCodeDependency && valueHasNonNullIndirectCallGuards(V))
    return getVar(V, Builder);

  if (!Proof.SawCode && !Proof.SawOwnerConflict &&
      !Proof.SawUnmaterializableCodeIdentity &&
      !Proof.SawUnsafeCodeDependency &&
      !(RequireCodeRole && (Proof.SawExplicit || Proof.SawCodeDependency)))
    return nullptr;

  // The memory-address owner already proves scalar offsets and preserves
  // every runtime addend. Reuse it for escaping table addresses as well.
  if (!RequireCodeRole) {
    uint64_t Base = 0;
    bool HaveBase = false;
    std::vector<MedVar> Terms;
    if (collectIndexedGlobalBase(V, Base, HaveBase, Terms) && HaveBase &&
        !Terms.empty() && isInCodePointerTableAddress(Base))
      if (llvm::Value *Address = tryResolveCodePtrTablePtr(V, Builder))
        return Builder.CreatePtrToInt(
            Address, sizeToType(V.Size > 0 ? V.Size : PointerSize),
            "code.table.value");
  }

  // A merge at an ordinary observable sink is built arm by arm: each PHI
  // arm by getPhiIncomingValue on its own edge and each selected value by
  // tryResolveCodeIdentityOperand, both running this proof for that arm
  // alone. Where every arm is free of code or names one emitted function
  // entry, the merge reaches the sink as native code computes it: the entry
  // rebuilt, a number as it is. A call target still needs every arm
  // callable, and an interior label or an arm this proof cannot settle keeps
  // the refusal below.
  if (!RequireCodeRole && !V.isConst()) {
    // The merge may reach the sink through copies that keep the whole
    // value, as the proof above follows them.
    MedVar Merged = V;
    std::set<AddressProvenanceVarKey> Forwarded;
    while (!Merged.isConst() && !lookupPhi(Merged) &&
           Forwarded.insert(addressProvenanceVarKey(Merged)).second) {
      const MedOp *Def = lookupDef(Merged);
      const std::optional<MedVar> Input =
          Def ? pointerPreservingInput(*Def) : std::nullopt;
      if (!Input)
        break;
      Merged = *Input;
    }
    std::vector<MedVar> Arms;
    bool Merge = false;
    bool Recurrent = false;
    if (Merged.isConst()) {
      // No merge: the refusal below stands.
    } else if (const PhiNode *Phi = lookupPhi(Merged)) {
      Merge = true;
      for (const auto &[Pred, Arg] : Phi->Args) {
        if (classifyPhiIncomingEdge(*Phi, Pred) ==
            PhiEdgeFeasibility::Infeasible)
          continue;
        if (phiIncomingIsRecurrent(*Phi, Pred, Arg)) {
          Recurrent = true;
          break;
        }
        Arms.push_back(phiEdgeIdentity(Arg, Phi->Output.Size));
      }
    } else if (const MedOp *Def = lookupDef(Merged)) {
      MedVar Condition, TrueValue, FalseValue;
      if (isMaskedSelectOr(*Def, Condition, TrueValue, FalseValue)) {
        Merge = true;
        Arms = {TrueValue, FalseValue};
      } else if (selectPreservesPointerValues(*Def)) {
        Merge = true;
        Arms = {Def->Inputs[1], Def->Inputs[2]};
      }
    }
    // A plain number: computed from numeric constants, the values the
    // function was entered with, what calls return and what complete call
    // clobbers leave. Memory could hold an image address, and a register
    // value of uncertain origin part of one, so neither is a number here.
    const auto IsPlainNumber = [&](const MedVar &Arm) {
      std::vector<MedVar> Work{Arm};
      std::set<AddressProvenanceVarKey> Seen;
      while (!Work.empty()) {
        const MedVar Current = Work.back();
        Work.pop_back();
        if (Current.isConst()) {
          if (Current.Provenance == ConstantAddressProvenance::Scalar ||
              (Current.Provenance == ConstantAddressProvenance::Unknown &&
               constantNamesNoImageObject(Current)))
            continue;
          return false;
        }
        if (!Seen.insert(addressProvenanceVarKey(Current)).second)
          continue;
        if (const PhiNode *Phi = lookupPhi(Current)) {
          for (const auto &[Pred, Incoming] : Phi->Args)
            if (classifyPhiIncomingEdge(*Phi, Pred) !=
                PhiEdgeFeasibility::Infeasible)
              Work.push_back(Incoming);
          continue;
        }
        const MedOp *Def = lookupDef(Current);
        if (!Def) {
          if (Current.Kind == MedVar::Param ||
              (Current.Kind == MedVar::Reg && Current.SSAVer == 0) ||
              isRuntimeCallClobber(Current))
            continue;
          return false;
        }
        switch (Def->Opcode) {
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
          continue;
        case NdOp::LOAD:
        case NdOp::INTRINSIC:
          return false;
        default:
          break;
        }
        for (uint8_t I = 0; I != Def->NumInputs; ++I)
          Work.push_back(Def->Inputs[I]);
      }
      return true;
    };
    const auto BuiltOnItsOwn = [&](const MedVar &Arm) {
      const CodeProofResult Result =
          proveCodeValue(Arm, /*IncludeLayoutCodeOwners=*/true);
      const CodeProof &ArmProof = Result.Proof;
      if (!Result.Complete || ArmProof.SawOwnerConflict ||
          ArmProof.SawUnmaterializableCodeIdentity ||
          ArmProof.SawUnsafeCodeDependency)
        return false;
      if (!ArmProof.SawCode)
        return !ArmProof.SawCodeDependency && IsPlainNumber(Arm);
      return ArmProof.CommonTarget && ArmProof.SawFunctionIdentity &&
             ArmProof.AllFunctionEntries && !ArmProof.SawInteriorIdentity &&
             !ArmProof.SawNonCode && !ArmProof.SawUnresolved &&
             !ArmProof.SawConflict && !ArmProof.SawNull;
    };
    if (Merge && !Recurrent && !Arms.empty() &&
        llvm::all_of(Arms, BuiltOnItsOwn))
      return getVar(V, Builder);
  }

  // An explicit code-address origin exists, but its value graph cannot be
  // emitted as one function identity.  The raw original VA is never a sound
  // fallback, even when the final ABI type is an integer.
  if (!FatalCodePointerResolution && !FatalDataPointerResolution) {
    detail::failure_snapshot::capture(
        Img, CurMedFunc, "unresolved-code-identity", V,
        /*HasEarlierCodeFatal=*/false, /*Term=*/nullptr,
        {{"require_code_role", RequireCodeRole},
         {"unique_code", UniqueCode},
         {"has_common_target", Proof.CommonTarget.has_value()},
         {"common_target", Proof.CommonTarget.value_or(InvalidVA)},
         {"saw_code", Proof.SawCode},
         {"saw_non_code", Proof.SawNonCode},
         {"saw_null", Proof.SawNull},
         {"saw_unresolved", Proof.SawUnresolved},
         {"saw_conflict", Proof.SawConflict},
         {"saw_block_identity", Proof.SawInteriorIdentity},
         {"saw_non_block_identity", Proof.SawNonInteriorIdentity},
         {"saw_owner_conflict", Proof.SawOwnerConflict},
         {"saw_unmaterializable_code", Proof.SawUnmaterializableCodeIdentity},
         {"saw_explicit", Proof.SawExplicit},
         {"saw_code_dependency", Proof.SawCodeDependency},
         {"saw_function_identity", Proof.SawFunctionIdentity},
         {"saw_lifted_code_identity", Proof.SawLiftedCodeIdentity},
         {"saw_strong_code_provenance", Proof.SawStrongCodeProvenance},
         {"saw_unsafe_code_dependency", Proof.SawUnsafeCodeDependency},
         {"all_function_entries", Proof.AllFunctionEntries},
         {"saw_runtime_value", Proof.SawRuntimeValue}});
    syncError() << "med_llvm_emitter: relocatable code-address value "
                << V.display() << " in " << CurMedFunc->Name
                << " has no unique lifted "
                << (RequireCodeRole ? "function entry" : "code identity")
                << "; refusing stale-address fallback\n";
  }
  FatalCodePointerResolution = true;
  return nullptr;
}

bool MedLLVMEmitter::isProgramFilledPointerSlot(va_t SlotVA) const {
  const uint16_t PointerSize = Img ? Img->getPointerSize() : 0;
  if (!Img || PointerSize == 0 || SlotVA > InvalidVA - PointerSize)
    return false;
  // Any relocation, import binding or loader contract of the cell gives it
  // content the program did not write.
  for (va_t Byte = SlotVA; Byte != SlotVA + PointerSize; ++Byte)
    if (Img->CodePtrRelocSlots.count(Byte) ||
        Img->DataPtrRelocSlots.count(Byte) ||
        EffectiveImportStorageSlots.count(Byte) ||
        ConflictingImportStorageSlots.count(Byte) ||
        ExternalFunctionPointerSlots.count(Byte) ||
        Img->IndirectFunctionSlots.count(Byte) ||
        Img->hasRuntimeCallablePointerSlotAt(Byte))
      return false;
  // An import table the loader fills may hold a cell no import names (a
  // terminator, or one the directory left out): keep its whole section out.
  const Section *Holder = Img->getSectionFor(SlotVA);
  const Segment *Storage = Img->getSegmentFor(SlotVA);
  if (!Storage)
    return false;
  const va_t Begin = Holder ? Holder->VA : Storage->VA;
  const uint64_t Size = Holder ? Holder->Size : Storage->Size;
  if (Size > InvalidVA - Begin)
    return false;
  const auto InHolder = [&](va_t Address) {
    return Address >= Begin && Address - Begin < Size;
  };
  for (const auto &[Address, Binding] : EffectiveImportStorageSlots) {
    (void)Binding;
    if (InHolder(Address))
      return false;
  }
  for (va_t Address : ConflictingImportStorageSlots)
    if (InHolder(Address))
      return false;
  // The image starts the cell empty, in file bytes or past them.
  const uint64_t Offset = SlotVA - Storage->VA;
  if (Offset > Storage->Size || PointerSize > Storage->Size - Offset)
    return false;
  for (uint64_t I = 0; I != PointerSize; ++I)
    if (Offset + I < Storage->Data.size() && Storage->Data[Offset + I] != 0)
      return false;
  return true;
}

llvm::Value *
MedLLVMEmitter::tryResolveIndirectCallTarget(const MedVar &V,
                                             llvm::IRBuilder<> &Builder) {
  if (!Img || !CurMedFunc)
    return nullptr;
  ensureImportStorageSnapshot();

  // x86 memory-indirect calls encode `call [rip + disp]` directly as an
  // INDIR_CALL whose constant input is the exact IAT storage address.  The
  // callable value is the slot's contents, never the address of the rebuilt
  // slot itself.  Admit only an exact callable storage identity: a loader-bound
  // import, a pointer variable the loader starts at an external function, a
  // static code-pointer relocation, or a load-configuration/runtime contract.
  // Perform the missing pointer-width load here; stub/range and
  // neighbouring-slot evidence cannot enter this lane.
  if (V.isConst()) {
    const va_t SlotVA = V.ConstVal;
    if (ConflictingImportStorageSlots.count(SlotVA)) {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError() << "med_llvm_emitter: imported indirect-call storage at 0x"
                    << llvm::utohexstr(SlotVA)
                    << " has conflicting exact identities; refusing "
                       "code-identity fallback\n";
      FatalCodePointerResolution = true;
      return nullptr;
    }
    if (usesOriginalImageStorage() &&
        (V.Size == 0 || V.Size == Img->getPointerSize()))
      if (llvm::Constant *Slot =
              tryResolveGlobalData(SlotVA, Img->getPointerSize()))
        return Builder.CreateLoad(sizeToType(Img->getPointerSize()), Slot,
                                  "icall.image.target");
    const bool IsImportStorage =
        EffectiveImportStorageSlots.count(SlotVA) != 0 ||
        ExternalFunctionPointerSlots.count(SlotVA) != 0;
    const bool IsStaticCodeStorage = Img->CodePtrRelocSlots.count(SlotVA) != 0;
    const bool IsRuntimeCallableStorage =
        Img->hasRuntimeCallablePointerSlotAt(SlotVA) ||
        Img->IndirectFunctionSlots.count(SlotVA) != 0;
    const bool IsDataStorage = Img->DataPtrRelocSlots.count(SlotVA) != 0;
    if (IsImportStorage || IsStaticCodeStorage || IsRuntimeCallableStorage) {
      if (IsDataStorage) {
        if (!FatalCodePointerResolution && !FatalDataPointerResolution)
          syncError() << "med_llvm_emitter: callable pointer storage at 0x"
                      << llvm::utohexstr(SlotVA)
                      << " conflicts with an exact data-pointer identity; "
                         "refusing code-identity fallback\n";
        FatalCodePointerResolution = true;
        return nullptr;
      }
      const uint16_t PointerSize = Img->getPointerSize();
      if (PointerSize == 0 || (V.Size != 0 && V.Size != PointerSize)) {
        if (!FatalCodePointerResolution && !FatalDataPointerResolution)
          syncError() << "med_llvm_emitter: callable indirect-call storage at "
                         "0x"
                      << llvm::utohexstr(SlotVA)
                      << " is not consumed at pointer width; refusing "
                         "code-identity fallback\n";
        FatalCodePointerResolution = true;
        return nullptr;
      }
      llvm::Constant *Slot = tryResolveGlobalData(SlotVA, PointerSize);
      if (!Slot) {
        if (!FatalCodePointerResolution && !FatalDataPointerResolution)
          syncError() << "med_llvm_emitter: exact callable pointer storage at "
                         "0x"
                      << llvm::utohexstr(SlotVA)
                      << " cannot be materialized; refusing stale-address "
                         "fallback\n";
        FatalCodePointerResolution = true;
        return nullptr;
      }
      return Builder.CreateLoad(sizeToType(PointerSize), Slot,
                                "icall.import.target");
    }
    const Segment *Segment = Img->getSegmentFor(SlotVA);
    // A cell the image starts empty, in writable storage holding no import
    // table, that no relocation or loader contract names, is filled only by
    // the program (a GetProcAddress result, a registered callback): the call
    // runs what the cell holds then, read from the rebuilt storage.
    const uint16_t PointerSize = Img->getPointerSize();
    if (Segment && Segment->isWritable() && !Segment->isExecutable() &&
        PointerSize != 0 && (V.Size == 0 || V.Size == PointerSize) &&
        isProgramFilledPointerSlot(SlotVA)) {
      // The cell is data at its own address, rebuilt as every store to it is,
      // including in a zero-filled tail.
      const MedVar Cell = MedVar::makeConst(
          SlotVA, PointerSize, ConstantAddressProvenance::DataAddress, SlotVA);
      uint64_t Address = 0;
      uint64_t Owner = InvalidVA;
      if (resolveMaterializableDataAddress(Cell, Address, &Owner))
        if (llvm::Value *CellAddress = materializeDataRelationConstant(
                Address, PointerSize, Builder, Owner))
          return Builder.CreateLoad(
              sizeToType(PointerSize),
              CellAddress->getType()->isPointerTy()
                  ? CellAddress
                  : Builder.CreateIntToPtr(CellAddress, Builder.getPtrTy()),
              "icall.program.target");
    }
    if (Segment && !Segment->isExecutable() && segHasPtrRelocSlots(Segment)) {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError() << "med_llvm_emitter: memory-indirect call storage at 0x"
                    << llvm::utohexstr(SlotVA)
                    << " has no exact callable slot identity; refusing "
                       "code-identity fallback\n";
      FatalCodePointerResolution = true;
      return nullptr;
    }
  }

  // A literal-pool-derived target is a CALL only when it names an emitted
  // function entry.  resolveLiftedCodeAddress also accepts BlockAddress for
  // computed-goto/jump-table ownership; using that broader result here would
  // emit an invalid call to an interior basic-block label.
  if (!V.isConst()) {
    // Discover storage even for a partial LOAD so width rejection cannot
    // turn a known relocation fragment into an unconstrained runtime target.
    const PointerTableLoadRoleSummary SlotRoles =
        classifyPointerTableLoadRoles(V, /*RequirePointerWidth=*/false);
    // A call in the walk of an empty table never runs; its target is the
    // loaded value, whatever it would have been.
    if (SlotRoles.NeverLoaded && SlotRoles.ValueAdjustment == 0)
      if (llvm::Value *Target = getVar(V, Builder))
        return Target;
    if (SlotRoles.Recognized) {
      // The source view reads the provider's live image, not a private table
      // whose code slots need rebasing to rebuilt functions. Preserve the
      // actual runtime call through that cell; do not infer a static target
      // or relax the reconstruction proof for ordinary mirrors.
      if (usesOriginalImageStorage() && SlotRoles.Load &&
          SlotRoles.ValueAdjustment == 0 &&
          SlotRoles.Load->Output.Size == Img->getPointerSize())
        return getVar(V, Builder);
      if (SlotRoles.Load &&
          SlotRoles.Load->Output.Size != Img->getPointerSize()) {
        if (!FatalCodePointerResolution && !FatalDataPointerResolution)
          syncError() << "med_llvm_emitter: indirect-call table load in "
                      << CurMedFunc->Name
                      << " does not preserve the whole pointer; refusing "
                         "code-identity fallback\n";
        FatalCodePointerResolution = true;
        return nullptr;
      }
      // A walk bounded only by storage may include adjacent data. When
      // the index itself bounds the walk, every selected slot must support
      // a call, even if a register holds the address.
      if (SlotRoles.MayUseStorageBounds && SlotRoles.SawCode &&
          !SlotRoles.SawConflict && SlotRoles.ValueAdjustment == 0 &&
          SlotRoles.Load && SlotRoles.Load->NumInputs >= 1 &&
          SlotRoles.Load->Inputs[0].Kind == MedVar::Reg)
        if (llvm::Value *Target = getVar(V, Builder))
          return Target;
      // The LOAD emitter has already routed this address through the mixed
      // relocation mirror. Reuse that relocation-safe runtime value only when
      // every reachable slot is a code/import field and no post-load pointer
      // arithmetic changed the function entry. Discovery of the surrounding
      // run alone is never role proof: records commonly interleave length,
      // handler, and name fields.
      if (SlotRoles.isCallableOnly() && SlotRoles.ValueAdjustment == 0)
        if (llvm::Value *Target = getVar(V, Builder))
          return Target;

      // A mutable, initially-null field has no static pointer payload to
      // relocate. A bounded record lane can select several such fields and
      // authenticated callable slots. Audit each unknown field separately and
      // require every call to test the same loaded SSA value for non-null;
      // neither an adjacent code slot nor the guard alone supplies its role.
      const unsigned Width = Img->getPointerSize();
      const bool WholeUnadjustedLoad =
          SlotRoles.Complete && SlotRoles.ValueAdjustment == 0 &&
          !SlotRoles.Slots.empty() && SlotRoles.SawUnknown &&
          !SlotRoles.SawData && !SlotRoles.SawConflict && Width != 0 &&
          Width <= 8 && SlotRoles.Load && SlotRoles.Load->Output.Size == Width;
      const auto IsWritableNullField = [&](uint64_t Slot) {
        const Segment *Seg = Img->getSegmentFor(Slot);
        const Section *Sec = Img->getSectionFor(Slot);
        if (!Seg || !Seg->isWritable() || Seg->isExecutable() ||
            (Sec && (!Sec->isWritable() || Sec->isExecutable())))
          return false;
        const uint8_t *Bytes = Img->readVA(Slot, Width);
        return Bytes && std::all_of(Bytes, Bytes + Width,
                                    [](uint8_t B) { return B == 0; });
      };
      const auto IsNullableRuntimeDomain = [&]() {
        if (!WholeUnadjustedLoad || !valueHasNonNullIndirectCallGuards(V))
          return false;
        for (uint64_t Slot : SlotRoles.Slots) {
          if (Img->CodePtrRelocSlots.count(Slot) ||
              EffectiveImportStorageSlots.count(Slot) ||
              ExternalFunctionPointerSlots.count(Slot) ||
              Img->hasRuntimeCallablePointerSlotAt(Slot))
            continue;
          if (!IsWritableNullField(Slot))
            return false;
        }
        return true;
      };
      if (IsNullableRuntimeDomain())
        return getVar(V, Builder);
      // A hook: the one slot the load can read, which the program writes at
      // run time and the image leaves null and unrelocated. No code identity
      // is lost; the call reads what the program stored, as the original
      // does, whether or not it tests it first. A lane selecting several
      // slots still needs the guard above.
      if (WholeUnadjustedLoad && SlotRoles.Slots.size() == 1 &&
          !SlotRoles.SawCode && !SlotRoles.SawImport &&
          !SlotRoles.SawRuntimeCallable &&
          IsWritableNullField(*SlotRoles.Slots.begin()))
        return getVar(V, Builder);
      // An index that nothing here bounds selects any word of the storage
      // with its table's residue, the neighbours of the table included.  Where
      // the loader alone sets that storage and names the image's objects only
      // by relocations, each rebuilt word is what the original's was: the
      // rebuilt identity of what a relocation named, or a number that is the
      // address of nothing in the image.  A jump table's words are rebuilt
      // empty (their switch reads none of them), so they show no function.
      const auto IsFixedByTheLoader = [&]() {
        if (!SlotRoles.MayUseStorageBounds || !SlotRoles.Complete ||
            SlotRoles.SawConflict || SlotRoles.ValueAdjustment != 0 ||
            !SlotRoles.Load || SlotRoles.Load->Output.Size != Width ||
            !imageNamesObjectsOnlyByProvenance())
          return false;
        const auto IsRebuilt = [&](uint64_t Slot) {
          return Img->CodePtrRelocSlots.count(Slot) ||
                 Img->DataPtrRelocSlots.count(Slot) ||
                 EffectiveImportStorageSlots.count(Slot) ||
                 ExternalFunctionPointerSlots.count(Slot) ||
                 Img->hasRuntimeCallablePointerSlotAt(Slot) ||
                 !hasRelocationProvenanceIn(
                     *Img, Slot - std::min<uint64_t>(Slot, Width - 1),
                     Slot + Width);
        };
        return llvm::all_of(SlotRoles.Slots,
                            [&](uint64_t Slot) {
                              return Img->readOnlyAfterRelocations(Slot,
                                                                   Width) &&
                                     IsRebuilt(Slot);
                            }) &&
               llvm::any_of(SlotRoles.Slots, [&](uint64_t Slot) {
                 return Img->CodePtrRelocSlots.count(Slot) &&
                        !currentJumpTableSuppressesRelocationSlot(Slot);
               });
      };
      if (IsFixedByTheLoader())
        if (llvm::Value *Target = getVar(V, Builder))
          return Target;

      // arm64 nVHE's __hyp_pa(fn) adds a live scalar displacement to a
      // function address. The displacement shares a segment with relocated
      // pointers but is not a pointer slot. Keep the ADD in the source view
      // only when both operands have independent, exact image evidence.
      const auto IsNVHEPhysicalEntry = [&]() {
        if (!usesOriginalImageStorage() || TargetArch != Arch::AArch64 ||
            !Img->AArch64LinuxKernel || !Img->isELF() || Width != 8 ||
            !SlotRoles.Complete || SlotRoles.Slots.size() != 1 ||
            !SlotRoles.SawUnknown || SlotRoles.SawConflict || !SlotRoles.Load ||
            SlotRoles.ValueAdjustment == 0)
          return false;
        const MedOp *Add = lookupDef(V);
        if (!Add || Add->Opcode != NdOp::INT_ADD || Add->NumInputs != 2 ||
            Add->Output.Size != Width)
          return false;
        // Either folded address can retain a COPY, particularly when
        // emitting a caller without its callee. Identify the scalar load
        // by its SSA definition, not by whether its peer is a literal.
        const auto &Delta = SlotRoles.Load->Output;
        const unsigned Index = Add->Inputs[0] == Delta ? 1 : 0;
        if (Add->Inputs[1 - Index] != Delta)
          return false;
        const auto addressOperand = [&](const MedVar &Input) -> const MedVar & {
          if (!Input.isConst() && Input.Size == Width)
            if (const auto *Copy = lookupDef(Input);
                Copy && Copy->Opcode == NdOp::COPY && Copy->NumInputs == 1 &&
                Copy->Output.Size == Width)
              return Copy->Inputs[0];
          return Input;
        };
        const MedVar &Entry = addressOperand(Add->Inputs[Index]);
        const MedVar &Address = addressOperand(SlotRoles.Load->Inputs[0]);
        const va_t Slot = *SlotRoles.Slots.begin();
        if (!Entry.isConst() || Entry.Size != Width ||
            Entry.ConstVal != SlotRoles.ValueAdjustment ||
            (Entry.AddressOwnerVA != InvalidVA &&
             Entry.AddressOwnerVA != Entry.ConstVal) ||
            !isExactAddressProvenance(Entry.Provenance) ||
            isDataAddressProvenance(Entry.Provenance) || !Address.isConst() ||
            Address.Size != Width || Address.ConstVal != Slot ||
            (Address.AddressOwnerVA != InvalidVA &&
             Address.AddressOwnerVA != Slot) ||
            !isExactAddressProvenance(Address.Provenance) ||
            isCodeAddressProvenance(Address.Provenance))
          return false;
        if (Img->AArch64LinuxKernel->HypPhysvirtOffset != Slot ||
            !llvm::is_contained(Img->ExactDataObjects,
                                ExactDataObjectExtent{Slot, Width}) ||
            Slot < Width - 1 || Slot > InvalidVA - Width ||
            hasRelocationProvenanceIn(*Img, Slot - (Width - 1), Slot + Width))
          return false;
        const Symbol *Function = imageFunctionSymbolsAt(Entry.ConstVal).first;
        return Function && Function->Origin == NameOrigin::Stated &&
               !Function->IsBoundaryGuess &&
               llvm::StringRef(Function->Name).starts_with("__kvm_nvhe_");
      };
      if (IsNVHEPhysicalEntry())
        return getVar(V, Builder);

      if (!FatalCodePointerResolution && !FatalDataPointerResolution) {
        if (SlotRoles.isDataOnly())
          syncError() << "med_llvm_emitter: data-pointer relocation used as an "
                         "indirect-call target in "
                      << CurMedFunc->Name
                      << "; refusing code-identity fallback\n";
        else
          syncError() << "med_llvm_emitter: pointer-table load used as an "
                         "indirect-call target in "
                      << CurMedFunc->Name
                      << " has no complete code-slot role; refusing "
                         "code-identity fallback\n";
      }
      FatalCodePointerResolution = true;
      return nullptr;
    }
    std::set<DataAddressIdentity> DataIdentities;
    if (recoverAbsoluteDataPointerLoadIdentities(V, DataIdentities)) {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError() << "med_llvm_emitter: data-pointer relocation used as an "
                       "indirect-call target in "
                    << CurMedFunc->Name
                    << "; refusing code-identity fallback\n";
      FatalCodePointerResolution = true;
      return nullptr;
    }
    bool SawLoad = false;
    if (auto VA = traceTableBaseConst(V, 0, &SawLoad); VA && SawLoad) {
      const auto Qualified = mips::serializedCodeTarget(*Img, *VA);
      if (!Qualified) {
        syncError() << "med_llvm_emitter: MIPS indirect callable has an "
                       "invalid mode tag\n";
        FatalCodePointerResolution = true;
        return nullptr;
      }
      const va_t Normalized = *Qualified;
      if (llvm::Function *Function = resolveLiftedFunctionEntry(Normalized)) {
        mips::requireNumericCodePointerSource(Img, Normalized);
        const unsigned PtrSize =
            Img->getPointerSize()
                ? Img->getPointerSize()
                : static_cast<unsigned>(V.Size > 0 ? V.Size : 8);
        return Builder.CreatePtrToInt(
            Function,
            sizeToType(V.Size > 0 ? V.Size : static_cast<uint16_t>(PtrSize)),
            "icall.literal.target");
      }

      if (Img->hasExecutableCodeOwnerAt(Normalized) ||
          LiftedCodeBlocks.count(Normalized) ||
          Img->isImportStubAt(Normalized)) {
        if (!FatalCodePointerResolution && !FatalDataPointerResolution)
          syncError() << "med_llvm_emitter: literal indirect-call target 0x"
                      << llvm::utohexstr(Normalized) << " in "
                      << CurMedFunc->Name
                      << " is not a unique lifted function entry; refusing "
                         "BlockAddress/raw-address fallback\n";
        FatalCodePointerResolution = true;
        return nullptr;
      }
    }
  }
  // A PowerPC register branch clears two address bits. When the register
  // holds a native argument, its masked value is already in the executing
  // image's address space. Image-derived targets still need rebinding.
  if (isPowerPC(Img->Arch) && V.Size == Img->getPointerSize()) {
    const unsigned PointerSize = V.Size;
    const MedOp *Mask = lookupDef(V);
    const uint64_t Aligned = llvm::maskTrailingOnes<uint64_t>(PointerSize * 8) &
                             -uint64_t(ppc_elf::InstructionAlignment);
    if (Mask && Mask->Opcode == NdOp::INT_AND && Mask->NumInputs == 2 &&
        Mask->Inputs[0].Size == PointerSize && Mask->Inputs[1].isConst() &&
        Mask->Inputs[1].Provenance == ConstantAddressProvenance::Scalar &&
        Mask->Inputs[1].ConstVal == Aligned) {
      const MedVar &Base = Mask->Inputs[0];
      if ((Base.Kind == MedVar::Param ||
           safety::detail::isAuthenticatedEntryRegisterLiveIn(*CurMedFunc,
                                                              Base)) &&
          llvm::any_of(CurMedFunc->Params, [&](const MedVar &Param) {
            return Param.Id == Base.Id && Param.RegOff == Base.RegOff &&
                   Param.Size == Base.Size;
          }))
        return getVar(V, Builder);
    }
  }
  return tryResolveCodeAddressValue(V, /*RequireCodeRole=*/true, Builder);
}

} // namespace neverd
