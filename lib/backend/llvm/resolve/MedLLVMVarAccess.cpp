//===- MedLLVMVarAccess.cpp - Variable materialization ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Variable materialization for MedLLVMEmitter: getVar/setVar and the
/// sub-register write propagation they drive, plus the per-function def/phi
/// index those (and the constant classifiers) walk to find an SSA value's
/// defining op.  The constant pointer/integer classification that getVar
/// consults lives in MedLLVMConstClass.cpp; shared address folding in
/// MedLLVMAddrResolve.cpp; specialized table/global resolution in
/// MedLLVMLiteralTable.cpp, MedLLVMIndexedGlobal.cpp, and
/// MedLLVMCodePtrResolve.cpp; global-data embedding in MedLLVMGlobalData.cpp.
///
//===----------------------------------------------------------------------===//

#include "../../AArch64LinuxAddress.h"
#include "../../ELFLinkNames.h"
#include "../../RelocatedCodePointer.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/llvm/AArch64/LLVMEntryABI.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/X86/LLVMWin64CallStackInput.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/X86/I386PicAddress.h"
#include "neverd/ir/med/X86/X86RepAddresses.h"
#include "neverd/ir/med/X86/X87ControlWord.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

static bool isIncompleteRelocatableConstant(const MedVar &V, Arch TargetArch) {
  if (!V.isConst())
    return false;
  if (V.Provenance == ConstantAddressProvenance::AddressFragment)
    return true;
  if (!isExactAddressProvenance(V.Provenance))
    return false;
  const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
  return V.Size != 0 && PointerSize != 0 && V.Size < PointerSize;
}

static llvm::ConstantInt *rawIntegerConstant(llvm::LLVMContext &Context,
                                             llvm::Type *Type, uint64_t Value) {
  auto *IntType = llvm::cast<llvm::IntegerType>(Type);
  return llvm::ConstantInt::get(
      Context, llvm::APInt(IntType->getBitWidth(), Value,
                           /*isSigned=*/false, /*implicitTrunc=*/true));
}

//===----------------------------------------------------------------------===//
// Definition / PHI index
//
// Per-function map from an SSA value's identity to its defining op / PHI, so
// the constant classifiers and getVar avoid a linear block scan per query.
//===----------------------------------------------------------------------===//

void MedLLVMEmitter::ensureDefPhiIndex() const {
  if (DefPhiIndexFor == CurMedFunc)
    return;
  DefPhiIndexFor = CurMedFunc;
  DefIndex.clear();
  PhiIndex.clear();
  PhiBlocks.clear();
  UniqueBlockIndex.clear();
  CallClobberIndex.clear();
  CallSiteClobberIndex.clear();
  CallOperationIndex.clear();
  UniqueBlockIds = true;
  if (!CurMedFunc)
    return;
  // try_emplace keeps the FIRST op/phi defining each identity, matching the old
  // linear scans' "return the first match" behavior.
  for (const MedBlock &Blk : CurMedFunc->Blocks) {
    UniqueBlockIds &= UniqueBlockIndex.emplace(Blk.Id, &Blk).second;
    for (const MedOp &Op : Blk.Ops) {
      if (!Op.Output.isConst())
        DefIndex.try_emplace(ssaValueKey(Op.Output), &Op);
      if (Op.CallSiteId) {
        auto [It, Inserted] =
            CallOperationIndex.try_emplace(Op.CallSiteId, &Op);
        if (!Inserted)
          It->second = nullptr;
      }
      // A bounded REP's second address is an actual SSA definition too. Only
      // index the address result this owner can prove, not its count/flags.
      for (const MedVar &Output : Op.IntrinsicOutputs)
        if (x86RepConstantAddressOutput(Op, Output, TargetArch))
          DefIndex.try_emplace(ssaValueKey(Output), &Op);
    }
    for (const PhiNode &P : Blk.Phis) {
      PhiBlocks.try_emplace(&P, &Blk);
      if (!P.Output.isConst())
        PhiIndex.try_emplace(ssaValueKey(P.Output), &P);
    }
  }
  for (const MedCallClobber &Clobber : CurMedFunc->CallClobbers) {
    ++CallClobberRecordsIndexed;
    // Emission visits a call's records in their original order, including
    // duplicates. They must not become a unique provenance definition.
    CallSiteClobberIndex[Clobber.CallSiteId].push_back(&Clobber);
    if (Clobber.Value.isConst())
      continue;
    auto [It, Inserted] = CallClobberIndex.try_emplace(
        ssaValueKey(Clobber.Value), IndexedCallClobber{&Clobber, false});
    if (!Inserted)
      It->second.Ambiguous = true;
  }
}

const MedCallClobber *
MedLLVMEmitter::lookupCallClobber(const MedVar &V, bool RequireUnique) const {
  if (V.isConst())
    return nullptr;
  ensureDefPhiIndex();
  const auto It = CallClobberIndex.find(ssaValueKey(V));
  return It == CallClobberIndex.end() || (RequireUnique && It->second.Ambiguous)
             ? nullptr
             : It->second.First;
}

llvm::ArrayRef<const MedCallClobber *>
MedLLVMEmitter::clobbersAtCall(uint32_t CallSiteId) const {
  ensureDefPhiIndex();
  const auto It = CallSiteClobberIndex.find(CallSiteId);
  if (It == CallSiteClobberIndex.end())
    return {};
  return It->second;
}

const MedOp *
MedLLVMEmitter::lookupUniqueCallOperation(uint32_t CallSiteId) const {
  ensureDefPhiIndex();
  const auto It = CallOperationIndex.find(CallSiteId);
  return It == CallOperationIndex.end() ? nullptr : It->second;
}

std::optional<uint64_t>
MedLLVMEmitter::foldAuthenticatedI386PicAddress(const MedVar &Address) const {
  if (!CurMedFunc)
    return std::nullopt;
  const auto Definition = [&](const MedVar &Value) { return lookupDef(Value); };
  const bool Original = usesOriginalImageStorage();
  return foldI386PicAddress(
      *CurMedFunc, Address, Definition,
      [&](const MedOp &Load, std::vector<MedVar> &Sources) {
        // An image mirror normally symbolizes a global base where it is
        // stored. A linked ELF's GOT is different: a private frame slot can
        // hold the old GOT word across a PLT call, while a GOTOFF access
        // belongs to another object. Prove the GOT at every reaching store
        // and relocate the complete address once, at the memory operation.
        if (Original)
          return collectFrameReloadSources(Load, Sources);
        const auto GOT =
            Img ? Img->linkedI386GlobalOffsetTable() : std::nullopt;
        if (!GOT || !collectFrameReloadSources(Load, Sources))
          return false;
        return llvm::all_of(Sources, [&](const MedVar &Stored) {
          return foldI386PicAddress(*CurMedFunc, Stored, Definition) == GOT;
        });
      });
}

const MedOp *MedLLVMEmitter::lookupDef(const MedVar &V) const {
  if (V.isConst() || (CurMedFunc && CurMedFunc->SkippedSSA))
    return nullptr;
  ensureDefPhiIndex();
  auto It = DefIndex.find(ssaValueKey(V));
  return It == DefIndex.end() ? nullptr : It->second;
}

const PhiNode *MedLLVMEmitter::lookupPhi(const MedVar &V) const {
  if (V.isConst() || (CurMedFunc && CurMedFunc->SkippedSSA))
    return nullptr;
  ensureDefPhiIndex();
  auto It = PhiIndex.find(ssaValueKey(V));
  return It == PhiIndex.end() ? nullptr : It->second;
}

const MedBlock *MedLLVMEmitter::lookupPhiBlock(const PhiNode *Phi) const {
  ensureDefPhiIndex();
  auto It = PhiBlocks.find(Phi);
  return It == PhiBlocks.end() ? nullptr : It->second;
}

const std::map<int, const MedBlock *> *
MedLLVMEmitter::uniqueBlocksById() const {
  ensureDefPhiIndex();
  return UniqueBlockIds ? &UniqueBlockIndex : nullptr;
}

//===----------------------------------------------------------------------===//
// Variable access
//===----------------------------------------------------------------------===//

bool MedLLVMEmitter::getVarHasDirectDataSymbolizationIntent(
    uint64_t Val, uint16_t Size) const {
  // Untagged zero remains the null/scalar value even when a distinct exact
  // relocation occurrence authenticates data at VA 0 in the same image.
  // GPIO registers overlap the cartridge segment, but their physical
  // addresses must never become a reference to a global array.
  if (!Img || Val == 0 ||
      (Img->ARMGameBoyAdvance && Img->mayAccessDeviceMemory(Val, 1)))
    return false;
  unsigned PtrSize = getTargetRegInfo(TargetArch).PointerSize;
  bool IsPointerWidth = Size == 0 || PtrSize == 0 || Size >= PtrSize;
  bool LoaderProven =
      ((Img->RelocDataAddrs.count(Val) || Img->RodataAnchorSeg.count(Val)) &&
       !constValueUsedAsInteger(Val) && !addrInCodePtrMirrorRun(Val)) ||
      (constIsRodataEndPointer(Val) && !constValueUsedAsInteger(Val) &&
       !addrInCodePtrMirrorRun(Val)) ||
      constIsWritableRunEndPointer(Val);
  bool Candidate =
      (IsPointerWidth && Val > limits::kMinGlobalDataAddr) || LoaderProven;
  if (!Candidate)
    return false;

  // Executable and mutable segments are collision-prone: a large arithmetic
  // immediate may merely land inside them. Match getVar's pointer-use gate so
  // the shared predicate describes the value that is actually emitted.
  const Segment *Seg = Img->getSegmentFor(Val);
  if ((!Seg || !Seg->isReadable()) && !LoaderProven)
    return false;
  // A value match in a zero-based per-CPU template is not a flat address.
  // Explicit relocations are handled before this value-only classifier.
  if (Seg && !Seg->VA && isLinkedPerCpuOffset(*Img, Val))
    return false;
  bool Collidable = Seg && (Seg->isExecutable() || isMutableDataSeg(Seg));
  return !Collidable || constUsedAsPointer(Val);
}

bool MedLLVMEmitter::getVarDirectlySymbolizesDataConstant(uint64_t Val,
                                                          uint16_t Size) const {
  return getVarHasDirectDataSymbolizationIntent(Val, Size) &&
         canResolveGlobalDataConstant(Val);
}

bool MedLLVMEmitter::getVarSymbolizesDataConstant(uint64_t Val,
                                                  uint16_t Size) const {
  if (getVarDirectlySymbolizesDataConstant(Val, Size))
    return true;
  // Induction-string closure deliberately makes every arm of one walked
  // string pointer share the canonical rodata run.  Its recognizer asks the
  // direct classifier above, so this final closure cannot recurse into itself.
  return isInductionRodataStringBase(Val) && canResolveGlobalDataConstant(Val);
}

bool MedLLVMEmitter::dataOccurrenceSymbolizes(
    const MedVar &V, bool DirectPhiConstantBypassesGetVar) const {
  MedVar Cur = V;
  bool BypassesGetVar = DirectPhiConstantBypassesGetVar && Cur.isConst() &&
                        !isExactAddressProvenance(Cur.Provenance);
  std::set<std::tuple<int, int, int, uint16_t>> Seen;

  while (!Cur.isConst()) {
    auto Key = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                               Cur.Size);
    if (!Seen.insert(Key).second)
      return false;
    const MedOp *Def = lookupDef(Cur);
    if (!Def)
      return false;
    auto Forwarded = pointerPreservingInput(*Def);
    if (!Forwarded || Forwarded->Size != Cur.Size)
      return false;
    Cur = *Forwarded;
    BypassesGetVar = false;
  }

  if (BypassesGetVar)
    return false;

  const unsigned PtrSize = getTargetRegInfo(TargetArch).PointerSize;
  const bool IsPointerWidth =
      Cur.Size == 0 || PtrSize == 0 || Cur.Size >= PtrSize;

  // getVar gives an exact architectural code address precedence over the data
  // routes. Keep data-table ownership audits from mistaking ptrtoint(@func)
  // for a data-global address merely because executable bytes are readable.
  if ((isCodeAddressProvenance(Cur.Provenance) ||
       (Cur.Provenance == ConstantAddressProvenance::Address && Img &&
        Img->isCodeAddress(Cur.ConstVal))) &&
      IsPointerWidth)
    return false;

  uint64_t Address = 0;
  if (isExactAddressProvenance(Cur.Provenance) &&
      resolveMaterializableDataAddress(Cur, Address))
    return true;

  if (Cur.Provenance != ConstantAddressProvenance::Unknown)
    return false;

  if (getVarSymbolizesDataConstant(Cur.ConstVal, Cur.Size))
    return true;

  // The ordinary function-address path also precedes writable/select-peer
  // data materialization in getVar.
  if (IsPointerWidth && Img && Mod &&
      (Cur.ConstVal >= limits::kMinGlobalDataAddr ||
       Img->CodeRefTargets.count(Cur.ConstVal)))
    if (resolveLiftedFunctionEntry(Cur.ConstVal))
      return false;

  if (symbolizesWritableRelocPtr(Cur.ConstVal, Cur.Size))
    return true;
  return IsPointerWidth && symbolizesSelectPeer(Cur.ConstVal);
}

bool MedLLVMEmitter::constantOccurrenceMayRelocate(
    const MedVar &V, bool DirectPhiConstantBypassesGetVar) const {
  if (dataOccurrenceSymbolizes(V, DirectPhiConstantBypassesGetVar))
    return true;

  MedVar Cur = V;
  bool BypassesGetVar = DirectPhiConstantBypassesGetVar && Cur.isConst() &&
                        !isExactAddressProvenance(Cur.Provenance);
  std::set<std::tuple<int, int, int, uint16_t>> Seen;
  while (!Cur.isConst()) {
    auto Key = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                               Cur.Size);
    if (!Seen.insert(Key).second)
      return false;
    const MedOp *Def = lookupDef(Cur);
    if (!Def)
      return false;
    auto Forwarded = pointerPreservingInput(*Def);
    if (!Forwarded || Forwarded->Size != Cur.Size)
      return false;
    Cur = *Forwarded;
    BypassesGetVar = false;
  }
  if (BypassesGetVar)
    return false;

  if (Cur.Provenance == ConstantAddressProvenance::Scalar ||
      Cur.Provenance == ConstantAddressProvenance::AddressFragment)
    return false;

  const unsigned PtrSize = getTargetRegInfo(TargetArch).PointerSize;
  const bool IsPointerWidth =
      Cur.Size == 0 || PtrSize == 0 || Cur.Size >= PtrSize;
  if (!IsPointerWidth || !Img || !Mod)
    return false;

  const bool CodeIntent =
      isCodeAddressProvenance(Cur.Provenance) ||
      (Cur.Provenance == ConstantAddressProvenance::Address &&
       Img->isCodeAddress(Cur.ConstVal)) ||
      (Cur.Provenance == ConstantAddressProvenance::Unknown &&
       Cur.ConstVal != 0 &&
       (Cur.ConstVal >= limits::kMinGlobalDataAddr ||
        Img->CodeRefTargets.count(Cur.ConstVal)));
  if (!CodeIntent)
    return false;
  return resolveLiftedFunctionEntry(Cur.ConstVal) != nullptr;
}

MedLLVMEmitter::ConstantProvenanceSummary
MedLLVMEmitter::summarizeConstantProvenance(const MedVar &V) const {
  // A summary walks afresh with its own budget, so it is the value's alone
  // while the edge and reload analyses it reads are published. Inside an
  // unpublished one, the walk's queries mark that analysis re-entered, so it
  // runs as it always has and keeps nothing.
  const auto Published = [&] {
    return CurMedFunc &&
           !(FeasibleEdgesFor == CurMedFunc &&
             FeasibleEdgeState == FeasibleEdgeCacheState::Building) &&
           FrameReloadSourceState != FrameReloadCacheState::Building;
  };
  if (V.isConst() || !Published())
    return summarizeConstantProvenanceUncached(V);
  if (ConstantProvenanceSummariesFor != CurMedFunc ||
      ConstantProvenanceSummariesGeneration != FrameReloadSourceGeneration) {
    ConstantProvenanceSummariesFor = CurMedFunc;
    ConstantProvenanceSummariesGeneration = FrameReloadSourceGeneration;
    ConstantProvenanceSummaries.clear();
  }
  const AddressProvenanceVarKey Key = addressProvenanceVarKey(V);
  if (auto It = ConstantProvenanceSummaries.find(Key);
      It != ConstantProvenanceSummaries.end())
    return It->second;
  const ConstantProvenanceSummary Summary =
      summarizeConstantProvenanceUncached(V);
  // The walk can start and publish a reload or edge generation of its own;
  // keep only what the generation it ends in would compute again.
  if (Published() && ConstantProvenanceSummariesFor == CurMedFunc &&
      ConstantProvenanceSummariesGeneration == FrameReloadSourceGeneration)
    ConstantProvenanceSummaries.emplace(Key, Summary);
  return Summary;
}

MedLLVMEmitter::ConstantProvenanceSummary
MedLLVMEmitter::summarizeConstantProvenanceUncached(const MedVar &V) const {
  using Model = ConstantProvenanceSummary::ValueModel;
  ++AddressProvenanceWork.ProvenanceSummaries;
  struct Result {
    Model Kind = Model::Unknown;
    bool SawFragment = false;
  };
  using Key = std::tuple<int, int, int, uint16_t>;
  std::map<Key, Result> Memo;
  std::set<Key> Active;
  int Budget = ::neverd::limits::backend::
      kMedLLVMVarAccessMedLLVMEmitterSummarizeConstantProvenanceBudget;

  auto mergeValues = [&](Result A, const MedVar &AV, Result B,
                         const MedVar &BV) {
    Result Out{Model::Mixed, A.SawFragment || B.SawFragment};
    if (A.Kind == B.Kind) {
      Out.Kind = A.Kind;
      return Out;
    }
    // A PHI/SELECT/frame merge does not inherit arithmetic's
    // Unknown+Scalar=>Unknown rule.  The arms are alternative values, so
    // unlike an address plus a displacement they form a mixed occurrence that
    // must not re-enter a value-global pointer heuristic.
    auto isNullScalar = [&](Result R, const MedVar &Value) {
      if (R.Kind != Model::Scalar)
        return false;
      auto Folded = traceValueVA(Value);
      return Folded && *Folded == 0;
    };
    if ((A.Kind == Model::Unknown && isNullScalar(B, BV)) ||
        (B.Kind == Model::Unknown && isNullScalar(A, AV))) {
      Out.Kind = Model::Unknown;
      return Out;
    }
    if ((A.Kind == Model::Address && isNullScalar(B, BV)) ||
        (B.Kind == Model::Address && isNullScalar(A, AV))) {
      Out.Kind = Model::Address;
      return Out;
    }
    return Out;
  };

  std::function<Result(const MedVar &)> evaluate =
      [&](const MedVar &Cur) -> Result {
    if (--Budget < 0)
      // Exhaustion is analysis uncertainty, never evidence that a relocation
      // taint is absent.  Escape audits must fail closed for adversarially deep
      // forwarding chains instead of reopening legacy numeric heuristics.
      return {Model::Mixed, true};
    // A final-CFG GOTPC model certificate turns this exact SSA definition into
    // a scalar zero.  Stop before traversing its call/pop Address seed: the
    // seed is an input to the relocation equation, not address provenance of
    // the certified result or of arithmetic derived from that result.
    if (valueIsAuthenticatedModelZero(Cur))
      return {Model::Scalar, false};
    if (Cur.isConst()) {
      switch (Cur.Provenance) {
      case ConstantAddressProvenance::Unknown:
        return {Model::Unknown, false};
      case ConstantAddressProvenance::Scalar:
        return {Model::Scalar, false};
      case ConstantAddressProvenance::AddressFragment:
        if (isOriginalImagePageAddress(Cur))
          return {Model::Address, false};
        return {Model::AddressFragment, true};
      case ConstantAddressProvenance::Address:
      case ConstantAddressProvenance::DataAddress:
      case ConstantAddressProvenance::CodeAddress:
        if (isIncompleteRelocatableConstant(Cur, TargetArch))
          return {Model::AddressFragment, true};
        return {Model::Address, false};
      }
    }

    Key K = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                            Cur.Size);
    if (auto It = Memo.find(K); It != Memo.end())
      return It->second;
    if (!Active.insert(K).second)
      return {};

    Result Out;
    if (const PhiNode *Phi = lookupPhi(Cur)) {
      bool First = true;
      MedVar Previous;
      for (const auto &[Pred, Arg] : Phi->Args) {
        if (classifyPhiIncomingEdge(*Phi, Pred) ==
            PhiEdgeFeasibility::Infeasible)
          continue;
        Result Arm = evaluate(Arg);
        if (First) {
          Out = Arm;
          Previous = Arg;
          First = false;
        } else {
          Out = mergeValues(Out, Previous, Arm, Arg);
          Previous = Cur;
        }
      }
    } else if (const MedOp *Def = lookupDef(Cur)) {
      if (auto Forwarded = pointerPreservingInput(*Def)) {
        Out = evaluate(*Forwarded);
      } else if (Def->Opcode == NdOp::SELECT && Def->NumInputs >= 3) {
        Result T = evaluate(Def->Inputs[1]);
        Result F = evaluate(Def->Inputs[2]);
        Out = mergeValues(T, Def->Inputs[1], F, Def->Inputs[2]);
      } else if ((Def->Opcode == NdOp::INT_ADD ||
                  Def->Opcode == NdOp::INT_SUB) &&
                 Def->NumInputs >= 2) {
        Result A = evaluate(Def->Inputs[0]);
        Result B = evaluate(Def->Inputs[1]);
        Out.SawFragment = A.SawFragment || B.SawFragment;
        if (A.Kind == Model::Mixed || B.Kind == Model::Mixed) {
          Out.Kind = Model::Mixed;
        } else if (A.Kind == Model::AddressFragment) {
          Out.Kind = B.Kind == Model::Scalar || B.Kind == Model::Unknown
                         ? Model::AddressFragment
                         : Model::Mixed;
        } else if (Def->Opcode == NdOp::INT_ADD &&
                   B.Kind == Model::AddressFragment) {
          Out.Kind = A.Kind == Model::Scalar || A.Kind == Model::Unknown
                         ? Model::AddressFragment
                         : Model::Mixed;
        } else if (A.Kind == Model::Address) {
          if (B.Kind == Model::Address)
            Out.Kind =
                Def->Opcode == NdOp::INT_SUB ? Model::Scalar : Model::Mixed;
          else
            Out.Kind = Model::Address;
        } else if (Def->Opcode == NdOp::INT_ADD && B.Kind == Model::Address) {
          Out.Kind = A.Kind == Model::Address ? Model::Mixed : Model::Address;
        } else if (Def->Opcode == NdOp::INT_SUB && B.Kind == Model::Address) {
          Out.Kind = Model::Mixed;
        } else if (A.Kind == Model::Scalar && B.Kind == Model::Scalar) {
          Out.Kind = Model::Scalar;
        } else {
          Out.Kind = Model::Unknown;
        }
      } else if (Def->Opcode == NdOp::LOAD) {
        std::vector<MedVar> Sources;
        if (collectFrameReloadSources(*Def, Sources) && !Sources.empty()) {
          bool First = true;
          MedVar Previous;
          for (const MedVar &Source : Sources) {
            Result SourceResult = evaluate(Source);
            if (First) {
              Out = SourceResult;
              Previous = Source;
              First = false;
            } else {
              Out = mergeValues(Out, Previous, SourceResult, Source);
              Previous = Cur;
            }
          }
        }
      } else {
        switch (Def->Opcode) {
        case NdOp::INT_AND:
        case NdOp::INT_OR:
        case NdOp::INT_XOR:
        case NdOp::INT_LEFT:
        case NdOp::INT_RIGHT:
        case NdOp::INT_ASHR:
        case NdOp::INT_MULT:
        case NdOp::INT_NEGATE:
        case NdOp::INT_NEG2: {
          bool AllScalar = Def->NumInputs > 0;
          bool AllUnknownOrScalar = Def->NumInputs > 0;
          bool SawFragment = false;
          for (uint8_t I = 0; I < Def->NumInputs; ++I) {
            Result Input = evaluate(Def->Inputs[I]);
            SawFragment |= Input.SawFragment;
            AllScalar &= Input.Kind == Model::Scalar;
            AllUnknownOrScalar &=
                Input.Kind == Model::Unknown || Input.Kind == Model::Scalar;
          }
          Out.SawFragment = SawFragment;
          Out.Kind = AllScalar            ? Model::Scalar
                     : AllUnknownOrScalar ? Model::Unknown
                                          : Model::Mixed;
          break;
        }
        default:
          break;
        }
      }
    }

    Active.erase(K);
    Memo.emplace(K, Out);
    return Out;
  };

  Result Final = evaluate(V);
  return {Final.Kind, Final.SawFragment};
}

bool MedLLVMEmitter::occurrenceHasAddressFragmentTaint(const MedVar &V) const {
  if (V.isConst())
    return isIncompleteRelocatableConstant(V, TargetArch) &&
           !isOriginalImagePageAddress(V);
  if (!CurMedFunc || AddressFragmentTaintFor != CurMedFunc)
    return false;
  return AddressFragmentTaint.count(addressProvenanceVarKey(V)) != 0;
}

static bool frameRangesOverlap(int64_t LeftOffset, uint16_t LeftSize,
                               int64_t RightOffset, uint16_t RightSize) {
  if (LeftSize == 0 || RightSize == 0)
    return true;
  // Ordered signed endpoints can be subtracted in unsigned space without
  // overflow: even INT64_MIN..INT64_MAX has the exact UINT64_MAX distance.
  // This keeps the alias proof portable to MSVC, which has no __int128.
  if (LeftOffset <= RightOffset)
    return static_cast<uint64_t>(RightOffset) -
               static_cast<uint64_t>(LeftOffset) <
           LeftSize;
  return static_cast<uint64_t>(LeftOffset) -
             static_cast<uint64_t>(RightOffset) <
         RightSize;
}

template <typename Check>
bool MedLLVMEmitter::checkFrameReads(bool IncludeEscapes, Check Visit) const {
  if (!CurMedFunc)
    return false;

  // Only a plain LOAD can have a reaching-store proof. A null operation
  // denotes another observer, including an atomic read or an escape.
  const auto Observe = [&](const MedVar &Address, uint16_t Size,
                           const MedOp *Load = nullptr) {
    return !varMayBeFrameAddress(Address) ||
           Visit(canonicalFrameSlotKey(Address), Size, Load);
  };
  if (IncludeEscapes)
    for (const auto &Call : CurMedFunc->CallInfos)
      for (const auto &Arg : Call.Args)
        if (!Observe(Arg, 1))
          return false;
  for (const MedBlock &Block : CurMedFunc->Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (IncludeEscapes && Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          !Observe(Op.Inputs[1], 1))
        return false;
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1 &&
          !Observe(Op.Inputs[0], Op.Output.Size, &Op))
        return false;
    }
  for (const MedBlock &Block : CurMedFunc->Blocks)
    for (const MedOp &Op : Block.Ops) {
      std::optional<uint8_t> AddressInput;
      if (Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
          Op.Opcode == NdOp::ATOMIC_CMPXCHG)
        AddressInput =
            Op.NumInputs >= 1 ? std::optional<uint8_t>(0) : std::nullopt;
      else if (Op.Opcode == NdOp::INTRINSIC)
        AddressInput = atomicIntrinsicAddressInput(Op);
      if (!AddressInput) {
        if (Op.Opcode == NdOp::INTRINSIC)
          for (uint8_t I = 1; I < Op.NumInputs; ++I)
            if (varMayBeFrameAddress(Op.Inputs[I]))
              return false;
        continue;
      }
      uint16_t AccessSize = Op.Output.Size;
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs > 2 &&
          Op.Inputs[0].isConst() &&
          isX86AtomicIntrinsic(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
        AccessSize = Op.Inputs[2].Size;
      else if (*AddressInput == 3)
        AccessSize = 16;
      else if (*AddressInput == 2 && Op.NumInputs > 3 && Op.Inputs[3].isConst())
        AccessSize = static_cast<uint16_t>(Op.Inputs[3].ConstVal);
      else if (*AddressInput == 1 && Op.NumInputs > 2 && Op.Inputs[2].isConst())
        AccessSize = static_cast<uint16_t>(Op.Inputs[2].ConstVal);
      if (!Observe(Op.Inputs[*AddressInput], AccessSize))
        return false;
    }
  return true;
}

bool MedLLVMEmitter::addressFragmentCanStayInLocalFrameSlot(
    const MedVar &SlotAddr, uint16_t StoredSize) const {
  const auto Slot = canonicalFrameSlotKey(SlotAddr);
  if (!Slot || StoredSize == 0 || stackSlotAddressEscapes(SlotAddr))
    return false;

  // A different root or an unknown address may alias the fragment.
  // Every possible read needs an all-path source proof.
  return checkFrameReads(
      false, [&](const auto &Read, uint16_t Size, const MedOp *Load) {
        if (Read && Read->first == Slot->first &&
            !frameRangesOverlap(Slot->second, StoredSize, Read->second, Size))
          return true;
        std::vector<MedVar> Sources;
        return Load && collectFrameReloadSources(*Load, Sources) &&
               !Sources.empty();
      });
}

void MedLLVMEmitter::retainExclusiveFrameReads(
    std::set<const MedOp *> &Loads) const {
  if (Loads.empty())
    return;
  const auto Width = getTargetRegInfo(TargetArch).PointerSize;
  std::map<med_llvm::SlotKey, const MedOp *> Slots;
  for (auto *Load : Loads)
    if (auto Slot = canonicalFrameSlotKey(Load->Inputs[0]))
      Slots.try_emplace(*Slot, Load);
  Loads.clear();
  if (Slots.empty() ||
      Slots.begin()->first.first != Slots.rbegin()->first.first)
    return;

  // Every candidate is one word on the same stack. Look up overlapping
  // words in offset order. A second read at the same offset also removes
  // the first, independently of the order in which they occur.
  std::set<const MedOp *> Seen;
  const auto Check = [&](const auto &Read, uint16_t Size, const MedOp *Load) {
    if (!Read || !Size || Read->first != Slots.begin()->first.first)
      return false;
    const auto Overlaps = [&](const auto &Item) {
      return frameRangesOverlap(Item.first.second, Width, Read->second, Size);
    };
    auto It = Slots.lower_bound(*Read);
    while (It != Slots.begin() && Overlaps(*std::prev(It)))
      --It;
    while (It != Slots.end() && Overlaps(*It)) {
      if (It->second != Load) {
        It = Slots.erase(It);
        continue;
      }
      Seen.insert(Load);
      ++It;
    }
    return !Slots.empty();
  };
  if (!checkFrameReads(true, Check))
    return;
  for (const auto &[Slot, Load] : Slots) {
    std::vector<MedVar> Sources;
    if (Seen.count(Load) && collectFrameReloadSources(*Load, Sources) &&
        !Sources.empty())
      Loads.insert(Load);
  }
}

bool MedLLVMEmitter::rejectEscapingAddressFragment(
    const MedVar &V, const char *SinkDescription) const {
  if (!occurrenceHasAddressFragmentTaint(V))
    return false;
  if (!FatalDataPointerResolution)
    syncError() << "med_llvm_emitter: incomplete relocatable address value "
                << V.display() << " escapes through " << SinkDescription
                << " in " << (CurMedFunc ? CurMedFunc->Name : "<unknown>")
                << "; refusing stale-address fallback\n";
  FatalDataPointerResolution = true;
  return true;
}

bool MedLLVMEmitter::getVarMayRelocateConstant(uint64_t Val,
                                               uint16_t Size) const {
  if (Val == 0)
    return false;
  if (getVarSymbolizesDataConstant(Val, Size) ||
      symbolizesWritableRelocPtr(Val, Size))
    return true;

  unsigned PtrSize = getTargetRegInfo(TargetArch).PointerSize;
  bool IsPointerWidth = Size == 0 || PtrSize == 0 || Size >= PtrSize;
  if (!IsPointerWidth)
    return false;

  if (symbolizesSelectPeer(Val))
    return true;
  if (!Img || !Mod ||
      (Val < limits::kMinGlobalDataAddr && !Img->CodeRefTargets.count(Val)))
    return false;
  return resolveLiftedFunctionEntry(Val) != nullptr;
}

llvm::Value *MedLLVMEmitter::materializeDataRelationConstant(
    uint64_t Val, uint16_t Size, llvm::IRBuilder<> &Builder, uint64_t OwnerVA) {
  // A non-zero hint selects the identity-preserving raw/run representation;
  // the compact unnamed-string form may legally merge equal contents at two
  // original VAs and therefore cannot represent address algebra.
  llvm::Constant *Global = OwnerVA != InvalidVA
                               ? tryResolveOwnedGlobalData(Val, OwnerVA, Size)
                               : tryResolveGlobalData(Val, Size);
  if (Global && (isMIPSN32(TargetArch) || isMIPSEABI(TargetArch)) &&
      Size == 8 && OwnerVA != InvalidVA &&
      mipsPICGPAnchor(*Img, Val) == OwnerVA)
    return Builder.CreateSExt(Builder.CreatePtrToInt(Global, sizeToType(4)),
                              sizeToType(8), "gp");
  if (Global)
    return Builder.CreatePtrToInt(Global, sizeToType(Size), "gdatarel");

  if (!FatalCodePointerResolution && !FatalDataPointerResolution)
    syncError() << "med_llvm_emitter: relocatable data-relation constant 0x"
                << llvm::utohexstr(Val) << " in "
                << (CurMedFunc ? CurMedFunc->Name : "<unknown>")
                << " has no global-data materialization route; refusing "
                   "stale-address fallback\n";
  if (!FatalCodePointerResolution)
    FatalDataPointerResolution = true;
  return llvm::UndefValue::get(sizeToType(Size));
}

llvm::Value *
MedLLVMEmitter::getPhiIncomingConstant(const MedVar &V, uint16_t OutputSize,
                                       llvm::IRBuilder<> &Builder) {
  assert(V.isConst() && "PHI constant materializer requires a constant");
  if (isExactAddressProvenance(V.Provenance))
    return getVar(phiEdgeIdentity(V, OutputSize), Builder);
  return rawIntegerConstant(*Ctx, sizeToType(OutputSize), V.ConstVal);
}

llvm::Value *MedLLVMEmitter::getPhiIncomingValue(const MedVar &V,
                                                 uint16_t OutputSize,
                                                 llvm::IRBuilder<> &Builder) {
  // Every incoming image address uses the same runtime coordinate model as
  // ordinary operands. The mirror mode's raw-VA PHI convention is not valid
  // for a single external original-image span.
  if (usesOriginalImageStorage())
    return getVar(V, Builder);
  // A PHI feeding another PHI is already a relocation-aware runtime value:
  // its predecessor copies materialized every exact code/data arm before
  // storing the selected value in the source PHI's alloca.  Re-proving the
  // complete source merge here incorrectly treats a harmless architectural
  // register state such as PHI(&function, call_result) as one observable code
  // identity. Actual sinks still run the role-aware proof: retaining a dynamic
  // observable value does not establish that every arm is a callable entry.
  if (!V.isConst() && lookupPhi(V))
    return getVar(V, Builder);
  if (codeIdentityOccurrenceMayRelocate(V))
    if (llvm::Value *Code =
            tryResolveCodeAddressValue(V, /*RequireCodeRole=*/false, Builder))
      return Code;
  if (V.isConst())
    return getPhiIncomingConstant(V, OutputSize, Builder);
  return getVar(V, Builder);
}

llvm::Value *MedLLVMEmitter::getRawSegmentOffset(const MedVar &V,
                                                 llvm::IRBuilder<> &Builder) {
  return getRawInteger(V, RawIntegerRole::SegmentOffset, Builder);
}

llvm::Value *MedLLVMEmitter::getRawRepeatCount(const MedVar &V,
                                               llvm::IRBuilder<> &Builder) {
  return getRawInteger(V, RawIntegerRole::RepeatCount, Builder);
}

llvm::Value *MedLLVMEmitter::getRawInteger(const MedVar &V, RawIntegerRole Role,
                                           llvm::IRBuilder<> &Builder) {
  using Key = std::tuple<int, int, int, uint16_t>;
  std::set<Key> Active;
  int Budget = ::neverd::limits::backend::
      kMedLLVMVarAccessMedLLVMEmitterGetRawSegmentOffsetBudget;
  const bool ForCount = Role == RawIntegerRole::RepeatCount;
  const llvm::StringRef Noun = ForCount ? "REP count" : "FS/GS offset";
  const llvm::StringRef Prefix = ForCount ? "REP count" : "FS/GS";
  const llvm::StringRef ANoun = ForCount ? "a REP count" : "an FS/GS offset";
  // A REP count may take a process pointer's runtime bits. The raw constants
  // beside such a pointer are checked once the expression is complete.
  bool SawProcessPointer = false;
  std::vector<const MedVar *> Constants;

  // An integer that cannot be rebuilt exactly refuses its body, not the unit:
  // the first reason is reported, emission stops at the body's next
  // operation, and a unit that names what it leaves out omits the body.
  auto refuse = [&](llvm::Type *Ty,
                    const llvm::Twine &Reason) -> llvm::Value * {
    if (!FatalDataPointerResolution && !FatalCodePointerResolution)
      syncError() << "med_llvm_emitter: " << Reason.str() << " in "
                  << (CurMedFunc ? CurMedFunc->Name : "<unknown>")
                  << "; refusing raw-integer reconstruction\n";
    FatalDataPointerResolution = true;
    return llvm::PoisonValue::get(Ty);
  };
  auto rawConstant = [&](const MedVar &C) -> llvm::Value * {
    if (ForCount)
      Constants.push_back(&C);
    return rawIntegerConstant(*Ctx, sizeToType(C.Size), C.ConstVal);
  };
  auto asInteger = [&](llvm::Value *Value, llvm::IntegerType *Ty,
                       bool Signed) -> llvm::Value * {
    if (!Value || !Value->getType()->isIntegerTy())
      return refuse(Ty, Noun + " depends on a non-integer process pointer");
    if (Value->getType() == Ty)
      return Value;
    return Builder.CreateIntCast(Value, Ty, Signed, "segment_offset_cast");
  };
  // getVar gives a process pointer as a pointer or a ptrtoint. A segment
  // offset is not one. A REP count reads the same register bits whether the
  // value is typed as a pointer or as an integer, as a pointer difference is.
  auto runtimeValue = [&](llvm::Value *Value, llvm::Type *Ty,
                          const llvm::Twine &OffsetReason) -> llvm::Value * {
    if (Value && Value->getType()->isIntegerTy() &&
        !llvm::isa<llvm::PtrToIntInst>(Value))
      return Value;
    if (!ForCount)
      return refuse(Ty, OffsetReason);
    if (Value && Value->getType()->isPointerTy()) {
      SawProcessPointer = true;
      return Builder.CreatePtrToInt(Value, Ty, "rep_count_pointer");
    }
    if (Value && Value->getType()->isIntegerTy()) {
      SawProcessPointer = true;
      return Value;
    }
    return refuse(Ty, Noun + " is neither an integer nor a process pointer");
  };

  std::function<llvm::Value *(const MedVar &)> materialize =
      [&](const MedVar &Cur) -> llvm::Value * {
    if (--Budget < 0)
      return refuse(sizeToType(Cur.Size), Noun + " expression is too deep");
    if (Cur.isConst())
      return rawConstant(Cur);

    Key K = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                            Cur.Size);
    if (!Active.insert(K).second)
      return refuse(sizeToType(Cur.Size),
                    "cyclic " + Noun +
                        " cannot be materialized as a raw integer");
    struct EraseOnExit {
      std::set<Key> &Set;
      Key Value;
      ~EraseOnExit() { Set.erase(Value); }
    } Guard{Active, K};

    if (const PhiNode *Phi = lookupPhi(Cur)) {
      using Model = ConstantProvenanceSummary::ValueModel;
      // The general provenance walk treats a cycle as unknown. Joining
      // that with a nonzero scalar seed is mixed, even for i = phi(C, i-K).
      // Prove this recurrence locally: both the initial value and stride
      // must be raw scalars, and the update must read this exact PHI.
      const auto ScalarRecurrence = [&](const MedVar &Arm) {
        // REP counters can pass through several joins and through the
        // narrow register view used for the update. The stable-offset
        // analysis proves a numeric recurrence including its initializer;
        // a cycle alone, or any relocatable arm, is not such a proof.
        if (ForCount)
          return valueIsStableAddressOffset(Cur);
        if (Arm.isConst() || Phi->Args.size() != 2 || Arm.Size != Cur.Size)
          return false;
        const auto *Step = lookupDef(Arm);
        if (!Step ||
            (Step->Opcode != NdOp::INT_ADD && Step->Opcode != NdOp::INT_SUB) ||
            Step->NumInputs != 2 || Step->Inputs[0] != Cur ||
            Step->Inputs[0].Size != Cur.Size)
          return false;
        const auto Scalar = [&](const MedVar &V) {
          return V.isConst() && V.Size == Cur.Size &&
                 V.Provenance == ConstantAddressProvenance::Scalar;
        };
        return Scalar(Step->Inputs[1]) &&
               llvm::any_of(Phi->Args, [&](const auto &Edge) {
                 return Scalar(Edge.second);
               });
      };
      for (const auto &[Pred, Arg] : Phi->Args) {
        (void)Pred;
        const ConstantProvenanceSummary Summary =
            summarizeConstantProvenance(Arg);
        if ((Summary.Model != Model::Scalar &&
             Summary.Model != Model::Unknown &&
             !(Summary.Model == Model::Mixed && ScalarRecurrence(Arg))) ||
            Summary.SawAddressFragment ||
            constantOccurrenceMayRelocate(
                Arg, /*DirectPhiConstantBypassesGetVar=*/true))
          return refuse(sizeToType(Cur.Size),
                        Noun +
                            " PHI has an unproven or relocatable incoming arm");
      }
      llvm::Value *Value = getVar(Cur, Builder);
      if (!Value || !Value->getType()->isIntegerTy())
        return refuse(sizeToType(Cur.Size),
                      Noun + " PHI was not materialized as an integer");
      return Value;
    }

    const char *LiveInReason =
        "FS/GS live-in offset was inferred as a process pointer";
    const MedOp *Def = lookupDef(Cur);
    if (!Def)
      return runtimeValue(getVar(Cur, Builder), sizeToType(Cur.Size),
                          LiveInReason);

    // SSA construction represents an architectural live-in with a canonical
    // self COPY.  It is a source value, not a recursive expression; following
    // that edge would manufacture a cycle for register-based FS/GS offsets.
    if (Def->Opcode == NdOp::COPY && Def->NumInputs >= 1) {
      const MedVar &Input = Def->Inputs[0];
      const Key InputKey = std::make_tuple(static_cast<int>(Input.Kind),
                                           Input.Id, Input.SSAVer, Input.Size);
      if (InputKey == K)
        return runtimeValue(getVar(Cur, Builder), sizeToType(Cur.Size),
                            LiveInReason);
    }

    auto *OutTy = llvm::cast<llvm::IntegerType>(sizeToType(Cur.Size));
    auto unary = [&](bool Signed) -> llvm::Value * {
      if (Def->NumInputs < 1)
        return refuse(OutTy, "malformed unary " + Noun + " expression");
      return asInteger(materialize(Def->Inputs[0]), OutTy, Signed);
    };
    auto binary = [&](auto Emit) -> llvm::Value * {
      if (Def->NumInputs < 2)
        return refuse(OutTy, "malformed binary " + Noun + " expression");
      llvm::Value *L = asInteger(materialize(Def->Inputs[0]), OutTy, false);
      llvm::Value *R = asInteger(materialize(Def->Inputs[1]), OutTy, false);
      return Emit(L, R);
    };

    switch (Def->Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      return unary(false);
    case NdOp::INT_SEXT:
      return unary(true);
    case NdOp::INT_ADD:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        return Builder.CreateAdd(L, R, "segment_offset_add");
      });
    case NdOp::INT_SUB:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        return Builder.CreateSub(L, R, "segment_offset_sub");
      });
    case NdOp::INT_MULT:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        return Builder.CreateMul(L, R, "segment_offset_mul");
      });
    case NdOp::INT_AND:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        return Builder.CreateAnd(L, R, "segment_offset_and");
      });
    case NdOp::INT_OR:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        return Builder.CreateOr(L, R, "segment_offset_or");
      });
    case NdOp::INT_XOR:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        return Builder.CreateXor(L, R, "segment_offset_xor");
      });
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        // Rebuilding a segment offset must preserve NdOp's saturating
        // shifts, including byte/word x86 shifts with a masked count >= width.
        auto *Limit = llvm::ConstantInt::get(OutTy, OutTy->getBitWidth());
        auto *InRange = Builder.CreateICmpULT(R, Limit);
        auto *Count = Builder.CreateURem(R, Limit);
        auto *Shifted =
            Def->Opcode == NdOp::INT_LEFT
                ? Builder.CreateShl(L, Count, "segment_offset_shl")
                : Builder.CreateLShr(L, Count, "segment_offset_lshr");
        return Builder.CreateSelect(InRange, Shifted,
                                    llvm::ConstantInt::get(OutTy, 0));
      });
    case NdOp::INT_ASHR:
      return binary([&](llvm::Value *L, llvm::Value *R) {
        auto *Limit = llvm::ConstantInt::get(OutTy, OutTy->getBitWidth());
        auto *MaxShift =
            llvm::ConstantInt::get(OutTy, OutTy->getBitWidth() - 1);
        auto *Count =
            Builder.CreateSelect(Builder.CreateICmpULT(R, Limit), R, MaxShift);
        return Builder.CreateAShr(L, Count, "segment_offset_ashr");
      });
    case NdOp::SUBBYTES: {
      if (Def->NumInputs < 2 || !Def->Inputs[1].isConst())
        return refuse(OutTy, "dynamic byte extraction in " + ANoun +
                                 " is unsupported");
      llvm::Value *Source = materialize(Def->Inputs[0]);
      if (!Source->getType()->isIntegerTy())
        return refuse(OutTy, "invalid " + Prefix + " byte-extraction source");
      const uint64_t Shift = Def->Inputs[1].ConstVal * 8;
      if (Shift >= Source->getType()->getIntegerBitWidth())
        return refuse(OutTy, Prefix + " byte extraction is out of range");
      if (Shift)
        Source = Builder.CreateLShr(Source, Shift, "segment_offset_extract");
      return asInteger(Source, OutTy, false);
    }
    case NdOp::SELECT: {
      if (Def->NumInputs < 3)
        return refuse(OutTy, "malformed SELECT in " + ANoun);
      llvm::Value *Cond = getVar(Def->Inputs[0], Builder);
      if (!Cond->getType()->isIntegerTy(1))
        Cond = Builder.CreateICmpNE(Cond,
                                    llvm::ConstantInt::get(Cond->getType(), 0),
                                    "segment_offset_cond");
      llvm::Value *T = asInteger(materialize(Def->Inputs[1]), OutTy, false);
      llvm::Value *F = asInteger(materialize(Def->Inputs[2]), OutTy, false);
      return Builder.CreateSelect(Cond, T, F, "segment_offset_select");
    }
    default:
      // Loads, calls and other value producers already yield runtime integer
      // bits.  They are safe only when their occurrence is not itself a
      // relocation-aware constant forwarder.
      if (constantOccurrenceMayRelocate(Cur))
        return refuse(OutTy,
                      Noun + " depends on a relocatable process address");
      return asInteger(
          runtimeValue(getVar(Cur, Builder), OutTy,
                       Noun + " cannot be represented as a raw integer"),
          OutTy, false);
    }
  };

  llvm::Value *Result = materialize(V);
  // getVar emits these constants raw too unless they name an image address.
  // Such an address beside a process pointer would mix the original and the
  // runtime coordinates in one count.
  if (SawProcessPointer)
    for (const MedVar *C : Constants)
      if (isExactAddressProvenance(C->Provenance) ||
          constantOccurrenceMayRelocate(*C))
        return refuse(Result->getType(),
                      Noun + " mixes a process pointer with an image address");
  return Result;
}

llvm::Value *MedLLVMEmitter::getIncomingParameter(const MedVar &V,
                                                  llvm::IRBuilder<> &Builder) {
  const bool UnwrittenRegister = V.Kind == MedVar::Reg && V.SSAVer < 0;
  llvm::Value *ArgVal = nullptr;
  if ((V.Kind == MedVar::Param || V.Kind == MedVar::Reg) &&
      V.RegOff != kNoParamReg) {
    auto RIt = ParamRegoffMap.find(V.RegOff);
    if (RIt != ParamRegoffMap.end())
      ArgVal = RIt->second;
  }
  if (!ArgVal && !UnwrittenRegister) {
    auto PIt = ParamArgs.find(V.display());
    if (PIt != ParamArgs.end())
      ArgVal = PIt->second;
  }
  if (!ArgVal && PreserveUnknownSourceValues && V.Kind == MedVar::Reg &&
      TargetArch == Arch::AArch64 && llvm::isPowerOf2_32(V.Size) &&
      V.Size <= 8 &&
      getTargetRegInfo(TargetArch).isPlatformRegister(V.RegOff, TargetFormat)) {
    auto &EntryBlock = CurFunc->getEntryBlock();
    llvm::IRBuilder<> Entry(&EntryBlock, EntryBlock.getFirstInsertionPt());
    auto *Type = llvm::FunctionType::get(Entry.getInt64Ty(), false);
    ArgVal = Entry.CreateCall(llvm::InlineAsm::get(Type, "mov $0, x18", "=r",
                                                   /*hasSideEffects=*/true));
    ParamRegoffMap.try_emplace(V.RegOff, ArgVal);
  }
  if (!ArgVal && V.Kind == MedVar::Reg && Img && Img->isArm64e() && V.Size &&
      V.Size <= getTargetRegInfo(TargetArch).PointerSize) {
    ArgVal = readDarwinAArch64EntryRegister(*CurFunc, V.RegOff);
    if (ArgVal)
      ParamRegoffMap.emplace(V.RegOff, ArgVal);
  }
  if (!ArgVal)
    return nullptr;
  const unsigned WantBits = V.Size > 0 ? V.Size * 8 : 64;
  const unsigned ArgBits =
      ArgVal->getType()->isPointerTy()
          ? CurFunc->getParent()->getDataLayout().getPointerTypeSizeInBits(
                ArgVal->getType())
          : ArgVal->getType()->getPrimitiveSizeInBits();
  // The negative SSA sentinel reads the unchanged incoming register. An
  // established argument supplies only its own bits, never an unknown high
  // suffix or the version-zero write on another path.
  auto *WantTy = llvm::IntegerType::get(*Ctx, WantBits);
  llvm::Value *Bits = ArgVal;
  if (ArgVal->getType()->isPointerTy())
    Bits =
        Builder.CreatePtrToInt(ArgVal, llvm::IntegerType::get(*Ctx, ArgBits));
  // A vector/FP argument read through another register-slice width carries
  // its bits, not a numeric conversion of the floating-point value.
  else if (!ArgVal->getType()->isIntegerTy())
    Bits = Builder.CreateBitCast(ArgVal, llvm::IntegerType::get(*Ctx, ArgBits),
                                 "arg_bits");
  if (ArgBits == WantBits)
    return Bits;
  if (ArgBits > WantBits)
    return Builder.CreateTrunc(Bits, WantTy);
  Bits = Builder.CreateZExt(Bits, WantTy);
  if (!UnwrittenRegister)
    return Bits;
  // Transporting the wider register must retain the known low bits. A later
  // slice can discard the unknown suffix; observing that suffix still fails
  // closed in source projection.
  auto *HighTy = llvm::IntegerType::get(*Ctx, WantBits - ArgBits);
  llvm::Value *High =
      PreserveUnknownSourceValues
          ? llvm_source_unknown::create(Builder, HighTy)
          : Builder.CreateFreeze(llvm::PoisonValue::get(HighTy));
  High = Builder.CreateShl(Builder.CreateZExt(High, WantTy), ArgBits);
  return Builder.CreateOr(Bits, High, "incoming_bits");
}

bool MedLLVMEmitter::entryRegisterUnspecified(const MedVar &V) const {
  if (!Dbg || !CurMedFunc || !CurMedFunc->Entry ||
      !getTargetRegInfo(TargetArch)
           .isUnspecifiedAtEntry(V.RegOff, TargetFormat))
    return false;
  // The signature must be the function's own and say how it is called: a
  // routine debug information names without a type, as __chkstk takes its
  // size in RAX, keeps what it reads unrecovered.
  const std::optional<FunctionSym> Source =
      Dbg->resolveFunction(CurMedFunc->Entry);
  return Source && Source->Addr == CurMedFunc->Entry &&
         Source->takesParamsInOrder() && !Source->IsVariadic &&
         (Source->ReturnType || !Source->Params.empty());
}

llvm::Value *MedLLVMEmitter::getVar(const MedVar &V,
                                    llvm::IRBuilder<> &Builder) {
  // Validated mutable source has no image relocation. Its constants are raw
  // occurrence values; whole-function variable roles are not SSA evidence.
  if (CurMedFunc && CurMedFunc->SkippedSSA && V.isConst())
    return rawIntegerConstant(*Ctx, sizeToType(V.Size), V.ConstVal);
  if (V.Kind == MedVar::Unspecified ||
      (V.Kind == MedVar::Reg && V.SSAVer < 0)) {
    if (V.Kind == MedVar::Reg)
      if (auto *Parameter = getIncomingParameter(V, Builder))
        return Parameter;
    // No established parameter covers this register view. Explicitly
    // unspecified state never becomes a parameter merely by sharing its
    // register; neither a zero fill nor another path's definition is valid.
    auto *Type = llvm::Type::getIntNTy(*Ctx, std::max<unsigned>(V.Size, 1) * 8);
    if (PreserveUnknownSourceValues) {
      if (auto Input = Win64CallStackInput::from(V))
        return llvm_win64_call_stack::create(Builder, *Input);
      if (V.Kind != MedVar::Reg || !entryRegisterUnspecified(V))
        return llvm_source_unknown::create(Builder, Type);
    }
    return Builder.CreateFreeze(llvm::PoisonValue::get(Type));
  }
  if (V.Kind == MedVar::SEHExceptionCode) {
    // The native SEH lowering stores the handler's catch pad code here.
    // Without it no edge reaches the handler, so this read is unreachable.
    llvm::AllocaInst *&Slot = SEHExceptionCodeSlots[V.ConstVal];
    if (!Slot) {
      auto &Entry = CurFunc->getEntryBlock();
      llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
      Slot = AllocBuilder.CreateAlloca(llvm::Type::getInt32Ty(*Ctx), nullptr,
                                       "seh.exception_code.slot");
    }
    llvm::Value *Code = Builder.CreateLoad(llvm::Type::getInt32Ty(*Ctx), Slot,
                                           "exception_code");
    auto *WantedTy = sizeToType(V.Size);
    if (Code->getType() != WantedTy)
      Code = WantedTy->getIntegerBitWidth() < 32
                 ? Builder.CreateTrunc(Code, WantedTy)
                 : Builder.CreateZExt(Code, WantedTy);
    return Code;
  }
  if (V.Kind == MedVar::EHException || V.Kind == MedVar::EHSelector) {
    auto &Entry = CurFunc->getEntryBlock();
    llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
    const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
    llvm::Type *StorageTy = V.Kind == MedVar::EHException
                                ? sizeToType(static_cast<uint16_t>(PointerSize))
                                : llvm::Type::getInt32Ty(*Ctx);
    llvm::AllocaInst *&Slot =
        V.Kind == MedVar::EHException ? EHExceptionAlloca : EHSelectorAlloca;
    if (!Slot)
      Slot = AllocBuilder.CreateAlloca(StorageTy, nullptr,
                                       V.Kind == MedVar::EHException
                                           ? "eh.exception.slot"
                                           : "eh.selector.slot");
    llvm::Value *Value = Builder.CreateLoad(
        StorageTy, Slot,
        V.Kind == MedVar::EHException ? "eh_exception" : "eh_selector");
    auto *WantedTy = sizeToType(V.Size);
    if (Value->getType() != WantedTy) {
      unsigned Have = Value->getType()->getIntegerBitWidth();
      unsigned Want = WantedTy->getIntegerBitWidth();
      // The personality widens the selector, an int, with its sign.
      Value = Have > Want ? Builder.CreateTrunc(Value, WantedTy)
              : V.Kind == MedVar::EHSelector
                  ? Builder.CreateSExt(Value, WantedTy)
                  : Builder.CreateZExt(Value, WantedTy);
    }
    return Value;
  }

  if (V.isConst()) {
    constexpr uint64_t kMinGlobalDataAddr = limits::kMinGlobalDataAddr;
    unsigned PtrSz = getTargetRegInfo(TargetArch).PointerSize;
    // ConstVal stores the raw low Size-byte bit pattern.  It may therefore be
    // represented as a sign-extended uint64_t (for example an i386 -20
    // displacement).  ConstantInt's uint64_t overload requires the value to
    // fit the destination width and asserts on that representation, so every
    // raw numeric exit from this classifier must truncate explicitly.
    auto rawConstant = [&]() -> llvm::ConstantInt * {
      return rawIntegerConstant(*Ctx, sizeToType(V.Size), V.ConstVal);
    };
    // A continuation a Microsoft catch funclet returns is a number its
    // parent's switch compares (emitSourceMsvcCxx), not an address into the
    // image the C reads.
    if (isSourceMsvcContinuation(V.ConstVal))
      return rawConstant();
    // A pointer-width constant above the heuristic threshold, or one the
    // loader proved is a relocation target inside read-only data, is a real
    // pointer rather than an integer literal — resolve it to the embedded
    // global.  Requiring pointer width on the heuristic-only path keeps narrow
    // arithmetic immediates such as an x86-64 `and r32, 0x2000` from becoming
    // pointers when their value happens to fall inside a large rodata run.  The
    // relocation set
    // catches low-VA rodata bases (e.g. an i386 GOTOFF `.rodata` base walked by
    // an induction pointer) that the bare numeric threshold cannot tell apart
    // from a small integer.  EXCEPTION: a value that the function also uses as
    // a genuine integer (a loop bound / counter that happens to equal a rodata
    // VA, e.g. i386 trip count 160 == `.rodata` chunk VA 0xA0) must stay an
    // integer; such collisions are detected per-function and excluded. An
    // induction-pointer rodata C-string base is symbolized UNCONDITIONALLY —
    // including the advance arm's `base + k` constant the relocation set never
    // lists — so both PHI arms become the SAME canonical rodata run pointer
    // (paired with the string→run routing in tryResolveGlobalData and the plain
    // load in tryResolveInductionGlobalPtr).  Otherwise the reset arm (a reloc
    // target) is a recompiled VA while the advance arm stays an original VA,
    // and the merged pointer corrupts whichever model resolves it. A
    // reloc-target rodata VA that sits inside a code-pointer mirror RUN (a
    // `.rodata` chain tail contiguous with a `.data.rel.ro` pointer table) is
    // kept as the raw original VA — exactly like the `.data.rel.ro` head nodes,
    // which the loader never records in RelocDataAddrs.  Its access is re-
    // symbolized through the mirror as `mirror + (VA - runStart)`; redirecting
    // it here to a separate per-segment rodata global instead would make an
    // i386 PIC stack table of node pointers mix two addressing models and
    // corrupt the mirror-relative load (the head nodes raw, the rodata tail
    // recompiled).
    auto failUnresolvableDataConstant = [&]() -> llvm::Value * {
      if (!FatalCodePointerResolution && !FatalDataPointerResolution)
        syncError() << "med_llvm_emitter: relocatable data constant 0x"
                    << llvm::utohexstr(V.ConstVal) << " in " << CurMedFunc->Name
                    << " has no global-data materialization route; refusing "
                       "stale-address fallback\n";
      if (!FatalCodePointerResolution)
        FatalDataPointerResolution = true;
      return llvm::UndefValue::get(sizeToType(V.Size));
    };
    if (isOriginalImagePageAddress(V))
      return materializeDataRelationConstant(V.ConstVal, V.Size, Builder,
                                             V.ConstVal);
    // A completed ADRP + ADD can name an unaligned one-past linker
    // boundary such as _einittext. Use the preceding region as owner
    // when the boundary itself falls into a gap.
    if (V.Provenance == ConstantAddressProvenance::Address &&
        usesOriginalImageStorage() &&
        linuxLinkerAddress(Img, V.ConstVal, V.Size, V.Provenance,
                           V.AddressOwnerVA)) {
      const bool OnePast =
          (V.ConstVal & 0xfff) && !Img->getSegmentFor(V.ConstVal);
      const va_t Owner = OnePast ? V.ConstVal - 1 : V.ConstVal;
      return materializeDataRelationConstant(V.ConstVal, V.Size, Builder,
                                             Owner);
    }

    // Explicit scalar and remaining page-fragment occurrences never enter the
    // legacy value-global classifier.  A fragment is allowed to exist as an
    // intermediate ADRP/page-base value; escape sinks reject it separately.
    if (V.Provenance == ConstantAddressProvenance::Scalar ||
        V.Provenance == ConstantAddressProvenance::AddressFragment)
      return rawConstant();

    // Explicit provenance owns the occurrence and never falls through to the
    // legacy value-global classifier. Role-neutral Address is resolved only
    // outside executable bytes; executable data and code must be identified
    // by DataAddress/CodeAddress respectively.
    if (isExactAddressProvenance(V.Provenance)) {
      const bool IsPointerWidth = V.Size == 0 || PtrSz == 0 || V.Size >= PtrSz;
      if (!IsPointerWidth)
        return rawConstant();

      if (isCodeAddressProvenance(V.Provenance)) {
        va_t Address = V.ConstVal;
        if (Img && Img->Arch == Arch::ARM) {
          const auto Entry = armCodeConstant(*Img, Address);
          if (!Entry) {
            refuseCodeAddress(V);
            return llvm::UndefValue::get(sizeToType(V.Size));
          }
          Address = *Entry;
        }
        if (Img && (hasCompressedMIPSCode(Img->Mode))) {
          const auto Entry = mips::serializedCodeTarget(*Img, Address);
          if (!Entry)
            throw std::invalid_argument(
                "MIPS copied callable has an invalid mode tag");
          Address = *Entry;
        }
        // A proven callable entry names a function even when surrounding
        // data/code-byte reads use the original image's storage. That storage
        // contract cannot erase a serialized callable's ISA tag.
        llvm::Constant *Code = resolveLinkedAssemblyStorage(V);
        if (!Code)
          Code = resolveImageFunctionEntry(Address);
        // A tagged Thumb pointer normally needs a callable entry. A proven
        // handler continuation instead names an instruction of its parent.
        // Resolve that instruction with the same rules as an untagged one.
        if (!Code && (TargetArch != Arch::ARM || Address == V.ConstVal ||
                      SEHHandlerUnwindTargets.count(Address)))
          Code = resolveImageFunctionAddress(Address);
        if (Code) {
          mips::requireNumericCodePointerSource(Img, Address);
          return Builder.CreatePtrToInt(Code, sizeToType(V.Size),
                                        "codeptr.prov");
        }
        // A string literal among the code is data a symbol names.
        if (llvm::Constant *Literal = resolveSymbolStringLiteral(V.ConstVal))
          return Builder.CreatePtrToInt(Literal, sizeToType(V.Size), "literal");
        refuseCodeAddress(V);
        return llvm::UndefValue::get(sizeToType(V.Size));
      }

      // An original-image view's use sites take a value as this gives it.
      // A role-neutral address of an authenticated function entry is that
      // function there, as an explicit code address is and as constant
      // propagation treats it: its number names nothing in the image that
      // runs.
      if (V.Provenance == ConstantAddressProvenance::Address && Img &&
          usesOriginalImageStorage() && !hasCompressedMIPSCode(Img->Mode) &&
          Img->isCodeAddress(V.ConstVal) &&
          Img->hasAuthenticatedFunctionEntryAt(V.ConstVal))
        if (llvm::Constant *Code = resolveImageFunctionEntry(V.ConstVal))
          return Builder.CreatePtrToInt(Code, sizeToType(V.Size),
                                        "codeptr.entry");

      // Even when the rest of a linked image stays at its original
      // addresses, a literal in the executable mapping needs a data
      // identity in source. A scalar with the same number does not.
      if (V.Provenance == ConstantAddressProvenance::Address && Img &&
          Img->DataInCode.count(V.ConstVal) && !isSlotTableInCode(V.ConstVal))
        if (auto *Literal = resolveSymbolStringLiteral(V.ConstVal))
          return Builder.CreatePtrToInt(Literal, sizeToType(V.Size), "literal");

      if (V.Provenance == ConstantAddressProvenance::Address && Img &&
          !usesOriginalImageStorage() && Img->isCodeAddress(V.ConstVal) &&
          !isSlotTableInCode(V.ConstVal)) {
        // A role-neutral architectural PC is also used as the numeric base of
        // ARM switch/literal expressions.  Eagerly turning every such COPY
        // into blockaddress changes arithmetic semantics and can leave an
        // in-memory BlockAddress owned by a different cloning context.  Code
        // and data use sites own that decision; only an explicit CodeAddress
        // is materialized above, and the table a value dispatch reads in its
        // code is data below.
        return rawConstant();
      }

      // A static Go closure holds its function's entry, which printed C
      // holds no code at: its C word holds the translated function.
      if (llvm::Constant *FuncValue = sourceGoFuncValue(V.ConstVal))
        return Builder.CreatePtrToInt(FuncValue, sizeToType(V.Size),
                                      "go.funcval");

      uint64_t Address = 0;
      uint64_t OwnerVA = InvalidVA;
      if (resolveMaterializableDataAddress(V, Address, &OwnerVA))
        return materializeDataRelationConstant(Address, V.Size, Builder,
                                               OwnerVA);
      // The shared owner keeps immutable pointer-table addresses deferred;
      // complete mutable mirrors already materialized their runtime identity.
      if (V.Provenance == ConstantAddressProvenance::Address)
        return rawConstant();
      return failUnresolvableDataConstant();
    }
    // A relocated image names none of its objects by a constant without
    // address provenance (constantNamesNoImageObject): its number stays.
    if (constantNamesNoImageObject(V))
      return rawConstant();
    if (getVarSymbolizesDataConstant(V.ConstVal, V.Size)) {
      // A constant that falls in an EXECUTABLE segment is a genuine pointer
      // only when it actually reaches a memory-access address — a
      // `.text`-embedded literal-pool load on ARM32.  An integer that merely
      // collides with a
      // `.text` VA (an AND mask / shift amount equal to a code offset, e.g.
      // 0x2000 inside an 11 KB `.text`) must stay an integer; symbolizing it to
      // a code-segment global corrupts the value after relink (the #456/#499
      // small-constant-collides-with-a-segment-VA family, executable arm).
      // Non-executable rodata/data pointers are unaffected.
      // A constant in an EXECUTABLE segment, or in a MUTABLE .bss/.data segment
      // whose VA range extends past the pointer-heuristic threshold, is a
      // genuine pointer only when it actually reaches a memory-access address.
      // A large `static` array in a relocatable .o sits at a low VA but spans
      // well past kMinGlobalDataAddr, so an integer that merely collides with
      // that range — an AArch64/ARM byte-offset loop bound `i != sizeof G`
      // landing inside the low-VA `.bss` run, or an AND mask/shift equal to a
      // `.text` offset — must stay an integer; symbolizing it to the segment
      // global corrupts the value after relink (the #456/#499/#512/#521
      // small-constant-collides-with-a- segment-VA family).  Read-only rodata
      // bases are dereferenced (so they pass constUsedAsPointer) or anchored
      // via RelocDataAddrs above, hence unaffected.
      if (auto *Global = tryResolveGlobalData(V.ConstVal))
        return Builder.CreatePtrToInt(Global, sizeToType(V.Size), "gdata");
      return failUnresolvableDataConstant();
    }
    // A constant equal to a function entry whose address was taken (recorded by
    // the loader/lift as a code reference, or above the heuristic VA threshold)
    // is a function pointer materialized by `lea rip`/`adrp+add`/literal pool —
    // emit a relocatable `ptrtoint @func` so the indirect call through it lands
    // on the recompiled function instead of the stale original VA.  Gating on
    // the recorded target set keeps a genuine integer that merely equals a low
    // function VA (e.g. 0) an integer.
    //
    // A function pointer is materialized at EXACTLY pointer width —
    // `lea`/`adrp` produce a whole register-sized address, never a sub-word. So
    // a constant narrower than the pointer cannot be a function pointer; it is
    // a plain integer that merely collides with an address-taken function's
    // entry VA (an `int` call argument `f(0x68)` where a callee happens to sit
    // at VA 0x68, the #456/#459/#499/#518 "small constant collides with a
    // reloc/code target VA" family).  On a 64-bit target the colliding `int` is
    // 4 bytes < 8, so the width guard keeps it an integer; the genuine
    // code-pointer call target is always materialized at the full pointer width
    // and is unaffected.
    if (Img && V.ConstVal != 0 &&
        (V.Size == 0 || PtrSz == 0 || V.Size >= PtrSz) &&
        (V.ConstVal >= kMinGlobalDataAddr ||
         Img->CodeRefTargets.count(V.ConstVal))) {
      if (llvm::Function *F = resolveLiftedFunctionEntry(V.ConstVal)) {
        mips::requireNumericCodePointerSource(Img, V.ConstVal);
        return Builder.CreatePtrToInt(F, sizeToType(V.Size), "fnptr");
      }
    }
    // A constant the loader proved is a taken address `&G` inside a WRITABLE
    // .data/.bss segment is symbolized to the same whole-segment writable run
    // the indexed accesses use (tryResolveGlobalData -> embedWritableRun), so a
    // &G broadcast into a SIMD lane (clang's `tab[i]=&G` vectorization) carries
    // a relocatable @G that survives relinking instead of the stale original
    // VA.
    if (symbolizesWritableRelocPtr(V.ConstVal, V.Size)) {
      if (auto *Global = tryResolveGlobalData(V.ConstVal))
        return Builder.CreatePtrToInt(Global, sizeToType(V.Size), "wgdata");
      return failUnresolvableDataConstant();
    }
    // A pointer-SELECT peer of an already-symbolized same-segment global —
    // `cond ? &A : &B` where &B relocates but &A is a PC-relative-only (AArch64
    // ADRP) sibling the loader left out of WritableRelocDataAddrs.  Symbolizing
    // it keeps both arms on one addressing model (gated inside on
    // used-as-pointer
    // + not a walked base).
    if (V.Size == 0 || PtrSz == 0 || V.Size >= PtrSz)
      if (symbolizesSelectPeer(V.ConstVal)) {
        if (auto *Global = tryResolveGlobalData(V.ConstVal))
          return Builder.CreatePtrToInt(Global, sizeToType(V.Size),
                                        "wgdatapeer");
        return failUnresolvableDataConstant();
      }
    if (!canResolveGlobalDataConstant(V.ConstVal)) {
      const Segment *Seg = Img ? Img->getSegmentFor(V.ConstVal) : nullptr;
      bool AnchoredIntent = Img && Img->RodataAnchorSeg.count(V.ConstVal) &&
                            !constValueUsedAsInteger(V.ConstVal) &&
                            !addrInCodePtrMirrorRun(V.ConstVal);
      bool ReadableDirectIntent =
          Seg && Seg->isReadable() &&
          getVarHasDirectDataSymbolizationIntent(V.ConstVal, V.Size) &&
          (constUsedAsPointer(V.ConstVal) ||
           (Img && Img->RelocDataAddrs.count(V.ConstVal)));
      bool RodataEndIntent = constIsRodataEndPointer(V.ConstVal) &&
                             !constValueUsedAsInteger(V.ConstVal) &&
                             !addrInCodePtrMirrorRun(V.ConstVal);
      bool WritableIntent =
          Seg && Seg->isReadable() &&
          writableRelocPtrHasSymbolizationIntent(V.ConstVal, V.Size);
      if (AnchoredIntent || ReadableDirectIntent || RodataEndIntent ||
          WritableIntent)
        return failUnresolvableDataConstant();
    }
    // Materialize the constant's raw Size-byte bit pattern.  V.ConstVal carries
    // the value in its low Size*8 bits, so a narrow constant whose top bit is
    // set (e.g. a 4-byte 0x9E3779B9) is larger than the signed range of that
    // width; passing it down the old isSigned int64 path now trips APInt's
    // "not an N-bit signed value" assertion.  Build the APInt at the exact
    // width with implicit truncation so the low bits are taken verbatim —
    // correct for both zero-extended unsigned constants and sign-extended
    // negative ones.
    return rawConstant();
  }

  auto Key = std::make_pair(V.Id, V.SSAVer);

  if (const MedCallClobber *Clobber = lookupCallClobber(V)) {
    auto Alloc = VarAllocs.find(Key);
    assert(Alloc != VarAllocs.end() &&
           "call-clobber storage must be pre-created");
    auto *BaseTy = sizeToType(Clobber->Value.Size);
    llvm::Value *Base = Builder.CreateLoad(BaseTy, Alloc->second,
                                           V.display() + "_call_clobber_v");
    auto *WantTy = sizeToType(V.Size);
    if (Base->getType() != WantTy)
      Base = Builder.CreateZExtOrTrunc(Base, WantTy,
                                       V.display() + "_call_clobber_view");
    return Base;
  }

  auto AllocIt = VarAllocs.find(Key);
  bool HasLocalDef = (AllocIt != VarAllocs.end());

  // An unlowered wide stack read can span adjacent ABI argument slots, as
  // with an i386 SIMD move. n32 has four-byte pointers and eight-byte slots.
  if (V.Kind == MedVar::Param && V.RegOff == kNoParamReg && CurMedFunc) {
    const unsigned Slot = getTargetRegInfo(TargetArch)
                              .integerArgumentLayout(TargetFormat)
                              .SlotBytes;
    if (Slot > 0 && V.Size > Slot && (V.Size % Slot) == 0 &&
        V.Size / Slot <=
            ::neverd::limits::backend::
                kMedLLVMVarAccessMedLLVMEmitterGetVarVSizeSlotLimit) {
      unsigned N = V.Size / Slot;
      bool AllPresent = true;
      for (unsigned K = 0; K < N && AllPresent; ++K) {
        bool Has = false;
        for (const auto &P : CurMedFunc->Params)
          if (P.Kind == MedVar::Param && P.RegOff == kNoParamReg &&
              P.Id == V.Id + static_cast<int>(K) && P.Size == Slot) {
            Has = true;
            break;
          }
        AllPresent = Has;
      }
      if (AllPresent && N > 1) {
        auto *WideTy = sizeToType(V.Size);
        llvm::Value *Acc = nullptr;
        for (unsigned K = 0; K < N; ++K) {
          MedVar Sub;
          Sub.Kind = MedVar::Param;
          Sub.Id = V.Id + static_cast<int>(K);
          Sub.Size = static_cast<uint16_t>(Slot);
          Sub.RegOff = kNoParamReg;
          Sub.TheArch = V.TheArch;
          llvm::Value *Lane = Builder.CreateZExt(getVar(Sub, Builder), WideTy);
          const unsigned LaneIndex =
              archLittleEndian(TargetArch) ? K : N - K - 1;
          if (LaneIndex)
            Lane = Builder.CreateShl(Lane, uint64_t(LaneIndex) * Slot * 8);
          Acc = Acc ? Builder.CreateOr(Acc, Lane) : Lane;
        }
        return Acc;
      }
    }
  }

  // A Param is always a function argument, never a local — resolve it to its
  // incoming LLVM argument before any local-alloca lookup.  A stack parameter's
  // synthetic Id (its argument index) can collide with an unrelated SSA
  // variable's Id, and the alloca for that variable must not shadow the param.
  // Register-backed parameters are keyed by their architectural register:
  // promoted forwarders deliberately share the synthetic Id -1, so their
  // display names are not unique.
  if (V.Kind == MedVar::Param || (!HasLocalDef && V.SSAVer == 0)) {
    if (auto *Parameter = getIncomingParameter(V, Builder))
      return Parameter;
  }

  if (HasLocalDef) {
    auto *LoadedTy = sizeToType(V.Size);
    if (prepareMutableBlockValues(Builder)) {
      assert(AllocIt->second->getAllocatedType() == LoadedTy);
      auto &Cached = MutableBlockValues[Key];
      if (!Cached.Value)
        Cached.Value =
            Builder.CreateLoad(LoadedTy, AllocIt->second, V.display() + "_v");
      assert(Cached.Value->getType() == LoadedTy);
      return Cached.Value;
    }
    return Builder.CreateLoad(LoadedTy, AllocIt->second, V.display() + "_v");
  }

  if (FrameBaseInt && V.Kind == MedVar::Reg && V.SSAVer == 0) {
    uint64_t SpOff = getTargetRegInfo(TargetArch).StackPointer;
    if (SpOff != 0 && V.RegOff == SpOff) {
      unsigned WantBits = V.Size > 0 ? V.Size * 8 : 64;
      auto *Val = FrameBaseInt;
      if (Val->getType()->getIntegerBitWidth() != WantBits) {
        auto *WantTy = llvm::IntegerType::get(*Ctx, WantBits);
        if (Val->getType()->getIntegerBitWidth() > WantBits)
          Val = Builder.CreateTrunc(Val, WantTy);
        else
          Val = Builder.CreateZExt(Val, WantTy);
      }
      return Val;
    }
  }

  // Sub-register fallback: when a small register (e.g. ECX, size=4)
  // has no definition but a larger overlapping register (RCX, size=8)
  // was defined at the same offset, truncate from the larger alloca.
  if (V.Kind == MedVar::Reg && V.Size > 0) {
    const auto &TRI = getTargetRegInfo(TargetArch);
    auto [WideOff, WideSz] = TRI.findWideReg(V.RegOff, V.Size);
    if (WideSz > V.Size && CurMedFunc) {
      for (auto &Blk : CurMedFunc->Blocks) {
        for (auto &Op : Blk.Ops) {
          if (Op.Output.Kind != MedVar::Reg || Op.Output.Size == 0)
            continue;
          if (Op.Output.RegOff == WideOff && Op.Output.Size == WideSz) {
            auto WKey = std::make_pair(Op.Output.Id, Op.Output.SSAVer);
            auto WIt = VarAllocs.find(WKey);
            if (WIt != VarAllocs.end()) {
              auto *WantTy = sizeToType(V.Size);
              auto *WideVal = Builder.CreateLoad(
                  sizeToType(WideSz), WIt->second, V.display() + "_wide");
              return Builder.CreateTrunc(WideVal, WantTy, V.display() + "_sub");
            }
          }
        }
        for (auto &Phi : Blk.Phis) {
          if (Phi.Output.Kind != MedVar::Reg || Phi.Output.Size == 0)
            continue;
          if (Phi.Output.RegOff == WideOff && Phi.Output.Size == WideSz) {
            auto WKey = std::make_pair(Phi.Output.Id, Phi.Output.SSAVer);
            auto WIt = VarAllocs.find(WKey);
            if (WIt != VarAllocs.end()) {
              auto *WantTy = sizeToType(V.Size);
              auto *WideVal = Builder.CreateLoad(
                  sizeToType(WideSz), WIt->second, V.display() + "_wide");
              return Builder.CreateTrunc(WideVal, WantTy, V.display() + "_sub");
            }
          }
        }
      }
    }

    // Pre-collect (once, O(ops)) the allocas that some wider Reg op/phi output
    // at THIS RegOff maps to, so the per-alloca test below is an O(1) set
    // lookup instead of a full-function rescan per alloca (was O(allocas * ops)
    // — the getVar hot path on large NEON functions, e.g. armv48_biggather).
    // The outer VarAllocs iteration order is preserved, so the alloca selected
    // is exactly the one the previous nested scan would have returned.
    const unsigned WantBits = V.Size * 8;
    std::set<llvm::AllocaInst *> WiderRegAllocas;
    if (CurMedFunc) {
      auto collectWider = [&](const MedVar &Out) {
        if (Out.Kind != MedVar::Reg || Out.RegOff != V.RegOff ||
            Out.Size <= V.Size)
          return;
        auto OIt = VarAllocs.find(std::make_pair(Out.Id, Out.SSAVer));
        if (OIt != VarAllocs.end())
          WiderRegAllocas.insert(OIt->second);
      };
      for (auto &Blk : CurMedFunc->Blocks) {
        for (auto &Op : Blk.Ops)
          collectWider(Op.Output);
        for (auto &Phi : Blk.Phis)
          collectWider(Phi.Output);
      }
    }

    for (auto &[AKey, AAlloca] : VarAllocs) {
      (void)AKey;
      auto *AllocTy = AAlloca->getAllocatedType();
      if (!AllocTy->isIntegerTy())
        continue;
      unsigned AllocBits = AllocTy->getIntegerBitWidth();
      if (AllocBits <= WantBits)
        continue;
      if (!WiderRegAllocas.count(AAlloca))
        continue;
      auto *WantTy = sizeToType(V.Size);
      auto *WideVal =
          Builder.CreateLoad(AllocTy, AAlloca, V.display() + "_wide");
      return Builder.CreateTrunc(WideVal, WantTy, V.display() + "_sub");
    }
  }

  // A live-in read of the link register (AArch64 x30 / ARM LR) used as a *data*
  // value is the function's return address — `__builtin_return_address(0)`.  A
  // leaf such as `void *ra(void){return __builtin_return_address(0);}` lifts to
  // `mov x0, x30` (x0 = the incoming LR), i.e. a value use of the live-in LR;
  // without modeling it the zero-init fallback below silently yields 0 (so a
  // `ra() != 0` guard wrongly fails).  Materialize `llvm.returnaddress(0)` so
  // the rewritten function returns its own valid, non-null return address.  The
  // intrinsic is pure (memory(none)); where the live-in LR only feeds a dead
  // prologue spill it is folded away by DCE, so this is a no-op outside genuine
  // return-address uses.  x86/x64 keep the return address on the stack
  // (LinkRegister == 0), so isLinkRegister() restricts this to AArch64/ARM;
  // only the full-pointer-width read is the return address.
  if (V.Kind == MedVar::Reg && V.SSAVer == 0) {
    const auto &TRI = getTargetRegInfo(TargetArch);
    if (TRI.isLinkRegister(V.RegOff) && TRI.PointerSize > 0 &&
        V.Size == TRI.addressRegisterBytes()) {
      // `llvm.returnaddress` returns `llvm_anyptr_ty` (overloaded on the result
      // pointer type, matching upstream LLVM), so the concrete `ptr` must be
      // supplied as the overload type — `@llvm.returnaddress.p0(i32 0)`.
      auto *PtrTy = llvm::PointerType::getUnqual(*Ctx);
      auto *RA = Builder.CreateIntrinsic(
          llvm::Intrinsic::returnaddress, {PtrTy},
          {llvm::ConstantInt::get(llvm::Type::getInt32Ty(*Ctx), 0)});
      llvm_value_provenance::markSemanticProducer(*RA);
      auto *Address =
          Builder.CreatePtrToInt(RA, sizeToType(TRI.PointerSize), "retaddr");
      return Builder.CreateSExtOrTrunc(Address, sizeToType(V.Size));
    }
  }

  auto &Entry = CurFunc->getEntryBlock();
  llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
  auto *Ty = sizeToType(V.Size);
  auto *Alloca = AllocBuilder.CreateAlloca(Ty, nullptr, V.display());
  // The x87 control word the function entered with is still the unit's until
  // the function writes one: source output reads it back, as HighC does,
  // rather than leaving it unavailable.  Native output keeps its own entry
  // contract.
  llvm::Value *Initial = nullptr;
  if (!PreserveUnknownSourceValues)
    Initial = llvm::ConstantInt::get(Ty, 0);
  else if (isX87ControlWord(TargetArch, V))
    Initial = emitX87ControlRead(AllocBuilder);
  else if (TargetArch == Arch::X86 && TargetFormat == BinaryFormat::COFF &&
           CurMedFunc && CurMedFunc->CompleteLiftCoverage &&
           !CurMedFunc->SkippedSSA && V.Kind == MedVar::Reg && V.SSAVer == 0 &&
           V.Size == getTargetRegInfo(TargetArch).PointerSize &&
           getTargetRegInfo(TargetArch).isFramePointer(V.RegOff)) {
    // Reading frame 1 on Windows i386 makes the prologue preserve EBP.
    // Its saved word is exactly the register on entry, even if the
    // caller used it for data. Never use it for later SSA versions.
    auto *Frame = AllocBuilder.CreateIntrinsic(llvm::Intrinsic::frameaddress,
                                               {AllocBuilder.getPtrTy()},
                                               {AllocBuilder.getInt32(1)});
    Initial = AllocBuilder.CreatePtrToInt(Frame, Ty);
  } else if (V.Kind == MedVar::Reg && V.SSAVer == 0 &&
             entryRegisterUnspecified(V))
    Initial = AllocBuilder.CreateFreeze(llvm::PoisonValue::get(Ty));
  else
    Initial = llvm_source_unknown::createEntrySeed(
        AllocBuilder, llvm::cast<llvm::IntegerType>(Ty));
  AllocBuilder.CreateStore(Initial, Alloca);
  VarAllocs[Key] = Alloca;
  return Builder.CreateLoad(Ty, Alloca, V.display() + "_v");
}

void MedLLVMEmitter::propagateToSubRegs(uint64_t RegOff, uint16_t WriteSize,
                                        llvm::Value *Val,
                                        llvm::IRBuilder<> &Builder) {
  auto It = SubRegPropMap.find(RegOff);
  if (It == SubRegPropMap.end())
    return;
  unsigned WriteBits = WriteSize * 8;
  for (auto &Info : It->second) {
    if (Info.Bits >= WriteBits)
      continue;
    auto *NarrowTy = llvm::IntegerType::get(*Ctx, Info.Bits);
    llvm::Value *Trunced = Val;
    if (Val->getType()->getIntegerBitWidth() > Info.Bits)
      Trunced = Builder.CreateTrunc(Val, NarrowTy, "subreg_prop");
    else if (Val->getType()->getIntegerBitWidth() < Info.Bits)
      Trunced = Builder.CreateZExt(Val, NarrowTy);
    Builder.CreateStore(Trunced, Info.Alloca);
  }
}

bool MedLLVMEmitter::prepareMutableBlockValues(llvm::IRBuilder<> &Builder) {
  auto *Block = Builder.GetInsertBlock();
  if (!EmittingMutableBody || !Block ||
      Builder.GetInsertPoint() != Block->end()) {
    MutableValueBlock = nullptr;
    MutableBlockValues.clear();
    return false;
  }
  if (MutableValueBlock != Block) {
    MutableBlockValues.clear();
    MutableValueBlock = Block;
  }
  return true;
}

bool MedLLVMEmitter::namesNoCode(const MedVar &V) {
  // getVar's tests in its order, without their effects.
  if (!V.isConst() || !CurMedFunc || CurMedFunc->SkippedSSA ||
      isSourceMsvcContinuation(V.ConstVal) || isOriginalImagePageAddress(V) ||
      !isCodeAddressProvenance(V.Provenance) || !Img ||
      hasCompressedMIPSCode(Img->Mode))
    return false;
  const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
  if (V.Size != 0 && PointerSize != 0 && V.Size < PointerSize)
    return false;
  const auto namesCode = [&](va_t Address) {
    return linkedAssemblyLabel(Img, Address, V.AddressOwnerVA) ||
           resolveImageFunctionEntry(Address) ||
           resolveImageFunctionAddress(Address) ||
           resolveSymbolStringLiteral(Address);
  };
  if (namesCode(V.ConstVal))
    return false;
  // A reader that drops the mode bit of a Thumb pointer finds the code at
  // its instruction (tryResolveCodeAddressValue).
  const va_t Normalized =
      normalizeCodeAddress(V.ConstVal, Img->Arch, Img->Mode);
  return Normalized == V.ConstVal || !namesCode(Normalized);
}

void MedLLVMEmitter::refuseCodeAddress(const MedVar &V) {
  if (!FatalCodePointerResolution && !FatalDataPointerResolution)
    syncError() << "med_llvm_emitter: relocatable code address 0x"
                << llvm::utohexstr(V.ConstVal) << " in " << CurMedFunc->Name
                << " has no lifted code identity; refusing stale-address "
                   "fallback\n";
  FatalCodePointerResolution = true;
}

void MedLLVMEmitter::settleDeferredCodeCopies(
    llvm::ArrayRef<llvm::StoreInst *> EntrySeeds) {
  // A read of the copy's output through its slot, by getVar or another
  // route, wants the value the copy did not store. A reader that follows the
  // copy to its address finds no code there either (namesNoCode).
  for (const DeferredCodeCopy &Copy : DeferredCodeCopies)
    for (const llvm::User *User : Copy.Slot->users())
      if (!llvm::is_contained(EntrySeeds, User)) {
        refuseCodeAddress(Copy.Address);
        return;
      }
}

void MedLLVMEmitter::setVar(const MedVar &V, llvm::Value *Val,
                            llvm::IRBuilder<> &Builder) {
  if (V.isConst() || V.Size == 0)
    return;

  auto Key = std::make_pair(V.Id, V.SSAVer);
  auto It = VarAllocs.find(Key);
  llvm::AllocaInst *Alloca;
  if (It != VarAllocs.end()) {
    Alloca = It->second;
  } else {
    auto &Entry = CurFunc->getEntryBlock();
    llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
    auto *Ty = sizeToType(V.Size);
    Alloca = AllocBuilder.CreateAlloca(Ty, nullptr, V.display());
    VarAllocs[Key] = Alloca;
  }

  auto *TargetTy = sizeToType(V.Size);
  if (Val->getType() != TargetTy) {
    if (Val->getType()->isPointerTy())
      Val = Builder.CreatePtrToInt(Val, TargetTy);
    else if (Val->getType()->isFloatingPointTy() && TargetTy->isIntegerTy()) {
      unsigned FPBits = Val->getType()->getPrimitiveSizeInBits();
      unsigned IntBits = TargetTy->getIntegerBitWidth();
      auto *SameWidthInt = llvm::Type::getIntNTy(*Ctx, FPBits);
      Val = Builder.CreateBitCast(Val, SameWidthInt);
      if (FPBits < IntBits)
        Val = Builder.CreateZExt(Val, TargetTy);
      else if (FPBits > IntBits)
        Val = Builder.CreateTrunc(Val, TargetTy);
    } else if (Val->getType()->isIntegerTy() && TargetTy->isIntegerTy()) {
      if (Val->getType()->getIntegerBitWidth() > TargetTy->getIntegerBitWidth())
        Val = Builder.CreateTrunc(Val, TargetTy);
      else
        Val = Builder.CreateZExt(Val, TargetTy);
    } else if (!Val->getType()->isPointerTy() && !TargetTy->isPointerTy() &&
               Val->getType()->getPrimitiveSizeInBits() ==
                   TargetTy->getPrimitiveSizeInBits()) {
      // Same-width reinterpret (e.g. an FP/vector call result typed <2 x i64>
      // stored into the i128-tracked XMM return register).
      Val = Builder.CreateBitCast(Val, TargetTy);
    } else if (!Val->getType()->isPointerTy() && !TargetTy->isPointerTy() &&
               TargetTy->isIntegerTy() &&
               Val->getType()->getPrimitiveSizeInBits() >
                   TargetTy->getIntegerBitWidth()) {
      // A wide vector/FP value (e.g. a <2 x i64> call result) stored into a
      // narrower register-slice variable (the 8-byte D0 view of V0 when the
      // caller only ever reads the scalar low lane): reinterpret to an integer
      // of the source width and take the low bytes.
      unsigned WBits = Val->getType()->getPrimitiveSizeInBits();
      llvm::Value *AsInt =
          Val->getType()->isIntegerTy()
              ? Val
              : Builder.CreateBitCast(Val, llvm::Type::getIntNTy(*Ctx, WBits));
      Val = Builder.CreateTrunc(AsInt, TargetTy);
    }
  }
  auto *Store = Builder.CreateStore(Val, Alloca);
  if (prepareMutableBlockValues(Builder)) {
    assert(Alloca->getAllocatedType() == Val->getType());
    auto &Cached = MutableBlockValues[Key];
    // Every intervening read used the cached value. Keep producing loads and
    // arithmetic in place, particularly snapshots of observable guest memory.
    if (Cached.LastWrite)
      Cached.LastWrite->eraseFromParent();
    Cached = {Val, Store};
  }

  if (V.Kind == MedVar::Reg && V.Size > 0 && Val->getType()->isIntegerTy()) {
    propagateToSubRegs(V.RegOff, V.Size, Val, Builder);
  }
}

} // namespace neverd
