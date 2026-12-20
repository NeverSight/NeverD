//===- MedLLVMNativeItaniumEH.cpp - Native Itanium EH -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Native LLVM landing-pad and invoke lowering for decoded Itanium EH tables.
///
//===----------------------------------------------------------------------===//

#include "MedLLVMEHHelpers.h"

#include "neverd/Common.h"
#include "neverd/backend/DataSymbolMetadata.h"
#include "neverd/backend/DmdCallSites.h"
#include "neverd/backend/ExceptionRewriteContract.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/libc/LibCUnwind.h"
#include "neverd/loader/ExceptionInfo.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Metadata.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

using med_llvm_eh::mdUInt;

namespace {

/// The canonical symbol for each Itanium personality NeverD can lower.  The
/// SJLJ personality is deliberately absent: its call-site table indexes call
/// sites rather than addresses, so nothing in it names code an `invoke` could
/// protect, and `IsCallSiteAddressForm` already reports that.
const char *itaniumPersonalitySymbol(ExceptionPersonality P) {
  switch (P) {
  case ExceptionPersonality::GxxPersonalityV0:
    return "__gxx_personality_v0";
  case ExceptionPersonality::GxxPersonalitySEH0:
    return "__gxx_personality_seh0";
  case ExceptionPersonality::GccPersonalityV0:
    return "__gcc_personality_v0";
  case ExceptionPersonality::GccPersonalitySEH0:
    return "__gcc_personality_seh0";
  case ExceptionPersonality::ObjCPersonalityV0:
    return "__objc_personality_v0";
  case ExceptionPersonality::RustEhPersonality:
    return "rust_eh_personality";
  case ExceptionPersonality::GnatPersonalityV0:
    return "__gnat_personality_v0";
  case ExceptionPersonality::GnatPersonalitySEH0:
    return "__gnat_personality_seh0";
  case ExceptionPersonality::DmdPersonalityV0:
    return "__dmd_personality_v0";
  case ExceptionPersonality::DRuntimeEhPersonality:
    return "_d_eh_personality";
  case ExceptionPersonality::GdcPersonalityV0:
    return "__gdc_personality_v0";
  case ExceptionPersonality::GdcPersonalitySEH0:
    return "__gdc_personality_seh0";
  default:
    return nullptr;
  }
}

} // namespace

bool MedLLVMEmitter::emitNativeItaniumEH(
    const MedFunc &Func, llvm::Function &LLVMFunc,
    const std::map<int, llvm::BasicBlock *> &OriginalBlockMap) {
  if (!Func.ExceptionMetadata)
    return false;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  const char *PersonalitySymbol = itaniumPersonalitySymbol(EH.Personality);
  if (!PersonalitySymbol || !EH.Itanium || !EH.Itanium->IsCallSiteAddressForm ||
      EH.ParseStatus != ExceptionParseStatus::Complete)
    return false;
  const ItaniumEHInfo &Itanium = *EH.Itanium;

  // Preflight is deliberately data-only.  In particular it does not resolve
  // type-info globals, edit noreturn edges, create unwind blocks, or
  // materialize exceptional phi copies.  A false return therefore leaves the
  // ordinary CFG exactly as the emitter built it.
  if (!EH.CodeRange.isValid())
    return false;

  // The native addresses below are related to LLVM blocks through this map.
  // Treat it as a bijection over the recovered source blocks: silently
  // skipping a duplicate id, a missing entry, or two ids naming one LLVM block
  // can otherwise attach an invoke to the wrong predecessor.
  if (OriginalBlockMap.size() != Func.Blocks.size())
    return false;
  std::set<int> SourceBlockIDs;
  std::set<const llvm::BasicBlock *> MappedBlocks;
  for (const MedBlock &Block : Func.Blocks) {
    if (!SourceBlockIDs.insert(Block.Id).second)
      return false;
    auto Mapped = OriginalBlockMap.find(Block.Id);
    if (Mapped == OriginalBlockMap.end() || !Mapped->second ||
        Mapped->second->getParent() != &LLVMFunc ||
        !MappedBlocks.insert(Mapped->second).second)
      return false;
  }

  // A row may guard, and land in, the function's cold part as well as its
  // primary range (ColdFragments.cpp): each lies in one part of its code.
  for (const ItaniumCallSite &Site : Itanium.CallSites)
    if (!Site.GuardedRange.isValid() || !EH.ownsCode(Site.GuardedRange))
      return false;

  // Only the DMD source bridge reconstructs the nested LSDA. Native LLVM
  // code generation and other personalities still require a partition.
  std::optional<DmdCallSites> Dmd;
  if (AnalysisRecoveryForSource && TargetArch == Arch::X64 &&
      TargetFormat == BinaryFormat::ELF &&
      EH.Personality == ExceptionPersonality::DmdPersonalityV0) {
    std::string Why;
    Dmd = DmdCallSites::read(EH, Why);
    if (!Dmd || Dmd->Entry != Func.Entry)
      return false;
  }
  if (!Dmd) {
    std::vector<const ItaniumCallSite *> OrderedSites;
    OrderedSites.reserve(Itanium.CallSites.size());
    for (const ItaniumCallSite &Site : Itanium.CallSites)
      OrderedSites.push_back(&Site);
    std::sort(
        OrderedSites.begin(), OrderedSites.end(),
        [](const ItaniumCallSite *Left, const ItaniumCallSite *Right) {
          return std::tie(Left->GuardedRange.Begin, Left->GuardedRange.End) <
                 std::tie(Right->GuardedRange.Begin, Right->GuardedRange.End);
        });
    for (size_t I = 1; I < OrderedSites.size(); ++I)
      if (OrderedSites[I - 1]->GuardedRange.End >
          OrderedSites[I]->GuardedRange.Begin)
        return false;
  }

  std::map<uint64_t, const ItaniumAction *> Actions;
  for (const ItaniumAction &Action : Itanium.Actions)
    if (!Actions.emplace(Action.TableOffset, &Action).second)
      return false;
  std::map<uint64_t, const ItaniumTypeEntry *> Types;
  for (const ItaniumTypeEntry &Type : Itanium.TypeTable)
    if (!Types.emplace(Type.Index, &Type).second)
      return false;
  std::map<uint64_t, const ItaniumExceptionSpec *> Specs;
  for (const ItaniumExceptionSpec &Spec : Itanium.ExceptionSpecs)
    if (!Specs.emplace(Spec.Index, &Spec).second)
      return false;

  enum class ClauseKind : uint8_t { Catch, Filter };
  struct ClausePlan {
    ClauseKind Kind = ClauseKind::Catch;
    std::vector<const ItaniumTypeEntry *> Types;
  };
  struct PadSemantics {
    bool Cleanup = false;
    std::vector<ClausePlan> Clauses;
  };
  auto SameSemantics = [](const PadSemantics &Left, const PadSemantics &Right) {
    if (Left.Cleanup != Right.Cleanup ||
        Left.Clauses.size() != Right.Clauses.size())
      return false;
    for (size_t I = 0; I < Left.Clauses.size(); ++I) {
      const ClausePlan &A = Left.Clauses[I];
      const ClausePlan &B = Right.Clauses[I];
      if (A.Kind != B.Kind || A.Types != B.Types)
        return false;
    }
    return true;
  };
  auto ResolveType = [&](uint64_t Index) -> const ItaniumTypeEntry * {
    auto It = Types.find(Index);
    if (It == Types.end())
      return nullptr;
    const ItaniumTypeEntry *Type = It->second;
    if (!Type->IsCatchAll && Type->TypeInfoSlotVA == 0 && Type->TypeInfoVA == 0)
      return nullptr;
    return Type;
  };
  // rust_eh_personality reads a call site's first action alone (std's
  // interpret_cs_action): a cleanup there is all the pad does, and a catch or
  // a filter there decides the pad whatever follows it.
  const bool FirstActionDecides =
      EH.Personality == ExceptionPersonality::RustEhPersonality;
  auto PlanSemantics = [&](const ItaniumCallSite &Site, PadSemantics &Out) {
    if (!Site.FirstActionOffset) {
      Out.Cleanup = true;
      return true;
    }
    std::set<uint64_t> Visited;
    std::optional<uint64_t> Offset = Site.FirstActionOffset;
    bool FirstCleans = false;
    while (Offset) {
      if (!Visited.insert(*Offset).second)
        return false;
      auto ActionIt = Actions.find(*Offset);
      if (ActionIt == Actions.end())
        return false;
      const ItaniumAction &Action = *ActionIt->second;
      FirstCleans |= Visited.size() == 1 && Action.isCleanup();
      if (Action.isCleanup()) {
        Out.Cleanup = true;
      } else if (Action.isCatch()) {
        const ItaniumTypeEntry *Type =
            ResolveType(static_cast<uint64_t>(Action.TypeFilter));
        if (!Type)
          return false;
        Out.Clauses.push_back({ClauseKind::Catch, {Type}});
      } else {
        if (Action.TypeFilter == std::numeric_limits<int64_t>::min())
          return false;
        const uint64_t SpecIndex = static_cast<uint64_t>(-Action.TypeFilter);
        auto SpecIt = Specs.find(SpecIndex);
        if (SpecIt == Specs.end())
          return false;
        ClausePlan Clause;
        Clause.Kind = ClauseKind::Filter;
        for (uint64_t Index : SpecIt->second->TypeIndices) {
          const ItaniumTypeEntry *Type = ResolveType(Index);
          if (!Type)
            return false;
          Clause.Types.push_back(Type);
        }
        Out.Clauses.push_back(std::move(Clause));
      }
      Offset = Action.NextActionOffset;
    }
    if (Out.Clauses.empty())
      Out.Cleanup = true;
    // The whole chain is read, so a malformed one still fails, and the pad
    // then states its first action only.
    if (FirstActionDecides) {
      Out.Cleanup = FirstCleans;
      Out.Clauses.erase(Out.Clauses.begin() + (FirstCleans ? 0 : 1),
                        Out.Clauses.end());
    }
    return true;
  };

  // Parse every source call-site action chain, including sites not selected by
  // emitted calls.  Unused handlers need no IR block, but malformed source
  // metadata must never be reported as completely lowered.
  std::map<const ItaniumCallSite *, PadSemantics> SiteSemantics;
  for (const ItaniumCallSite &Site : Itanium.CallSites) {
    if (Site.LandingPadVA == 0) {
      if (Site.FirstActionOffset)
        return false;
      continue;
    }
    if (!EH.ownsCode(Site.LandingPadVA))
      return false;
    PadSemantics Semantics;
    if (!PlanSemantics(Site, Semantics))
      return false;
    SiteSemantics.emplace(&Site, std::move(Semantics));
  }

  // Every source CALL that became an LLVM CallInst carries an independent,
  // transient address marker. Validate the complete map before either copy
  // can influence protected-call selection.
  auto MarkedSourceCalls =
      med_llvm_eh::collectExactSourceCallAddresses(LLVMFunc, CallSiteAddrs);
  if (!MarkedSourceCalls)
    return false;

  struct ProtectedCall {
    llvm::CallInst *Call = nullptr;
    int PredId = -1;
    const ItaniumCallSite *Site = nullptr;
  };
  std::vector<ProtectedCall> ProtectedCalls;
  std::set<const llvm::CallInst *> SeenProtectedCalls;

  // A predicated ARM call is emitted in a synthetic effect block rather than
  // in OriginalBlockMap's entry for its source MedBlock.  Recover ownership
  // from the source identity carried by MedIR and the transient LLVM marker,
  // not from the LLVM block that happens to contain the call.  Requiring a
  // one-to-one source address keeps exceptional phi selection exact: two
  // source calls at one address, or two markers claiming one source call,
  // cannot be assigned a predecessor without inventing semantics.
  std::map<va_t, int> SourceCallOwners;
  // A tail transfer is no call of the frame: the frame is gone, or is a part
  // another record describes (a GCC .cold part), while its target runs, so
  // no row of this table and no end of the program covers it.
  std::set<va_t> TailTransfers;
  for (const MedBlock &MedBB : Func.Blocks)
    for (const MedOp &Op : MedBB.Ops) {
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      if (!SourceCallOwners.emplace(Op.Addr, MedBB.Id).second)
        return false;
      if (Op.IsTailCall)
        TailTransfers.insert(Op.Addr);
    }
  std::set<va_t> SeenSourceAddresses;

  auto InnermostSite = [&](va_t Address,
                           bool &Ambiguous) -> const ItaniumCallSite * {
    if (Dmd) {
      const auto I = Dmd->scopeAt(Address);
      Ambiguous = !I;
      return I ? Dmd->Scopes[*I].Site : nullptr;
    }
    const ItaniumCallSite *Best = nullptr;
    uint64_t BestSize = std::numeric_limits<uint64_t>::max();
    Ambiguous = false;
    for (const ItaniumCallSite &Site : Itanium.CallSites) {
      if (!Site.GuardedRange.contains(Address))
        continue;
      const uint64_t Size = Site.GuardedRange.size();
      if (Size < BestSize) {
        Best = &Site;
        BestSize = Size;
        Ambiguous = false;
      } else if (Size == BestSize) {
        Ambiguous = true;
      }
    }
    return Best;
  };

  // A call no row holds ends the program when an exception reaches it, under
  // a personality that says so, where C can tell (callsOutsideTableTerminate);
  // one whose callee cannot unwind never does.
  const bool UncoveredCallsTerminate = libc::callsOutsideTableTerminate(EH);
  auto CalleeMayUnwind = [&](const llvm::CallInst &Call) {
    const auto *Callee = llvm::dyn_cast<llvm::Function>(
        Call.getCalledOperand()->stripPointerCasts());
    if (!Callee)
      return true;
    if (Img) {
      auto Entry = rewrite_source::getOriginalVA(*Callee);
      if (!Entry)
        llvm::consumeError(Entry.takeError());
      else if (*Entry && **Entry)
        return libc::imageCallMayUnwind(*Img, **Entry);
    }
    return libc::externalRoutineMayUnwind(Callee->getName(), TargetFormat);
  };
  std::vector<llvm::CallInst *> TerminatingCalls;

  // Lowering names the invokes and continuations it creates in this order.
  for (const auto &[MarkedCall, Address] :
       med_llvm_eh::sourceCallsInFunctionOrder(LLVMFunc, *MarkedSourceCalls)) {
    auto Owner = SourceCallOwners.find(Address);
    if (Owner == SourceCallOwners.end() ||
        !SeenSourceAddresses.insert(Address).second)
      return false;
    auto *Call = const_cast<llvm::CallInst *>(MarkedCall);
    if (!Call->getParent() || Call->getFunction() != &LLVMFunc)
      return false;
    if (Call->doesNotThrow() || Call->isMustTailCall() ||
        llvm::isa<llvm::IntrinsicInst>(Call) || TailTransfers.count(Address))
      continue;
    bool Ambiguous = false;
    const ItaniumCallSite *Site = InnermostSite(Address, Ambiguous);
    if (Ambiguous)
      return false;
    if (Site && Site->LandingPadVA != 0) {
      if (!SeenProtectedCalls.insert(Call).second)
        return false;
      ProtectedCalls.push_back({Call, Owner->second, Site});
    } else if (!Site && UncoveredCallsTerminate && CalleeMayUnwind(*Call)) {
      TerminatingCalls.push_back(Call);
    }
  }

  const uint64_t RequiredCalls = ProtectedCalls.size();
  if (RequiredCalls == 0 && TerminatingCalls.empty()) {
    LLVMFunc.setMetadata(
        language_eh_md::ItaniumAttachment,
        llvm::MDNode::get(*Ctx, {llvm::MDString::get(*Ctx, PersonalitySymbol),
                                 mdUInt(*Ctx, 0, 32), mdUInt(*Ctx, 0, 32),
                                 mdUInt(*Ctx, 0, 32), mdUInt(*Ctx, 0, 32)}));
    if (!Dmd)
      exception_rewrite::setContract(
          LLVMFunc, exception_rewrite::SourceState::Complete,
          exception_rewrite::LoweringState::Complete);
    return true;
  }

  struct PadPlan {
    va_t Address = 0;
    llvm::BasicBlock *Block = nullptr;
    std::vector<const MedBlock *> PhiTargets;
    PadSemantics Semantics;
    llvm::BasicBlock *UnwindBlock = nullptr;
    std::vector<llvm::Constant *> Clauses;
    // A DMD catch can fall through to an enclosing catch or cleanup
    // according to the class of the exception. The personality chooses.
    std::map<unsigned, llvm::BasicBlock *> OtherLandings;
  };
  struct CallPlan {
    llvm::CallInst *Call = nullptr;
    int PredId = -1;
    PadPlan *Pad = nullptr;
  };
  std::vector<std::unique_ptr<PadPlan>> Pads;
  std::map<const ItaniumCallSite *, PadPlan *> SitePads;
  std::vector<CallPlan> Calls;
  Calls.reserve(ProtectedCalls.size());

  auto ResolveHandler = [&](va_t Address, llvm::BasicBlock *&Block,
                            PadPlan &Pad) {
    const MedBlock *Match = nullptr;
    for (const MedBlock &Candidate : Func.Blocks) {
      if (Candidate.StartAddr != Address)
        continue;
      if (Match)
        return false;
      Match = &Candidate;
    }
    if (!Match)
      return false;
    auto It = OriginalBlockMap.find(Match->Id);
    if (It == OriginalBlockMap.end() ||
        It->second == &LLVMFunc.getEntryBlock() || It->second->isLandingPad())
      return false;
    Block = It->second;
    if (!llvm::is_contained(Pad.PhiTargets, Match))
      Pad.PhiTargets.push_back(Match);
    return true;
  };

  for (const ProtectedCall &Protected : ProtectedCalls) {
    PadPlan *Pad = nullptr;
    auto Known = SitePads.find(Protected.Site);
    if (Known != SitePads.end()) {
      Pad = Known->second;
    } else {
      auto PlannedSemantics = SiteSemantics.find(Protected.Site);
      if (PlannedSemantics == SiteSemantics.end())
        return false;
      PadSemantics Semantics = PlannedSemantics->second;
      for (const std::unique_ptr<PadPlan> &Candidate : Pads)
        if (!Dmd && Candidate->Address == Protected.Site->LandingPadVA &&
            SameSemantics(Candidate->Semantics, Semantics)) {
          Pad = Candidate.get();
          break;
        }
      if (!Pad) {
        auto NewPad = std::make_unique<PadPlan>();
        NewPad->Address = Protected.Site->LandingPadVA;
        NewPad->Semantics = std::move(Semantics);
        if (!ResolveHandler(NewPad->Address, NewPad->Block, *NewPad))
          return false;
        if (Dmd) {
          const auto Index =
              static_cast<unsigned>(Protected.Site - Itanium.CallSites.data());
          for (unsigned I : Dmd->Scopes[Index].Destinations) {
            if (I == Index)
              continue;
            llvm::BasicBlock *Other = nullptr;
            if (!ResolveHandler(Dmd->Scopes[I].Site->LandingPadVA, Other,
                                *NewPad))
              return false;
            NewPad->OtherLandings.emplace(I, Other);
          }
        }
        Pad = NewPad.get();
        Pads.push_back(std::move(NewPad));
      }
      SitePads.emplace(Protected.Site, Pad);
    }

    if (!Protected.Call->getParent() || !Protected.Call->getNextNode() ||
        !Protected.Call->getParent()->getTerminator())
      return false;
    // Before a DMD invocation the chosen pad is still unknown. All its
    // alternatives can take parallel copies if the destinations are
    // distinct SSA slots, keyed as setVar keys them.
    std::set<std::pair<int, int>> Outputs;
    for (const MedBlock *Target : Pad->PhiTargets)
      for (const PhiNode &Phi : Target->Phis)
        for (const auto &[IncomingPred, Incoming] : Phi.Args)
          if (IncomingPred == Protected.PredId &&
              (Phi.Output.isConst() || Phi.Output.Size == 0 ||
               Incoming.Size == 0 ||
               (Pad->PhiTargets.size() > 1 &&
                !Outputs.emplace(Phi.Output.Id, Phi.Output.SSAVer).second)))
            return false;
    Calls.push_back({Protected.Call, Protected.PredId, Pad});
  }
  if (Calls.size() != RequiredCalls)
    return false;

  auto *PtrTy = llvm::PointerType::get(*Ctx, 0);
  auto *I8Ty = llvm::Type::getInt8Ty(*Ctx);
  auto *I32Ty = llvm::Type::getInt32Ty(*Ctx);
  auto *PersonalityTy = llvm::FunctionType::get(I32Ty, {}, true);

  auto typeInfoNameForLLVM = [&](const ItaniumTypeEntry &Entry) {
    llvm::StringRef Name(Entry.TypeName);
    if (!Img || TargetFormat != BinaryFormat::MachO || Name.empty())
      return Name.str();

    bool IsObjectName = false;
    for (const Symbol &Sym : Img->Symbols)
      if (Sym.Addr == Entry.TypeInfoVA && Sym.Name == Name) {
        IsObjectName = true;
        break;
      }
    if (!IsObjectName && Entry.TypeInfoSlotVA != 0) {
      if (auto It = EffectiveImportStorageSlots.find(Entry.TypeInfoSlotVA);
          It != EffectiveImportStorageSlots.end())
        IsObjectName = It->second.Name == Name;
    }
    if (!IsObjectName)
      for (const RelocationEntry &Rel : Img->Relocations)
        if ((Rel.Address == Entry.TypeInfoVA ||
             (Entry.TypeInfoSlotVA != 0 &&
              Rel.Address == Entry.TypeInfoSlotVA)) &&
            Rel.SymbolName == Name) {
          IsObjectName = true;
          break;
        }

    return IsObjectName ? llvm_name::fromObjectSymbol(Name, TargetFormat).str()
                        : Name.str();
  };

  // getOrInsertFunction and GlobalVariable construction can otherwise create
  // bitcasted or auto-renamed symbols after the CFG has already been edited.
  // Check every name and the source identity behind it while preflight is
  // still side-effect free.
  // A personality is referenced, never called, so a function of the name
  // serves whatever type its lifted body has: a whole image lifts the routine
  // its own code names, as Rust's std defines rust_eh_personality, and
  // getOrInsertFunction returns it as it is.
  llvm::GlobalVariable *ImportedPersonalityPlaceholder = nullptr;
  if (llvm::GlobalValue *Existing = Mod->getNamedValue(PersonalitySymbol)) {
    if (!llvm::isa<llvm::Function>(Existing)) {
      auto Placeholder = ImportedSymbolPlaceholders.find(PersonalitySymbol);
      if (Placeholder == ImportedSymbolPlaceholders.end() ||
          Placeholder->second != Existing ||
          !Placeholder->second->isDeclaration() ||
          Placeholder->second->getValueType() != I8Ty)
        return false;
      ImportedPersonalityPlaceholder = Placeholder->second;
    }
  }

  struct TypeInfoIdentity {
    bool IsSlot = false;
    va_t Address = 0;

    bool operator<(const TypeInfoIdentity &Other) const {
      return std::tie(IsSlot, Address) < std::tie(Other.IsSlot, Other.Address);
    }
    bool operator==(const TypeInfoIdentity &Other) const {
      return IsSlot == Other.IsSlot && Address == Other.Address;
    }
  };
  std::map<std::string, TypeInfoIdentity> IdentityByName;
  std::map<TypeInfoIdentity, std::string> NameByIdentity;
  std::set<const ItaniumTypeEntry *> ReferencedTypes;
  for (const std::unique_ptr<PadPlan> &Pad : Pads)
    for (const ClausePlan &Clause : Pad->Semantics.Clauses)
      ReferencedTypes.insert(Clause.Types.begin(), Clause.Types.end());
  for (const ItaniumTypeEntry *Entry : ReferencedTypes) {
    if (Entry->IsCatchAll)
      continue;
    const TypeInfoIdentity Identity{
        Entry->TypeInfoSlotVA != 0,
        Entry->TypeInfoSlotVA != 0 ? Entry->TypeInfoSlotVA : Entry->TypeInfoVA};
    llvm::StringRef DecodedName(Entry->TypeName);
    const bool IsRTTISymbol =
        getItaniumTypeTableEntryKind(EH.Personality) ==
            ItaniumTypeTableEntryKind::CxxRTTI &&
        (DecodedName.starts_with("_ZTI") || DecodedName.starts_with("__ZTI"));
    const std::string Name =
        Identity.IsSlot ? makeNdDataSymbol(Identity.Address)
                        : (IsRTTISymbol ? typeInfoNameForLLVM(*Entry)
                                        : makeNdDataSymbol(Identity.Address));
    auto [NameIt, NewName] = IdentityByName.emplace(Name, Identity);
    if (!NewName && !(NameIt->second == Identity))
      return false;
    auto [IdentityIt, NewIdentity] = NameByIdentity.emplace(Identity, Name);
    if (!NewIdentity && IdentityIt->second != Name)
      return false;
    if (llvm::GlobalValue *Existing = Mod->getNamedValue(Name)) {
      const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Existing);
      // The declaration a data symbol binding made for the same symbol, as for
      // the imported type_info a throw loads from its slot, names it too.
      if (!Global ||
          (Global->getValueType() != I8Ty &&
           !(Global->isDeclaration() && data_symbol::isMarked(*Global))))
        return false;
    }
  }

  // Commit begins here.  Every operation below is total for the preflighted
  // plan, so there is no rollback path and no partially lowered false return.
  auto TypeInfoConstant =
      [&](const ItaniumTypeEntry &Entry) -> llvm::Constant * {
    if (Entry.IsCatchAll)
      return llvm::ConstantPointerNull::get(PtrTy);
    if (Entry.TypeInfoSlotVA != 0) {
      std::string Name = makeNdDataSymbol(Entry.TypeInfoSlotVA);
      llvm::GlobalVariable *GV = Mod->getNamedGlobal(Name);
      if (!GV)
        GV = new llvm::GlobalVariable(*Mod, I8Ty, /*isConstant=*/true,
                                      llvm::GlobalValue::ExternalLinkage,
                                      /*Initializer=*/nullptr, Name);
      return GV;
    }
    if (llvm::Constant *Mapped = tryResolveGlobalData(Entry.TypeInfoVA, 1))
      return Mapped;
    llvm::StringRef DecodedName(Entry.TypeName);
    const bool IsRTTISymbol =
        getItaniumTypeTableEntryKind(EH.Personality) ==
            ItaniumTypeTableEntryKind::CxxRTTI &&
        (DecodedName.starts_with("_ZTI") || DecodedName.starts_with("__ZTI"));
    std::string Name = IsRTTISymbol ? typeInfoNameForLLVM(Entry)
                                    : makeNdDataSymbol(Entry.TypeInfoVA);
    llvm::GlobalVariable *GV = Mod->getNamedGlobal(Name);
    if (!GV)
      GV = new llvm::GlobalVariable(*Mod, I8Ty, /*isConstant=*/true,
                                    llvm::GlobalValue::ExternalLinkage, nullptr,
                                    Name);
    return GV;
  };

  for (const std::unique_ptr<PadPlan> &Pad : Pads) {
    for (const ClausePlan &Clause : Pad->Semantics.Clauses) {
      if (Clause.Kind == ClauseKind::Catch) {
        assert(Clause.Types.size() == 1);
        Pad->Clauses.push_back(TypeInfoConstant(*Clause.Types.front()));
        continue;
      }
      std::vector<llvm::Constant *> Permitted;
      Permitted.reserve(Clause.Types.size());
      for (const ItaniumTypeEntry *Type : Clause.Types)
        Permitted.push_back(TypeInfoConstant(*Type));
      Pad->Clauses.push_back(llvm::ConstantArray::get(
          llvm::ArrayType::get(PtrTy, Permitted.size()), Permitted));
    }
  }

  auto RemoveNoreturnFallthroughs = [](llvm::BasicBlock *PadBlock) {
    llvm::SmallVector<llvm::BasicBlock *, 2> Preds(llvm::pred_begin(PadBlock),
                                                   llvm::pred_end(PadBlock));
    for (llvm::BasicBlock *Pred : Preds) {
      auto *Branch =
          llvm::dyn_cast_or_null<llvm::UncondBrInst>(Pred->getTerminator());
      if (!Branch || Branch->getSuccessor(0) != PadBlock)
        continue;
      bool HasNoreturnCall = false;
      for (llvm::Instruction &Inst : *Pred) {
        if (&Inst == Branch)
          break;
        if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
            Call && Call->doesNotReturn()) {
          HasNoreturnCall = true;
          break;
        }
      }
      if (!HasNoreturnCall)
        continue;
      Branch->eraseFromParent();
      llvm::IRBuilder<> Builder(Pred);
      Builder.CreateUnreachable();
    }
  };

  std::set<llvm::BasicBlock *> CleanedHandlers;
  for (const std::unique_ptr<PadPlan> &Pad : Pads) {
    if (CleanedHandlers.insert(Pad->Block).second)
      RemoveNoreturnFallthroughs(Pad->Block);
    for (const auto &Other : Pad->OtherLandings)
      if (CleanedHandlers.insert(Other.second).second)
        RemoveNoreturnFallthroughs(Other.second);
    Pad->UnwindBlock = llvm::BasicBlock::Create(
        *Ctx, "eh.pad." + llvm::utohexstr(Pad->Address), &LLVMFunc, Pad->Block);
    llvm::IRBuilder<> Builder(Pad->UnwindBlock);
    Builder.CreateBr(Pad->Block);
  }

  auto EmitExceptionalPhiCopies = [&](const CallPlan &Plan) {
    llvm::IRBuilder<> Builder(Plan.Call);
    std::vector<std::pair<MedVar, llvm::Value *>> Pending;
    for (const MedBlock *Target : Plan.Pad->PhiTargets)
      for (const PhiNode &Phi : Target->Phis)
        for (const auto &[IncomingPred, Incoming] : Phi.Args)
          if (IncomingPred == Plan.PredId) {
            llvm::Value *Value =
                getPhiIncomingValue(Incoming, Phi.Output.Size, Builder);
            Pending.emplace_back(Phi.Output, Value);
          }
    for (auto &[Output, Value] : Pending)
      setVar(Output, Value, Builder);
  };

  for (const CallPlan &Plan : Calls) {
    EmitExceptionalPhiCopies(Plan);
    llvm::Instruction *Next = Plan.Call->getNextNode();
    assert(Next && "preflighted call lost its continuation");
    llvm::BasicBlock *CallBlock = Plan.Call->getParent();
    llvm::BasicBlock *Continuation =
        CallBlock->splitBasicBlock(Next, CallBlock->getName() + ".eh.cont");
    llvm::Instruction *OldBranch = CallBlock->getTerminator();
    llvm::SmallVector<llvm::Value *, 8> Args;
    for (llvm::Use &Arg : Plan.Call->args())
      Args.push_back(Arg.get());
    llvm::SmallVector<llvm::OperandBundleDef, 2> Bundles;
    Plan.Call->getOperandBundlesAsDefs(Bundles);
    auto *Invoke = llvm::InvokeInst::Create(
        Plan.Call->getFunctionType(), Plan.Call->getCalledOperand(),
        Continuation, Plan.Pad->UnwindBlock, Args, Bundles,
        Plan.Call->getName(), OldBranch->getIterator());
    Invoke->setCallingConv(Plan.Call->getCallingConv());
    Invoke->setAttributes(Plan.Call->getAttributes());
    Invoke->setDebugLoc(Plan.Call->getDebugLoc());
    Invoke->copyMetadata(*Plan.Call);
    if (Dmd)
      Invoke->setMetadata(
          language_eh_md::DmdCallAttachment,
          llvm::MDNode::get(*Ctx,
                            {mdUInt(*Ctx, Dmd->Entry, 64),
                             mdUInt(*Ctx, MarkedSourceCalls->at(Plan.Call), 64),
                             mdUInt(*Ctx, Plan.Pad->Address, 64)}));
    Plan.Call->replaceAllUsesWith(Invoke);
    CallSiteAddrs.erase(Plan.Call);
    Plan.Call->eraseFromParent();
    OldBranch->eraseFromParent();
  }

  if (ImportedPersonalityPlaceholder)
    ImportedPersonalityPlaceholder->setName(std::string(PersonalitySymbol) +
                                            ".import_data");
  llvm::FunctionCallee Personality =
      Mod->getOrInsertFunction(PersonalitySymbol, PersonalityTy);
  if (ImportedPersonalityPlaceholder) {
    auto *PersonalityFunction =
        llvm::cast<llvm::Function>(Personality.getCallee());
    ImportedPersonalityPlaceholder->replaceAllUsesWith(PersonalityFunction);
    ImportedPersonalityPlaceholder->eraseFromParent();
    ImportedSymbolPlaceholders.erase(PersonalitySymbol);
  }
  LLVMFunc.setPersonalityFn(
      llvm::cast<llvm::Constant>(Personality.getCallee()));
  for (llvm::CallInst *Call : TerminatingCalls)
    Call->setMetadata(language_eh_md::ItaniumTerminateAttachment,
                      llvm::MDNode::get(*Ctx, {}));

  // The source bridge also delivers the chosen scope. The selector is
  // still the original filter, which need not identify a unique landing.
  auto *ResultTy = Dmd ? llvm::StructType::get(PtrTy, I32Ty, I32Ty)
                       : llvm::StructType::get(PtrTy, I32Ty);
  auto &Entry = CurFunc->getEntryBlock();
  llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
  const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
  auto *ExceptionTy = sizeToType(static_cast<uint16_t>(PointerSize));
  // The body's landing-pad reads already made these slots: store into the
  // same ones, or those reads see no producer.
  if (!EHExceptionAlloca && !Pads.empty())
    EHExceptionAlloca =
        AllocBuilder.CreateAlloca(ExceptionTy, nullptr, "eh.exception.slot");
  if (!EHSelectorAlloca && !Pads.empty())
    EHSelectorAlloca =
        AllocBuilder.CreateAlloca(I32Ty, nullptr, "eh.selector.slot");
  for (const std::unique_ptr<PadPlan> &Pad : Pads) {
    llvm::IRBuilder<> Builder(Pad->UnwindBlock, Pad->UnwindBlock->begin());
    auto *LandingPad =
        Builder.CreateLandingPad(ResultTy, Pad->Clauses.size(), "eh.lpad");
    LandingPad->setCleanup(Pad->Semantics.Cleanup);
    for (llvm::Constant *Clause : Pad->Clauses)
      LandingPad->addClause(Clause);
    auto *Exception = Builder.CreateExtractValue(LandingPad, 0, "lp.ex");
    auto *Selector = Builder.CreateExtractValue(LandingPad, 1, "lp.sel");
    Builder.CreateStore(Builder.CreatePtrToInt(Exception, ExceptionTy),
                        EHExceptionAlloca);
    Builder.CreateStore(Selector, EHSelectorAlloca);
    if (!Pad->OtherLandings.empty()) {
      auto *Chosen = Builder.CreateExtractValue(LandingPad, 2, "lp.scope");
      auto *Old = Pad->UnwindBlock->getTerminator();
      auto *Dispatch =
          Builder.CreateSwitch(Chosen, Pad->Block, Pad->OtherLandings.size());
      for (const auto &[Scope, Target] : Pad->OtherLandings)
        Dispatch->addCase(Builder.getInt32(Scope), Target);
      Old->eraseFromParent();
    }
  }

  LLVMFunc.setMetadata(
      language_eh_md::ItaniumAttachment,
      llvm::MDNode::get(*Ctx,
                        {llvm::MDString::get(*Ctx, PersonalitySymbol),
                         mdUInt(*Ctx, Pads.size(), 32), mdUInt(*Ctx, 0, 32),
                         mdUInt(*Ctx, Calls.size(), 32),
                         mdUInt(*Ctx, RequiredCalls, 32)}));
  // Each type entry a catch clause names, with the filter its actions give
  // it, the symbol of its descriptor and the image address the clause names
  // it by (its slot, or the descriptor itself), in type-table order. The
  // address identifies the entry when the constant does not survive: one
  // that only metadata names is dropped once the data it points into is
  // placed in the image's storage.
  std::map<uint64_t, const ItaniumTypeEntry *> CaughtTypes;
  for (const std::unique_ptr<PadPlan> &Pad : Pads)
    for (const ClausePlan &Clause : Pad->Semantics.Clauses)
      if (Clause.Kind == ClauseKind::Catch)
        CaughtTypes.emplace(Clause.Types.front()->Index, Clause.Types.front());
  llvm::SmallVector<llvm::Metadata *, 4> TypeEntries;
  for (const auto &[Index, Entry] : CaughtTypes) {
    llvm::StringRef Name(Entry->TypeName);
    const bool CxxRTTI =
        !Entry->IsCatchAll && getItaniumTypeTableEntryKind(EH.Personality) ==
                                  ItaniumTypeTableEntryKind::CxxRTTI;
    // A descriptor named by its type's name, `15CxxEhProbeError`, is the
    // `_ZTI` object of that type. One of a type with internal linkage, whose
    // name starts with `*`, has no symbol another object can name.
    std::string Symbol;
    if (Dmd)
      Symbol = Name.str();
    else if (CxxRTTI && (Name.starts_with("_ZTI") || Name.starts_with("__ZTI")))
      Symbol = typeInfoNameForLLVM(*Entry);
    else if (CxxRTTI && !Name.empty() && !Name.starts_with("*"))
      Symbol = ("_ZTI" + Name).str();
    TypeEntries.push_back(llvm::MDNode::get(
        *Ctx, {llvm::ConstantAsMetadata::get(TypeInfoConstant(*Entry)),
               mdUInt(*Ctx, Index, 64), llvm::MDString::get(*Ctx, Symbol),
               mdUInt(*Ctx,
                      Entry->IsCatchAll       ? 0
                      : Entry->TypeInfoSlotVA ? Entry->TypeInfoSlotVA
                                              : Entry->TypeInfoVA,
                      64)}));
  }
  if (!TypeEntries.empty())
    LLVMFunc.setMetadata(language_eh_md::ItaniumTypesAttachment,
                         llvm::MDNode::get(*Ctx, TypeEntries));
  // Only the C bridge supplies the third landing-pad result (chosen scope).
  // Keep the native rewrite contract Missing for this source projection.
  if (!Dmd)
    exception_rewrite::setContract(LLVMFunc,
                                   exception_rewrite::SourceState::Complete,
                                   exception_rewrite::LoweringState::Complete,
                                   RequiredCalls, Calls.size(), 0);
  return true;
}

} // namespace neverd
