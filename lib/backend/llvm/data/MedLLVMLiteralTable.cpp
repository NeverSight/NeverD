//===- MedLLVMLiteralTable.cpp - Literal table resolution -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Literal-pool and select-merged read-only table resolution for
/// MedLLVMEmitter.
///
//===----------------------------------------------------------------------===//

#include "MedLLVMFailureSnapshot.h"

#include "neverd/backend/Limits.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Instructions.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {

llvm::Constant *MedLLVMEmitter::tryResolveReadOnlyDataOccurrence(
    const MedVar &Occurrence, uint64_t Address, uint16_t SizeHint) {
  if (!Img)
    return nullptr;
  const unsigned PtrSize = getTargetRegInfo(TargetArch).PointerSize;
  const uint64_t Mask = PtrSize == 0 || PtrSize >= 8
                            ? ~uint64_t(0)
                            : (uint64_t(1) << (PtrSize * 8)) - 1;
  // A 32-bit absolute pointer LOAD is an address-sized bit pattern.  The
  // generic literal tracer sign-extends 4-byte loads because PC-relative
  // displacements also use it; canonicalize this occurrence before applying
  // its exact relocation owner.
  const uint64_t CanonicalAddress = Address & Mask;
  bool OwnerConflict = false;
  std::optional<uint64_t> Owner;
  std::set<DataAddressIdentity> Identities;
  if (recoverAbsoluteDataPointerLoadIdentities(Occurrence, Identities)) {
    for (const DataAddressIdentity &Identity : Identities) {
      if ((Identity.VA & Mask) != CanonicalAddress)
        continue;
      if (Identity.OwnerVA == InvalidVA ||
          (Owner && *Owner != Identity.OwnerVA)) {
        OwnerConflict = true;
        break;
      }
      Owner = Identity.OwnerVA;
    }
    // An authenticated absolute pointer LOAD may never degrade to a
    // value-only lookup, even when legacy input omitted its target owner.
    if (!Owner)
      OwnerConflict = true;
  } else {
    Owner = uniqueDataAddressOwner(Occurrence, CanonicalAddress, OwnerConflict);
  }
  if (OwnerConflict || (CanonicalAddress == 0 && !Owner))
    return nullptr;
  if (Owner) {
    if (!isMaterializableReadOnlyDataAddress(CanonicalAddress, *Owner))
      return nullptr;
    return tryResolveOwnedGlobalData(CanonicalAddress, *Owner, SizeHint);
  }
  if (!isMaterializableReadOnlyDataAddress(CanonicalAddress))
    return nullptr;
  return tryResolveGlobalData(CanonicalAddress, SizeHint);
}

llvm::Value *MedLLVMEmitter::tryResolveLiteralPoolTable(
    const MedVar &AddrVar, uint16_t SizeHint, llvm::IRBuilder<> &Builder) {
  if (!CurMedFunc || !Img || AddrVar.isConst())
    return nullptr;

  const MedOp *Def = lookupDef(AddrVar);
  if (!Def)
    return nullptr;

  // An ARM32 predicated address-add (`addeq r,r,#k`) lowers to a SELECT of two
  // table addresses.  Resolve each arm to its rodata litptr and select between
  // the pointers, so the conditional table index is redirected into the rebuilt
  // rodata global instead of left as raw PC+literal arithmetic (which still
  // points at the original, un-relocated table address).
  if (selectPreservesPointerValues(*Def)) {
    llvm::Value *PT =
        tryResolveLiteralPoolTable(Def->Inputs[1], SizeHint, Builder);
    llvm::Value *PF =
        tryResolveLiteralPoolTable(Def->Inputs[2], SizeHint, Builder);
    if (!PT || !PF)
      return nullptr;
    llvm::Value *Cond = getVar(Def->Inputs[0], Builder);
    if (!Cond)
      return nullptr;
    if (!Cond->getType()->isIntegerTy(1))
      Cond = Builder.CreateICmpNE(
          Cond, llvm::ConstantInt::get(Cond->getType(), 0), "litselc");
    return Builder.CreateSelect(Cond, PT, PF, "litselptr");
  }

  if (Def->NumInputs < 2 ||
      (Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB))
    return nullptr;

  // The base must fold through a literal-pool LOAD (the ARM `ldr rN,[pc]; add
  // rN,pc` idiom); this gates the pattern so direct-const x86/AArch64 tables
  // and stack arrays never reach here.  Decompose the (possibly
  // multi-dimensional) address into the literal-pool base plus runtime index
  // addends.  The index must stay runtime.
  uint64_t Base = 0;
  bool HaveBase = false;
  std::vector<MedVar> IdxTerms;
  if (!collectLiteralPoolBase(AddrVar, Base, HaveBase, IdxTerms) || !HaveBase ||
      IdxTerms.empty())
    return tryResolveSelectBaseLitTable(AddrVar, SizeHint, Builder);

  // A real table index is a data value; a frame-derived addend is stack-pointer
  // arithmetic, not a table access.
  for (const auto &T : IdxTerms)
    if (varIsFrameDerived(T))
      return nullptr;

  // Only redirect into a genuine read-only table at this base, and never when
  // the function indexes-stores to it (a read-write array).
  if (StoredBasesFor != CurMedFunc) {
    StoredBasesFor = CurMedFunc;
    StoredConstBases.clear();
    for (const auto &Blk : CurMedFunc->Blocks)
      for (const auto &Op : Blk.Ops)
        if (Op.Opcode == NdOp::STORE &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.NumInputs >= 1)
          if (auto SB = indexedConstBase(Op.Inputs[0]))
            StoredConstBases.insert(*SB);
  }
  if (StoredConstBases.count(Base))
    return nullptr;

  auto *G = tryResolveReadOnlyDataOccurrence(AddrVar, Base, SizeHint);
  if (!G)
    return nullptr;
  if (auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(G->stripPointerCasts()))
    if (!GV->isConstant())
      return nullptr;

  // Sum the index addends at address width; GEP by the resulting byte offset.
  unsigned AddrBits = AddrVar.Size > 0 ? AddrVar.Size * 8 : 64;
  auto *IdxTy = llvm::IntegerType::get(*Ctx, AddrBits);
  llvm::Value *IdxVal = nullptr;
  for (const auto &T : IdxTerms) {
    llvm::Value *TV = getVar(T, Builder);
    if (!TV)
      return nullptr;
    if (TV->getType()->isPointerTy())
      TV = Builder.CreatePtrToInt(TV, IdxTy);
    else if (TV->getType() != IdxTy)
      TV = Builder.CreateZExtOrTrunc(TV, IdxTy);
    IdxVal = IdxVal ? Builder.CreateAdd(IdxVal, TV, "litidx") : TV;
  }
  if (!IdxVal)
    return nullptr;
  return Builder.CreateGEP(llvm::Type::getInt8Ty(*Ctx), G, IdxVal, "litptr");
}

llvm::Value *MedLLVMEmitter::tryResolveSelectBaseLitTable(
    const MedVar &AddrVar, uint16_t SizeHint, llvm::IRBuilder<> &Builder) {
  if (!CurMedFunc || !Img)
    return nullptr;

  auto findDef = [&](const MedVar &V) { return lookupDef(V); };

  // A two-way pointer select of distinct rodata table bases, in either form:
  //   * a clean SELECT(cond, A, B) — ARM/i386 predicated table-base load; or
  //   * a branchless bitwise blend `(A & m) | (B & ~m)` with m = -zext(cond)
  //     (all-ones iff cond), the x86-64 `cmov` lowering of `cond ? A : B`.
  // Recognize either and report the condition and the two arms (the arm
  // selected when cond is true, then the other).
  struct SelArms {
    MedVar Cond, ArmT, ArmF;
    bool Ok = false;
  };
  auto matchSel = [&](const MedVar &V) -> SelArms {
    const MedOp *Def = findDef(V);
    if (!Def)
      return {};
    if (selectPreservesPointerValues(*Def))
      return {Def->Inputs[0], Def->Inputs[1], Def->Inputs[2], true};
    MedVar Cond, ArmT, ArmF;
    if (isMaskedSelectOr(*Def, Cond, ArmT, ArmF))
      return {Cond, ArmT, ArmF, true};
    return {};
  };

  // Peel the runtime index addends off the add chain down to that select/blend.
  SelArms Sel;
  std::vector<MedVar> IdxTerms;
  std::function<bool(const MedVar &, int)> peel = [&](const MedVar &V,
                                                      int Depth) -> bool {
    if (Depth >
        ::neverd::limits::backend::
            kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectBaseLitTablePeelPeelDepthLimit)
      return false;
    if (SelArms S = matchSel(V); S.Ok) {
      Sel = S;
      return true;
    }
    const MedOp *Def = findDef(V);
    if (!Def)
      return false;
    if ((Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
        Def->NumInputs >= 2) {
      if (peel(Def->Inputs[0], Depth + 1)) {
        if (Def->Output.Size == 0 || Def->Inputs[0].Size == 0 ||
            Def->Output.Size < Def->Inputs[0].Size)
          return false;
        IdxTerms.push_back(Def->Inputs[1]);
        return true;
      }
      if (Def->Opcode == NdOp::INT_ADD && peel(Def->Inputs[1], Depth + 1)) {
        if (Def->Output.Size == 0 || Def->Inputs[1].Size == 0 ||
            Def->Output.Size < Def->Inputs[1].Size)
          return false;
        IdxTerms.push_back(Def->Inputs[0]);
        return true;
      }
    }
    return false;
  };
  if (!peel(AddrVar, 0) || !Sel.Ok || IdxTerms.empty())
    return nullptr;

  for (const auto &T : IdxTerms)
    if (varIsFrameDerived(T))
      return nullptr;

  if (StoredBasesFor != CurMedFunc) {
    StoredBasesFor = CurMedFunc;
    StoredConstBases.clear();
    for (const auto &Blk : CurMedFunc->Blocks)
      for (const auto &Op : Blk.Ops)
        if (Op.Opcode == NdOp::STORE &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.NumInputs >= 1)
          if (auto SB = indexedConstBase(Op.Inputs[0]))
            StoredConstBases.insert(*SB);
  }

  unsigned AddrBits = AddrVar.Size > 0 ? AddrVar.Size * 8 : 64;
  auto *IdxTy = llvm::IntegerType::get(*Ctx, AddrBits);
  llvm::Value *IdxVal = nullptr;
  for (const auto &T : IdxTerms) {
    llvm::Value *TV = getVar(T, Builder);
    if (!TV)
      return nullptr;
    if (TV->getType()->isPointerTy())
      TV = Builder.CreatePtrToInt(TV, IdxTy);
    else if (TV->getType() != IdxTy)
      TV = Builder.CreateZExtOrTrunc(TV, IdxTy);
    IdxVal = IdxVal ? Builder.CreateAdd(IdxVal, TV, "litidx") : TV;
  }
  if (!IdxVal)
    return nullptr;

  // Resolve one select/blend arm to an indexed pointer.  An arm is a base in a
  // read-only data segment reached either through a literal-pool LOAD (ARM/i386
  // `ldr[pc]+pc`) or as a bare rip-relative constant (x86-64 `lea`); or itself
  // a nested select/blend of two such arms — `(c0?(c1?A:B):(c2?C:D))[i]` —
  // resolved recursively into a select of the two indexed pointers.
  std::function<llvm::Value *(const MedVar &, int)> armPtr =
      [&](const MedVar &Arm, int Depth) -> llvm::Value * {
    if (Depth >
        ::neverd::limits::backend::
            kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectBaseLitTableArmPtrDepthLimit)
      return nullptr;
    if (SelArms S = matchSel(Arm); S.Ok) {
      llvm::Value *AT = armPtr(S.ArmT, Depth + 1);
      llvm::Value *AF = armPtr(S.ArmF, Depth + 1);
      if (!AT || !AF)
        return nullptr;
      llvm::Value *C = getVar(S.Cond, Builder);
      if (!C)
        return nullptr;
      if (!C->getType()->isIntegerTy(1))
        C = Builder.CreateICmpNE(C, llvm::ConstantInt::get(C->getType(), 0),
                                 "litselc");
      return Builder.CreateSelect(C, AT, AF, "litselptr");
    }
    bool SawLoad = false;
    bool SawArithmetic = false;
    auto VA = traceTableBaseConst(Arm, 0, &SawLoad, nullptr, &SawArithmetic);
    // The arm must fold to a constant VA in exact data/rodata. A literal-pool
    // LOAD is genuine even when its target lives inline in an instruction
    // section; a bare constant (x86-64 `lea rip` base) is accepted only for an
    // exact data address because it feeds a runtime-indexed pointer blend.
    // Whole-expression arithmetic may coincidentally land on a table address;
    // it does not prove that either operand owns that table's provenance. A
    // literal-pool LOAD is the only arithmetic fold that supplies such proof.
    if (!VA || (SawArithmetic && !SawLoad))
      return nullptr;
    if (StoredConstBases.count(*VA))
      return nullptr;
    auto *G = tryResolveReadOnlyDataOccurrence(Arm, *VA, SizeHint);
    if (!G)
      return nullptr;
    if (auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(G->stripPointerCasts()))
      if (!GV->isConstant())
        return nullptr;
    return Builder.CreateGEP(llvm::Type::getInt8Ty(*Ctx), G, IdxVal, "litptr");
  };

  llvm::Value *PT = armPtr(Sel.ArmT, 0);
  llvm::Value *PF = armPtr(Sel.ArmF, 0);
  if (!PT || !PF)
    return nullptr;
  llvm::Value *Cond = getVar(Sel.Cond, Builder);
  if (!Cond)
    return nullptr;
  if (!Cond->getType()->isIntegerTy(1))
    Cond = Builder.CreateICmpNE(
        Cond, llvm::ConstantInt::get(Cond->getType(), 0), "litselc");
  return Builder.CreateSelect(Cond, PT, PF, "litselptr");
}

bool MedLLVMEmitter::isBoundEntryWord(const MedVar &V) const {
  if ((V.Kind != MedVar::Param && !(V.Kind == MedVar::Reg && V.SSAVer == 0)) ||
      V.TheArch != TargetArch || V.RegOff == kNoParamReg ||
      V.Size != getTargetRegInfo(TargetArch).PointerSize || lookupPhi(V) ||
      lookupCallClobber(V))
    return false;
  const auto It = ParamRegoffMap.find(V.RegOff);
  if (It == ParamRegoffMap.end() || !llvm::isa<llvm::Argument>(It->second))
    return false;
  auto *Ty = It->second->getType();
  if (!Ty->isPointerTy() && !Ty->isIntegerTy(V.Size * 8))
    return false;
  const MedOp *Def = lookupDef(V);
  return !Def ||
         (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          addressProvenanceVarKey(Def->Output) == addressProvenanceVarKey(V) &&
          addressProvenanceVarKey(Def->Inputs[0]) ==
              addressProvenanceVarKey(V));
}

const MedVar *MedLLVMEmitter::returnedWordSource(const MedVar &V) const {
  const MedVar *Word = &V;
  llvm::SmallPtrSet<const MedOp *, 4> Seen;
  while (!Word->isConst()) {
    if (lookupCallClobber(*Word))
      return nullptr;
    const auto *Def = lookupDef(*Word);
    if (const auto *Phi = lookupPhi(*Word))
      return !Def && !Phi->ExceptionalEntry &&
                     addressProvenanceVarKey(Phi->Output) ==
                         addressProvenanceVarKey(*Word)
                 ? Word
                 : nullptr;
    if (!Def || Def->Opcode != NdOp::COPY || isBoundEntryWord(*Word))
      break;
    if (!Seen.insert(Def).second ||
        addressProvenanceVarKey(Def->Output) !=
            addressProvenanceVarKey(*Word) ||
        !pointerPreservingInput(*Def) || Def->Inputs[0].Size != V.Size)
      return nullptr;
    Word = &Def->Inputs[0];
  }
  return Word;
}

bool MedLLVMEmitter::isPointerSizedCallResult(const MedVar &V,
                                              const MedOp *Def) const {
  return Def && !Def->Dead && !Def->DoesNotReturn && !Def->IsTailCall &&
         (Def->Opcode == NdOp::CALL || Def->Opcode == NdOp::INDIR_CALL) &&
         Def->NumInputs && V.Size == getTargetRegInfo(TargetArch).PointerSize &&
         addressProvenanceVarKey(Def->Output) == addressProvenanceVarKey(V);
}

bool MedLLVMEmitter::isRuntimeReturnWord(const MedVar &Source) const {
  if (isBoundEntryWord(Source))
    return true;
  const auto *Def = lookupDef(Source);
  if (isPointerSizedCallResult(Source, Def))
    return true;
  if (!Def || Def->Opcode != NdOp::LOAD || Def->NumInputs != 1 ||
      Def->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Def->MemoryOrdering != NdMemoryOrdering::None ||
      Def->RegistrationRoot != MedOp::RegistrationRootKind::None ||
      Def->ReturnAddressRead || Def->Dead ||
      Source.Size != getTargetRegInfo(TargetArch).PointerSize ||
      addressProvenanceVarKey(Def->Output) != addressProvenanceVarKey(Source))
    return false;
  // Check the origin of the slot. Keep the SSA value of the load, as
  // another store or a call may have replaced the contents by the join.
  const auto *Slot = returnedWordSource(Def->Inputs[0]);
  if (!Slot || !Slot->isConst())
    return Slot && isBoundEntryWord(*Slot);

  // The program can also save the pointer in a mutable image cell. Require
  // a single shared mirror and no initial pointer (including partial loader
  // fixups). A preinitialized cell may still contain original-image bits.
  uint64_t VA, Owner;
  if (!Img || Slot->Size != Source.Size || !Source.Size ||
      Source.Size != Img->getPointerSize() ||
      !resolveMaterializableDataAddress(*Slot, VA, &Owner) ||
      VA > InvalidVA - Source.Size || Img->isCodeAddress(VA) ||
      isReadOnlyAfterReloc(Img->getSegmentFor(VA)))
    return false;
  const auto Run = completePointerMirrorRun(VA);
  if (!Run || (Owner != InvalidVA && completePointerMirrorRun(Owner) != Run))
    return false;
  const va_t First = VA >= Source.Size ? VA - (Source.Size - 1) : 0;
  if (hasRelocationProvenanceIn(*Img, First, VA + Source.Size) ||
      overlapsRuntimeCallablePointerSlot(*Img, VA, Source.Size))
    return false;
  ensureImportStorageSnapshot();
  return isProgramFilledPointerSlot(VA);
}

// One incoming edge returns a runtime pointer or a call result. A second
// edge returns a deferred read-only address. Replacing the bits of the
// merged integer cannot tell these apart when the bits happen to match.
MedLLVMEmitter::ReturnedDataPhi
MedLLVMEmitter::planReturnedDataPhi(const MedBlock &Block, const PhiNode &Phi) {
  const auto &Out = Phi.Output;
  if (!Img || !CurMedFunc || CurMedFunc->SkippedSSA || Phi.ExceptionalEntry ||
      Out.Size != Img->getPointerSize() || Phi.Args.size() < 2 ||
      !Block.ExceptionalPreds.empty() ||
      Block.Preds.size() != Phi.Args.size() ||
      !CurFunc->getReturnType()->isIntegerTy(Out.Size * 8) ||
      usesOriginalImageStorage())
    return {};
  const auto At = VarAllocs.find({Out.Id, Out.SSAVer});
  if (At == VarAllocs.end() ||
      At->second->getAllocatedType() != CurFunc->getReturnType())
    return {};
  llvm::SmallVector<llvm::LoadInst *, 2> Loads;
  for (auto *User : At->second->users()) {
    auto *Load = llvm::dyn_cast<llvm::LoadInst>(User);
    if (!Load || !Load->isSimple() ||
        Load->getType() != CurFunc->getReturnType())
      return {};
    if (Load->hasOneUse() && llvm::isa<llvm::ReturnInst>(*Load->user_begin()))
      Loads.push_back(Load);
  }
  if (Loads.empty() || lookupPhi(Out) != &Phi || phiIsSelfRecurrent(Phi))
    return {};
  const auto *Blocks = uniqueBlocksById();
  if (!Blocks)
    return {};
  std::set<int> Remaining(Block.Preds.begin(), Block.Preds.end());
  std::map<int, const MedVar *> Static;
  bool Runtime = false;
  for (const auto &[Pred, Arg] : Phi.Args) {
    if (!Remaining.erase(Pred) || Arg.Size != Out.Size)
      return {};
    const auto From = Blocks->find(Pred);
    if (From == Blocks->end() ||
        !llvm::is_contained(From->second->Succs, Block.Id) ||
        llvm::any_of(From->second->ExceptionalSuccs, [&](const auto &Edge) {
          return Edge.BlockId == Block.Id;
        }))
      return {};
    const auto *C = returnedWordSource(Arg);
    if (!C)
      return {};
    if (isRuntimeReturnWord(*C)) {
      Runtime = true;
      continue;
    }
    if (!C->isConst())
      return {};
    if (!C->ConstVal && C->Provenance == ConstantAddressProvenance::Scalar)
      continue;
    if (C->Provenance != ConstantAddressProvenance::Address ||
        Img->isCodeAddress(C->ConstVal) || !addrInCodePtrMirrorRun(C->ConstVal))
      return {};
    Static.emplace(Pred, C);
  }
  if (!Runtime || Static.empty())
    return {};
  ReturnedDataPhi Result;
  auto *Ty = CurFunc->getReturnType();
  for (const auto &[Pred, C] : Static) {
    auto *Address = tryResolveReadOnlyDataOccurrence(*C, C->ConstVal, 0);
    if (!Address)
      return {};
    Result.Addresses.emplace(Pred,
                             llvm::ConstantExpr::getPtrToInt(Address, Ty));
  }
  // Keep all other uses of the original PHI in their own address model.
  // The edge copies below already have the exact dynamic value available.
  auto &Entry = CurFunc->getEntryBlock();
  llvm::IRBuilder<> Builder(&Entry, Entry.begin());
  Result.Original = At->second;
  Result.Slot = Builder.CreateAlloca(Ty, nullptr, "returned.address");
  for (auto *Load : Loads)
    Load->setOperand(0, Result.Slot);
  return Result;
}

llvm::Value *MedLLVMEmitter::tryResolveSelectMergeTable(
    const MedVar &AddrVar, uint16_t SizeHint, bool FailClosed,
    llvm::IRBuilder<> &Builder, bool *SawAmbiguous) {
  if (!CurMedFunc || !Img || AddrVar.isConst())
    return nullptr;

  auto findDef = [&](const MedVar &V) { return lookupDef(V); };
  auto findPhi = [&](const MedVar &V) { return lookupPhi(V); };
  auto isReadOnlyTableBase = [&](uint64_t VA) {
    return isMaterializableReadOnlyDataAddress(VA);
  };

  struct ReadOnlyBaseIdentity {
    uint64_t VA = 0;
    uint64_t OwnerVA = InvalidVA;

    bool operator<(const ReadOnlyBaseIdentity &Other) const {
      return std::tie(VA, OwnerVA) < std::tie(Other.VA, Other.OwnerVA);
    }
  };
  auto isOwnedReadOnlyTableBase = [&](uint64_t VA, uint64_t OwnerVA) {
    if (OwnerVA == InvalidVA)
      return isReadOnlyTableBase(VA);
    const Segment *OwnerSeg = Img->getSegmentFor(OwnerVA);
    if (!OwnerSeg || !OwnerSeg->isReadable() || OwnerSeg->Data.empty())
      return false;
    const Section *OwnerSec = Img->getSectionFor(OwnerVA);
    const uint64_t Begin = OwnerSec ? OwnerSec->VA : OwnerSeg->VA;
    const uint64_t Size = OwnerSec ? OwnerSec->Size : OwnerSeg->Size;
    // Relocations can intentionally name a read-only symbol with a small
    // negative addend (`table - 1`) so a subsequent one-based index lands on
    // the first element.  The owner, not the adjusted numeric value, selects
    // the rebuilt run.  Admit at most one native word of look-behind; larger
    // cross-object arithmetic still needs an explicit complete-domain proof,
    // unless the loader authenticated an i386 GOTOFF base that the compiler
    // biased further before its read-only owner (clang selects between
    // `T + 0x14` and `T - 0x20` for `T[(j + 5) % 13]`).
    const uint64_t PointerSize = getTargetRegInfo(TargetArch).PointerSize;
    const uint64_t LowerBound = Begin > PointerSize ? Begin - PointerSize : 0;
    if (Size > InvalidVA - Begin)
      return false;
    if ((VA < LowerBound || VA > Begin + Size) &&
        !Img->relocatedI386GOTOFFTargetBelongsToOwner(VA, OwnerVA))
      return false;

    bool HasReadOnlySectionEvidence = false;
    if (OwnerSec)
      HasReadOnlySectionEvidence =
          OwnerSec->isReadable() &&
          (Img->isMachO() ? !Img->isCodeAddress(OwnerVA)
                          : !OwnerSec->isExecutable()) &&
          Img->readOnlyAfterRelocations(OwnerVA, 1);
    if (OwnerSeg->isWritable() && !isReadOnlyAfterReloc(OwnerSeg) &&
        !HasReadOnlySectionEvidence)
      return false;
    if (OwnerSeg->isExecutable() && Img->hasExecutableCodeOwnerAt(OwnerVA) &&
        !HasReadOnlySectionEvidence)
      return false;
    return true;
  };

  // i386 models a machine-width frame pointer through widened MedIR
  // temporaries (`zext esp -> rbp; rbp + negative_offset`).  The narrower
  // varIsFrameDerived predicate intentionally does not follow those width ops,
  // so prove this ordinary stack-address shape locally before auditing table
  // provenance.  Only direct, non-relocating numeric displacements are allowed:
  // `sp + table_base` must still enter the full walker and fail closed.
  using FrameSeen = std::set<std::tuple<int, int, int>>;
  const uint64_t StackPointer = getTargetRegInfo(TargetArch).StackPointer;
  std::function<bool(const MedVar &, int, FrameSeen)> isPureFrameAddress =
      [&](const MedVar &V, int Depth, FrameSeen Seen) -> bool {
    if (V.isConst() ||
        Depth >
            ::neverd::limits::backend::
                kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTableIsPureFrameAddressDepthLimit)
      return false;
    if (V.Kind == MedVar::Reg && StackPointer != 0 && V.RegOff == StackPointer)
      return true;
    auto Key = std::make_tuple(static_cast<int>(V.Kind), V.Id, V.SSAVer);
    if (!Seen.insert(Key).second)
      return false;
    const MedOp *Def = findDef(V);
    if (!Def || Def->NumInputs < 1)
      return false;
    auto stableImmediate = [&](const MedVar &Input) {
      if (!Input.isConst())
        return false;
      if (Input.Provenance == ConstantAddressProvenance::Scalar)
        return true;
      if (isAddressProvenance(Input.Provenance) ||
          getVarMayRelocateConstant(Input.ConstVal, Input.Size))
        return false;
      return !hasObjectDataProvenance(Input.ConstVal);
    };
    switch (Def->Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return isPureFrameAddress(Def->Inputs[0], Depth + 1, Seen);
    case NdOp::SUBBYTES:
      return Def->NumInputs >= 2 && Def->Inputs[1].isConst() &&
             Def->Inputs[1].ConstVal == 0 &&
             isPureFrameAddress(Def->Inputs[0], Depth + 1, Seen);
    case NdOp::INT_ADD:
      if (Def->NumInputs < 2)
        return false;
      return (stableImmediate(Def->Inputs[1]) &&
              isPureFrameAddress(Def->Inputs[0], Depth + 1, Seen)) ||
             (stableImmediate(Def->Inputs[0]) &&
              isPureFrameAddress(Def->Inputs[1], Depth + 1, Seen));
    case NdOp::INT_SUB:
      return Def->NumInputs >= 2 && stableImmediate(Def->Inputs[1]) &&
             isPureFrameAddress(Def->Inputs[0], Depth + 1, Seen);
    default:
      return false;
    }
  };
  if (isPureFrameAddress(AddrVar, 0, {}))
    return nullptr;

  // Where only address-provenance occurrences name the image's objects
  // (constantNamesNoImageObject), a literal table base starts at such a
  // constant, or at a word a fixup fills that a load from a constant address
  // reads. An address whose definitions reach neither names no literal
  // table, through however many merges and runtime terms it passes: one
  // visit per value shows that, where the audit below can spend its budget
  // on a web of loop phis. Anything this walk does not know keeps the audit.
  // A linked image may also have numeric constants that name an object.
  // In that case check each occurrence and require a runtime load, so
  // a cycle alone can never certify the value on a PHI edge.
  const bool LinkedARM =
      TargetArch == Arch::ARM && Img->isELF() && !Img->IsRelocatable;
  size_t RuntimeSourceBudget = limits::kMaxSSANodes;
  auto noLiteralSource = [&](const MedVar &Root, bool RuntimeOnly) {
    bool SawRuntimeLoad = false;
    std::set<AddressProvenanceVarKey> Visited;
    size_t Budget = static_cast<size_t>(limits::kMaxSSANodes);
    std::function<bool(const MedVar &)> reachesNoBase;
    // A frame slot holds only what the body stores there, so a reload whose
    // stores are unproved still names no base when no store to the frame
    // reaches one. While that is checked, a reload met again is assumed to
    // name none; the check of every store then confirms it.
    std::optional<bool> FrameHoldsNoBase;
    bool CheckingFrame = false;
    auto frameHoldsNoBase = [&]() {
      if (FrameHoldsNoBase)
        return *FrameHoldsNoBase;
      if (CheckingFrame)
        return true;
      CheckingFrame = true;
      bool Holds = true;
      for (const MedBlock &Block : CurMedFunc->Blocks) {
        for (const MedOp &Op : Block.Ops)
          if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
              varIsFrameDerived(Op.Inputs[0]) && !reachesNoBase(Op.Inputs[1])) {
            Holds = false;
            break;
          }
        if (!Holds)
          break;
      }
      CheckingFrame = false;
      FrameHoldsNoBase = Holds;
      return Holds;
    };
    reachesNoBase = [&](const MedVar &V) -> bool {
      if (V.isConst())
        return RuntimeOnly ? constantIsStableAddressOffset(V)
                           : !isAddressProvenance(V.Provenance);
      if (!Visited.insert(addressProvenanceVarKey(V)).second)
        return true;
      if (RuntimeOnly) {
        if (!RuntimeSourceBudget || !V.Size)
          return false;
        --RuntimeSourceBudget;
      } else if (Budget-- == 0)
        return false;
      if (const PhiNode *Phi = lookupPhi(V))
        return (!RuntimeOnly || !Phi->Args.empty()) &&
               llvm::all_of(Phi->Args, [&](const auto &Arm) {
                 return (!RuntimeOnly || Arm.second.Size == V.Size) &&
                        reachesNoBase(Arm.second);
               });
      const MedOp *Def = lookupDef(V);
      if (!Def)
        return true;
      switch (Def->Opcode) {
      case NdOp::LOAD: {
        if (Def->NumInputs < 1)
          return false;
        if (Def->MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return true;
        std::vector<MedVar> Sources;
        if (collectFrameReloadSources(*Def, Sources))
          return llvm::all_of(Sources, reachesNoBase);
        if (RuntimeOnly) {
          const MedVar &Address = Def->Inputs[0];
          if (varMayBeFrameAddress(Address) || traceValueVA(Address))
            return false;
          SawRuntimeLoad = true;
          return reachesNoBase(Address);
        }
        if (varIsFrameDerived(Def->Inputs[0]))
          return frameHoldsNoBase();
        if (auto Slot = traceSSAConst(Def->Inputs[0])) {
          const va_t First = *Slot >= 7 ? *Slot - 7 : 0;
          return Def->Output.Size != 0 &&
                 *Slot <= InvalidVA - Def->Output.Size &&
                 !hasRelocationProvenanceIn(*Img, First,
                                            *Slot + Def->Output.Size);
        }
        return true;
      }
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        return true;
      // A test, a count, a quotient or a floating value holds no address,
      // whatever its operands do.
      case NdOp::INT_EQUAL:
      case NdOp::INT_NOTEQUAL:
      case NdOp::INT_LESS:
      case NdOp::INT_SLESS:
      case NdOp::INT_LESSEQUAL:
      case NdOp::INT_SLESSEQUAL:
      case NdOp::INT_CARRY:
      case NdOp::INT_SOVF:
      case NdOp::INT_SBOR:
      case NdOp::BOOL_AND:
      case NdOp::BOOL_OR:
      case NdOp::BOOL_XOR:
      case NdOp::BOOL_NOT:
      case NdOp::POPCOUNT:
      case NdOp::LZCOUNT:
      case NdOp::INT_DIV:
      case NdOp::INT_SDIV:
      case NdOp::INT_REM:
      case NdOp::INT_SREM:
      case NdOp::FLOAT_ADD:
      case NdOp::FLOAT_SUB:
      case NdOp::FLOAT_MULT:
      case NdOp::FLOAT_DIV:
      case NdOp::FLOAT_NEG:
      case NdOp::FLOAT_ABS:
      case NdOp::FLOAT_SQRT:
      case NdOp::FLOAT_EQUAL:
      case NdOp::FLOAT_NOTEQUAL:
      case NdOp::FLOAT_LESS:
      case NdOp::FLOAT_LESSEQUAL:
      case NdOp::FLOAT_ISNAN:
      case NdOp::FLOAT_INT2FLOAT:
      case NdOp::FLOAT_UINT2FLOAT:
      case NdOp::FLOAT_FLOAT2INT:
      case NdOp::FLOAT_FLOAT2UINT:
      case NdOp::FLOAT_FLOAT2FLOAT:
      case NdOp::FLOAT_TRUNC:
      case NdOp::FLOAT_CEIL:
      case NdOp::FLOAT_FLOOR:
      case NdOp::FLOAT_ROUND:
      case NdOp::FLOAT_ROUNDEVEN:
      case NdOp::FLOAT_FMA:
      case NdOp::FLOAT_MIN:
      case NdOp::FLOAT_MAX:
      case NdOp::FLOAT_MINNUM:
      case NdOp::FLOAT_MAXNUM:
        return true;
      case NdOp::COPY:
      case NdOp::CAST:
      case NdOp::INSERT:
      case NdOp::EXTRACT:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::SUBBYTES:
      case NdOp::CONCAT:
      case NdOp::SELECT:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_XOR:
      case NdOp::INT_MULT:
      case NdOp::INT_LEFT:
      case NdOp::INT_RIGHT:
      case NdOp::INT_ASHR:
      case NdOp::INT_NEGATE:
      case NdOp::INT_NOT:
      case NdOp::INT_NEG2:
        return llvm::all_of(
            llvm::ArrayRef<MedVar>(Def->Inputs.data(), Def->NumInputs),
            reachesNoBase);
      default:
        return false;
      }
    };
    return reachesNoBase(Root) && (!RuntimeOnly || SawRuntimeLoad);
  };
  if (imageNamesObjectsOnlyByProvenance() && noLiteralSource(AddrVar, false))
    return nullptr;

  // Analyze the complete address expression.  The outer ADD/SUB is part of the
  // proof: accepting one PHI side while silently treating another pointer PHI,
  // a relocatable constant, or a truncating arithmetic result as an index is
  // exactly the stale-address failure this resolver must prevent.
  MedVar BaseVar = AddrVar;

  // Walk the base DAG collecting every rodata-segment base constant.  Ownership
  // requires a complete pointer merge: a non-recurrent cross-block PHI, a
  // pointer-preserving SELECT/blend, or an all-path-proven frame reload with
  // distinct reaching bases.  Traverse the constructs clang emits around those
  // merges: PHI, SELECT, the bitwise blend (INT_OR/INT_AND), width casts, COPY,
  // and the literal-pool LOAD (folded by traceTableBaseConst).
  std::set<ReadOnlyBaseIdentity> Bases;
  bool SawPhi = false;
  bool SawNonRecurrentPhi = false;
  bool SawPointerValueMerge = false;
  bool SawNonBaseValueMerge = false;
  const PhiNode *EvidencePhi = nullptr;
  bool SawInvalidPointerExpression = false;
  bool SawTableShapedInvalidExpression = false;
  bool SawUnprovedFrameReload = false;
  std::vector<MedVar> UnprovedFrameReloads;
  bool SawRawOriginalBase = false;
  bool SawSymbolizedBase = false;
  bool SawOpaqueRuntimeOffset = false;
  bool AuditIncomplete = false;
  // Large flag-expanded scalar DAGs in real computed-goto loops use just under
  // 5K nodes. Keep the audit bounded while leaving headroom above that proven
  // valid shape; a partial walk still fails closed below.
  size_t RemainingAuditNodes = LiteralAuditBudgetForTesting.value_or(
      ::neverd::limits::backend::kMedLLVMLiteralTableRemainingAuditNodes);
  // A speculative integer call argument may merely resemble an address.
  // Its caller passes FailClosed=false so an ambiguous proof returns nullptr
  // and preserves the ordinary integer ABI path. Concrete memory accesses and
  // known pointer ABI parameters pass true because retaining a stale table VA
  // in those contexts would be unsafe.
  using SeenSet = std::set<std::tuple<int, int, int>>;
  // Cycle is a coinductive edge inside the address-expression SCC.  It is not
  // a base by itself: only a complete PHI/selection that also has a real
  // HasBase arm may discharge it.  Keeping it distinct from Invalid makes the
  // proof traversal-order independent without granting an unanchored cycle
  // pointer authority.
  enum class BaseProof { Invalid, NoBase, HasBase, Cycle };
  // Selection semantics do not depend on whether the decoder used SELECT or
  // a boolean complementary-mask blend. Raw/symbolized compatibility is
  // checked after the complete expression has been audited.
  auto mergeSelectedProofs = [&](BaseProof T, BaseProof F) {
    if (T == BaseProof::Invalid || F == BaseProof::Invalid) {
      SawInvalidPointerExpression = true;
      return BaseProof::Invalid;
    }
    if (T == F)
      return T;
    if ((T == BaseProof::HasBase && F == BaseProof::Cycle) ||
        (F == BaseProof::HasBase && T == BaseProof::Cycle)) {
      SawPointerValueMerge = true;
      return BaseProof::HasBase;
    }
    if ((T == BaseProof::HasBase && F == BaseProof::NoBase) ||
        (F == BaseProof::HasBase && T == BaseProof::NoBase)) {
      SawPointerValueMerge = true;
      SawNonBaseValueMerge = true;
      return BaseProof::HasBase;
    }
    SawInvalidPointerExpression = true;
    return BaseProof::Invalid;
  };
  auto isExactSameVar = [](const MedVar &Left, const MedVar &Right) {
    if (Left.Kind != Right.Kind || Left.TheArch != Right.TheArch ||
        Left.RenameTag != Right.RenameTag || Left.Id != Right.Id ||
        Left.SSAVer != Right.SSAVer || Left.Size != Right.Size)
      return false;
    switch (Left.Kind) {
    case MedVar::Const:
      return Left.ConstVal == Right.ConstVal &&
             Left.Provenance == Right.Provenance &&
             Left.AddressOwnerVA == Right.AddressOwnerVA;
    case MedVar::Reg:
    case MedVar::Param:
      return Left.RegOff == Right.RegOff;
    case MedVar::Stack:
      return Left.StackOff == Right.StackOff;
    default:
      return true;
    }
  };
  auto readOnlyBaseIdentity =
      [&](const MedVar &Occurrence,
          uint64_t VA) -> std::optional<ReadOnlyBaseIdentity> {
    if (constantNamesNoImageObject(Occurrence))
      return std::nullopt;
    const uint16_t PointerSize = getTargetRegInfo(TargetArch).PointerSize;
    if (Occurrence.Size != 0 && PointerSize != 0 &&
        Occurrence.Size < PointerSize && Occurrence.Size < 8 &&
        (VA >> (Occurrence.Size * 8)) != 0)
      return std::nullopt;
    bool OwnerConflict = false;
    std::optional<uint64_t> Owner =
        uniqueDataAddressOwner(Occurrence, VA, OwnerConflict);
    if (OwnerConflict)
      return std::nullopt;
    const uint64_t OwnerVA = Owner.value_or(InvalidVA);
    if (!isOwnedReadOnlyTableBase(VA, OwnerVA))
      return std::nullopt;
    return ReadOnlyBaseIdentity{VA, OwnerVA};
  };

  // A run of ARM predicated instructions is split into synthetic effect
  // blocks before SSA construction.  The resulting address can look like
  //   PHI(default, literal_base) -> SELECT(pred, base + pc, default) -> LOAD
  // even though the LOAD effect block is reachable only when `pred` is true.
  // Prove that path correlation instead of rejecting the unreachable scalar
  // PHI arm, but keep the proof deliberately local to the exact synthetic CFG
  // shape produced by materializePredicatedEffects.
  struct ConditionSet {
    bool IsConstant = false;
    bool Constant = false;
    MedVar Root;
    uint64_t Max = 0;
    std::vector<std::pair<uint64_t, uint64_t>> Intervals;
  };
  auto constantCondition = [](bool Value) {
    ConditionSet Result;
    Result.IsConstant = true;
    Result.Constant = Value;
    return Result;
  };
  auto maxForSize = [](uint16_t Size) {
    return Size == 0 || Size >= 8 ? std::numeric_limits<uint64_t>::max()
                                  : (uint64_t(1) << (Size * 8)) - 1;
  };
  auto normalizeIntervals = [](std::vector<std::pair<uint64_t, uint64_t>> V) {
    std::sort(V.begin(), V.end());
    std::vector<std::pair<uint64_t, uint64_t>> Result;
    for (auto Range : V) {
      if (Range.first > Range.second)
        continue;
      if (Result.empty() ||
          (Result.back().second != std::numeric_limits<uint64_t>::max() &&
           Range.first > Result.back().second + 1)) {
        Result.push_back(Range);
      } else {
        Result.back().second = std::max(Result.back().second, Range.second);
      }
    }
    return Result;
  };
  auto complementCondition = [&](ConditionSet Input) {
    if (Input.IsConstant)
      return constantCondition(!Input.Constant);
    std::vector<std::pair<uint64_t, uint64_t>> Complement;
    uint64_t Next = 0;
    bool AtEnd = false;
    for (const auto &[Lo, Hi] : Input.Intervals) {
      if (Next < Lo)
        Complement.emplace_back(Next, Lo - 1);
      if (Hi == Input.Max) {
        AtEnd = true;
        break;
      }
      Next = Hi + 1;
    }
    if (!AtEnd)
      Complement.emplace_back(Next, Input.Max);
    Input.Intervals = normalizeIntervals(std::move(Complement));
    return Input;
  };
  auto combineConditions = [&](ConditionSet Left, ConditionSet Right,
                               bool IsOr) -> std::optional<ConditionSet> {
    if (Left.IsConstant)
      return IsOr ? (Left.Constant ? std::optional<ConditionSet>(Left)
                                   : std::optional<ConditionSet>(Right))
                  : (Left.Constant ? std::optional<ConditionSet>(Right)
                                   : std::optional<ConditionSet>(Left));
    if (Right.IsConstant)
      return IsOr ? (Right.Constant ? std::optional<ConditionSet>(Right)
                                    : std::optional<ConditionSet>(Left))
                  : (Right.Constant ? std::optional<ConditionSet>(Left)
                                    : std::optional<ConditionSet>(Right));
    if (!isExactSameVar(Left.Root, Right.Root) || Left.Max != Right.Max)
      return std::nullopt;
    if (IsOr) {
      Left.Intervals.insert(Left.Intervals.end(), Right.Intervals.begin(),
                            Right.Intervals.end());
      Left.Intervals = normalizeIntervals(std::move(Left.Intervals));
      return Left;
    }
    std::vector<std::pair<uint64_t, uint64_t>> Intersection;
    size_t I = 0, J = 0;
    while (I < Left.Intervals.size() && J < Right.Intervals.size()) {
      uint64_t Lo = std::max(Left.Intervals[I].first, Right.Intervals[J].first);
      uint64_t Hi =
          std::min(Left.Intervals[I].second, Right.Intervals[J].second);
      if (Lo <= Hi)
        Intersection.emplace_back(Lo, Hi);
      if (Left.Intervals[I].second < Right.Intervals[J].second)
        ++I;
      else
        ++J;
    }
    Left.Intervals = std::move(Intersection);
    return Left;
  };
  struct AffineRoot {
    MedVar Root;
    uint64_t Offset = 0;
    uint64_t Max = 0;
  };
  using CondSeen = std::set<std::tuple<int, int, int, uint16_t>>;
  std::function<std::optional<AffineRoot>(const MedVar &, int, CondSeen)>
      affineRoot = [&](const MedVar &Value, int Depth,
                       CondSeen Seen) -> std::optional<AffineRoot> {
    if (Value.isConst() ||
        Depth >
            ::neverd::limits::backend::
                kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTableAffineRootDepthLimit)
      return std::nullopt;
    auto Key = std::make_tuple(static_cast<int>(Value.Kind), Value.Id,
                               Value.SSAVer, Value.Size);
    if (!Seen.insert(Key).second)
      return AffineRoot{Value, 0, maxForSize(Value.Size)};
    const MedOp *Def = findDef(Value);
    if (!Def)
      return AffineRoot{Value, 0, maxForSize(Value.Size)};
    if (auto Forwarded = pointerPreservingInput(*Def)) {
      if (isExactSameVar(*Forwarded, Value))
        return AffineRoot{Value, 0, maxForSize(Value.Size)};
      return affineRoot(*Forwarded, Depth + 1, Seen);
    }
    if ((Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
        Def->NumInputs >= 2) {
      auto Right = traceValueVA(Def->Inputs[1]);
      if (Right) {
        auto Left = affineRoot(Def->Inputs[0], Depth + 1, Seen);
        if (!Left || Left->Max != maxForSize(Def->Output.Size))
          return std::nullopt;
        Left->Offset = Def->Opcode == NdOp::INT_ADD
                           ? (Left->Offset + *Right) & Left->Max
                           : (Left->Offset - *Right) & Left->Max;
        return Left;
      }
      if (Def->Opcode == NdOp::INT_ADD)
        if (auto LeftConst = traceValueVA(Def->Inputs[0])) {
          auto RightRoot = affineRoot(Def->Inputs[1], Depth + 1, Seen);
          if (!RightRoot || RightRoot->Max != maxForSize(Def->Output.Size))
            return std::nullopt;
          RightRoot->Offset = (RightRoot->Offset + *LeftConst) & RightRoot->Max;
          return RightRoot;
        }
    }
    return AffineRoot{Value, 0, maxForSize(Value.Size)};
  };
  std::function<std::optional<ConditionSet>(const MedVar &, int, CondSeen)>
      conditionSet = [&](const MedVar &Value, int Depth,
                         CondSeen Seen) -> std::optional<ConditionSet> {
    if (Depth >
        ::neverd::limits::backend::
            kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTableConditionSetDepthLimit)
      return std::nullopt;
    if (Value.isConst())
      return constantCondition(Value.ConstVal != 0);
    auto Key = std::make_tuple(static_cast<int>(Value.Kind), Value.Id,
                               Value.SSAVer, Value.Size);
    if (!Seen.insert(Key).second)
      return std::nullopt;
    const MedOp *Def = findDef(Value);
    if (!Def)
      return std::nullopt;
    if (Def->Opcode == NdOp::COPY && Def->NumInputs >= 1 &&
        !isExactSameVar(Def->Inputs[0], Value))
      return conditionSet(Def->Inputs[0], Depth + 1, Seen);
    if (Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs >= 1) {
      auto Input = conditionSet(Def->Inputs[0], Depth + 1, Seen);
      return Input ? std::optional<ConditionSet>(
                         complementCondition(std::move(*Input)))
                   : std::nullopt;
    }
    if ((Def->Opcode == NdOp::BOOL_AND || Def->Opcode == NdOp::BOOL_OR) &&
        Def->NumInputs >= 2) {
      auto Left = conditionSet(Def->Inputs[0], Depth + 1, Seen);
      auto Right = conditionSet(Def->Inputs[1], Depth + 1, Seen);
      if (!Left || !Right)
        return std::nullopt;
      return combineConditions(std::move(*Left), std::move(*Right),
                               Def->Opcode == NdOp::BOOL_OR);
    }
    if (Def->NumInputs < 2 ||
        (Def->Opcode != NdOp::INT_EQUAL && Def->Opcode != NdOp::INT_NOTEQUAL &&
         Def->Opcode != NdOp::INT_LESS && Def->Opcode != NdOp::INT_LESSEQUAL))
      return std::nullopt;

    auto makeAtomic = [&](const MedVar &Expr, uint64_t Constant,
                          bool RootOnLeft) -> std::optional<ConditionSet> {
      auto Affine = affineRoot(Expr, 0, {});
      if (!Affine)
        return std::nullopt;
      Constant &= Affine->Max;
      ConditionSet Result;
      Result.Root = Affine->Root;
      Result.Max = Affine->Max;
      if (Def->Opcode == NdOp::INT_EQUAL || Def->Opcode == NdOp::INT_NOTEQUAL) {
        uint64_t Match = (Constant - Affine->Offset) & Affine->Max;
        Result.Intervals.emplace_back(Match, Match);
        if (Def->Opcode == NdOp::INT_NOTEQUAL)
          Result = complementCondition(std::move(Result));
        return Result;
      }
      // Offset comparisons can wrap and are not one interval in the root
      // domain. They are unnecessary for the ARM predicate idiom, so refuse
      // them rather than weakening the proof.
      if (Affine->Offset != 0)
        return std::nullopt;
      if (Def->Opcode == NdOp::INT_LESS) {
        if (RootOnLeft) {
          if (Constant != 0)
            Result.Intervals.emplace_back(0, Constant - 1);
        } else if (Constant != Affine->Max) {
          Result.Intervals.emplace_back(Constant + 1, Affine->Max);
        }
      } else if (RootOnLeft) {
        Result.Intervals.emplace_back(0, Constant);
      } else {
        Result.Intervals.emplace_back(Constant, Affine->Max);
      }
      return Result;
    };
    if (auto Right = traceValueVA(Def->Inputs[1]))
      return makeAtomic(Def->Inputs[0], *Right, /*RootOnLeft=*/true);
    if (auto Left = traceValueVA(Def->Inputs[0]))
      return makeAtomic(Def->Inputs[1], *Left, /*RootOnLeft=*/false);
    return std::nullopt;
  };
  auto conditionsEquivalent = [&](const MedVar &Left, const MedVar &Right,
                                  bool InvertRight) {
    auto L = conditionSet(Left, 0, {});
    auto R = conditionSet(Right, 0, {});
    if (!L || !R)
      return false;
    if (InvertRight)
      *R = complementCondition(std::move(*R));
    if (L->IsConstant || R->IsConstant)
      return L->IsConstant && R->IsConstant && L->Constant == R->Constant;
    return isExactSameVar(L->Root, R->Root) && L->Max == R->Max &&
           L->Intervals == R->Intervals;
  };

  const MedBlock *PredicatedAccessBlock = nullptr;
  const MedOp *PredicatedAccessLoad = nullptr;
  const MedOp *PredicatedAccessGuard = nullptr;
  if (TargetArch == Arch::ARM) {
    for (const MedBlock &Block : CurMedFunc->Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1 &&
            isExactSameVar(Op.Inputs[0], AddrVar)) {
          if (PredicatedAccessLoad) {
            PredicatedAccessLoad = nullptr;
            PredicatedAccessBlock = nullptr;
            break;
          }
          PredicatedAccessLoad = &Op;
          PredicatedAccessBlock = &Block;
        }
    if (PredicatedAccessBlock && PredicatedAccessBlock->Preds.size() == 1) {
      const int GuardId = PredicatedAccessBlock->Preds.front();
      const MedBlock *GuardBlock = nullptr;
      for (const MedBlock &Block : CurMedFunc->Blocks)
        if (Block.Id == GuardId) {
          GuardBlock = &Block;
          break;
        }
      if (GuardBlock && GuardBlock->Succs.size() == 2 &&
          GuardBlock->Succs[1] == PredicatedAccessBlock->Id &&
          PredicatedAccessBlock->Succs.size() == 1 &&
          !GuardBlock->Ops.empty()) {
        const MedOp &Guard = GuardBlock->Ops.back();
        if (Guard.Opcode == NdOp::COND_BR && Guard.NumInputs >= 2 &&
            Guard.Addr == PredicatedAccessLoad->Addr &&
            PredicatedAccessBlock->StartAddr == Guard.Addr)
          PredicatedAccessGuard = &Guard;
      }
    }
  }

  auto blockById = [&](int Id) -> const MedBlock * {
    for (const MedBlock &Block : CurMedFunc->Blocks)
      if (Block.Id == Id)
        return &Block;
    return nullptr;
  };
  auto predicatedPhiInput = [&](const PhiNode &Phi) -> std::optional<MedVar> {
    if (!PredicatedAccessGuard || Phi.Args.size() != 2)
      return std::nullopt;
    const MedBlock *Merge = nullptr;
    for (const MedBlock &Block : CurMedFunc->Blocks)
      for (const PhiNode &Candidate : Block.Phis)
        if (&Candidate == &Phi)
          Merge = &Block;
    if (!Merge)
      return std::nullopt;
    for (const MedBlock &GuardBlock : CurMedFunc->Blocks) {
      if (GuardBlock.Succs.size() != 2 || GuardBlock.Succs[0] != Merge->Id ||
          GuardBlock.Ops.empty())
        continue;
      const MedOp &Guard = GuardBlock.Ops.back();
      if (Guard.Opcode != NdOp::COND_BR || Guard.NumInputs < 2)
        continue;
      const MedBlock *Effect = blockById(GuardBlock.Succs[1]);
      if (!Effect || Effect->Preds.size() != 1 ||
          Effect->Preds.front() != GuardBlock.Id || Effect->Succs.size() != 1 ||
          Effect->Succs.front() != Merge->Id || Effect->StartAddr != Guard.Addr)
        continue;
      const MedVar *DirectArg = nullptr;
      const MedVar *EffectArg = nullptr;
      for (const auto &[Pred, Arg] : Phi.Args) {
        if (Pred == GuardBlock.Id)
          DirectArg = &Arg;
        if (Pred == Effect->Id)
          EffectArg = &Arg;
      }
      if (!DirectArg || !EffectArg)
        continue;
      if (conditionsEquivalent(Guard.Inputs[1],
                               PredicatedAccessGuard->Inputs[1],
                               /*InvertRight=*/false))
        return *EffectArg; // both effect paths require their guard to be false
      if (conditionsEquivalent(Guard.Inputs[1],
                               PredicatedAccessGuard->Inputs[1],
                               /*InvertRight=*/true))
        return *DirectArg; // this direct path is the access guard's false path
    }
    return std::nullopt;
  };

  bool SawPredicatedLiteralLoad = false;
  using PredSeen = std::set<std::tuple<int, int, int, uint16_t>>;
  std::function<std::optional<uint64_t>(const MedVar &, int, PredSeen)>
      predicatedValue = [&](const MedVar &Value, int Depth,
                            PredSeen Seen) -> std::optional<uint64_t> {
    if (!PredicatedAccessGuard ||
        Depth >
            ::neverd::limits::backend::
                kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTablePredicatedValueDepthLimit)
      return std::nullopt;
    if (Value.isConst())
      return Value.ConstVal;
    auto Key = std::make_tuple(static_cast<int>(Value.Kind), Value.Id,
                               Value.SSAVer, Value.Size);
    if (!Seen.insert(Key).second)
      return std::nullopt;
    if (const PhiNode *Phi = findPhi(Value)) {
      auto Selected = predicatedPhiInput(*Phi);
      return Selected ? predicatedValue(*Selected, Depth + 1, Seen)
                      : std::nullopt;
    }
    const MedOp *Def = findDef(Value);
    if (!Def)
      return std::nullopt;
    if (auto Forwarded = pointerPreservingInput(*Def)) {
      if (isExactSameVar(*Forwarded, Value))
        return std::nullopt;
      return predicatedValue(*Forwarded, Depth + 1, Seen);
    }
    if (Def->Opcode == NdOp::SELECT && Def->NumInputs >= 3 &&
        selectPreservesPointerValues(*Def)) {
      if (conditionsEquivalent(Def->Inputs[0], PredicatedAccessGuard->Inputs[1],
                               /*InvertRight=*/true))
        return predicatedValue(Def->Inputs[1], Depth + 1, Seen);
      if (conditionsEquivalent(Def->Inputs[0], PredicatedAccessGuard->Inputs[1],
                               /*InvertRight=*/false))
        return predicatedValue(Def->Inputs[2], Depth + 1, Seen);
      return std::nullopt;
    }
    if ((Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
        Def->NumInputs >= 2) {
      auto Left = predicatedValue(Def->Inputs[0], Depth + 1, Seen);
      auto Right = predicatedValue(Def->Inputs[1], Depth + 1, Seen);
      if (!Left || !Right)
        return std::nullopt;
      uint64_t Result =
          Def->Opcode == NdOp::INT_ADD ? *Left + *Right : *Left - *Right;
      return Result & maxForSize(Def->Output.Size);
    }
    if (Def->Opcode == NdOp::LOAD) {
      bool SawLoad = false;
      auto Folded = traceTableBaseConst(Value, 0, &SawLoad);
      if (Folded && SawLoad) {
        SawPredicatedLiteralLoad = true;
        return Folded;
      }
    }
    return std::nullopt;
  };
  std::function<std::optional<uint64_t>(const MedVar &, int, PredSeen)>
      predicatedTableBase = [&](const MedVar &Value, int Depth,
                                PredSeen Seen) -> std::optional<uint64_t> {
    if (!PredicatedAccessGuard ||
        Depth >
            ::neverd::limits::backend::
                kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTablePredicatedTableBaseDepthLimit)
      return std::nullopt;
    if (auto Folded = predicatedValue(Value, 0, {});
        Folded && isReadOnlyTableBase(*Folded))
      return Folded;
    if (Value.isConst())
      return std::nullopt;
    auto Key = std::make_tuple(static_cast<int>(Value.Kind), Value.Id,
                               Value.SSAVer, Value.Size);
    if (!Seen.insert(Key).second)
      return std::nullopt;
    const MedOp *Def = findDef(Value);
    if (!Def)
      return std::nullopt;
    if (auto Forwarded = pointerPreservingInput(*Def)) {
      if (!isExactSameVar(*Forwarded, Value))
        return predicatedTableBase(*Forwarded, Depth + 1, Seen);
      return std::nullopt;
    }
    if ((Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB) ||
        Def->NumInputs < 2)
      return std::nullopt;
    auto Left = predicatedValue(Def->Inputs[0], 0, {});
    if (Left && isReadOnlyTableBase(*Left) &&
        valueIsStableAddressOffset(Def->Inputs[1]))
      return Left;
    if (Def->Opcode == NdOp::INT_ADD) {
      auto Right = predicatedValue(Def->Inputs[1], 0, {});
      if (Right && isReadOnlyTableBase(*Right) &&
          valueIsStableAddressOffset(Def->Inputs[0]))
        return Right;
    }
    if (auto Nested = predicatedTableBase(Def->Inputs[0], Depth + 1, Seen);
        Nested && valueIsStableAddressOffset(Def->Inputs[1]))
      return Nested;
    if (Def->Opcode == NdOp::INT_ADD)
      if (auto Nested = predicatedTableBase(Def->Inputs[1], Depth + 1, Seen);
          Nested && valueIsStableAddressOffset(Def->Inputs[0]))
        return Nested;
    return std::nullopt;
  };
  auto markTableShapedInvalidFold = [&](const MedVar &Value) {
    if (auto Result = traceValueVA(Value);
        Result && isReadOnlyTableBase(*Result)) {
      SawInvalidPointerExpression = true;
      SawTableShapedInvalidExpression = true;
    }
  };
  // Cache only complete, cycle-independent absence proofs. Shared numeric
  // DAGs otherwise spend the audit budget exponentially, even though no arm
  // contains a table address. A result that used an active-path cycle cannot
  // be reused under a different ancestor set.
  std::set<AddressProvenanceVarKey> ProvenWithoutBase;
  size_t CycleEpoch = 0;
  bool NeedsOriginalStorage = false;
  auto offsetPreservesAddress = [&](const MedVar &Offset) {
    if (valueIsStableAddressOffset(Offset))
      return true;
    if (LinkedARM && SawPhi && !SawPointerValueMerge && SawRawOriginalBase &&
        !SawSymbolizedBase && Bases.size() == 1 &&
        isMaterializableReadOnlyDataAddress(Bases.begin()->VA) &&
        !addrInCodePtrMirrorRun(Bases.begin()->VA) &&
        noLiteralSource(Offset, true))
      return true;
    if (!valueIsOpaqueRuntimeOffset(Offset)) {
      if (!valueIsOpaqueRuntimeOffset(Offset, /*AllowEscapedFrame=*/true))
        return false;
      NeedsOriginalStorage = true;
    }
    // The complete address audit below must still establish one complete
    // run and a uniform symbolized model for every selectable base.
    SawOpaqueRuntimeOffset = true;
    return true;
  };
  std::function<BaseProof(const MedVar &, int, SeenSet)> walk;
  auto walkUncached = [&](const MedVar &V, int Depth,
                          SeenSet Seen) -> BaseProof {
    if (RemainingAuditNodes == 0) {
      AuditIncomplete = true;
      return BaseProof::Invalid;
    }
    --RemainingAuditNodes;
    if (varIsFrameDerived(V))
      return BaseProof::Invalid;
    if (V.isConst()) {
      const uint16_t PointerSize = getTargetRegInfo(TargetArch).PointerSize;
      if (V.Size != 0 && PointerSize != 0 && V.Size < PointerSize &&
          V.Size < 8 && (V.ConstVal >> (V.Size * 8)) != 0 &&
          isReadOnlyTableBase(V.ConstVal)) {
        SawInvalidPointerExpression = true;
        SawTableShapedInvalidExpression = true;
        return BaseProof::Invalid;
      }
      if (auto Base = readOnlyBaseIdentity(V, V.ConstVal)) {
        Bases.insert(*Base);
        bool Symbolized = dataOccurrenceSymbolizes(V);
        SawRawOriginalBase |= !Symbolized;
        SawSymbolizedBase |= Symbolized;
        return BaseProof::HasBase;
      }
      // A small numeric index can collide with a relocatable object's low-VA
      // .text range or with a linked ELF's header PT_LOAD.  It remains a scalar
      // unless getVar itself will relocate it; exact object data is still
      // independent address provenance even when kept raw.
      if (V.Provenance == ConstantAddressProvenance::Scalar ||
          constantNamesNoImageObject(V))
        return BaseProof::NoBase;
      // A role-neutral architectural-PC seed can be the numeric offset side
      // of a table address (`getpc + GOTOFF`).  It is not a second pointer
      // base when the ordinary emission path proves that this exact
      // occurrence stays numeric.  Keep explicit DataAddress/CodeAddress
      // occurrences, and any Address that a data/code owner would
      // materialize, on the fail-closed path below.
      if (V.Provenance == ConstantAddressProvenance::Address &&
          valueIsStableAddressOffset(V))
        return BaseProof::NoBase;
      if (isAddressProvenance(V.Provenance) ||
          getVarMayRelocateConstant(V.ConstVal, V.Size) ||
          hasObjectDataProvenance(V.ConstVal)) {
        SawInvalidPointerExpression = true;
        // This resolver owns data-table provenance, not executable-relative
        // jump-table anchors.  Keep a code address Invalid so combining it
        // with a proven data base still fails closed, but do not make a
        // code-only address fatal before the later code-table path can own it.
        SawTableShapedInvalidExpression |= isReadOnlyTableBase(V.ConstVal);
        return BaseProof::Invalid;
      }
      return BaseProof::NoBase;
    }
    // The table-base audit owns address provenance; its other operand may be
    // an arbitrarily lowered scalar recurrence.  Reuse the canonical all-path
    // scalar-domain proof before applying pointer-recurrence rules below.  It
    // accepts multiply/shift/flag-expanded induction DAGs, but rejects any
    // feasible data/code-address leaf, mixed PHI, incomplete frame reload, or
    // relocatable constant, so a second base cannot hide behind this shortcut.
    const MedOp *Def = findDef(V);
    const bool IsForwardingWrapper =
        Def && (Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT ||
                Def->Opcode == NdOp::INT_SEXT || Def->Opcode == NdOp::SUBBYTES);
    if (!IsForwardingWrapper && valueIsStableAddressOffset(V))
      return BaseProof::NoBase;
    auto Key = std::make_tuple(static_cast<int>(V.Kind), V.Id, V.SSAVer);
    if (!Seen.insert(Key).second) {
      ++CycleEpoch;
      return BaseProof::Cycle;
    }

    // A pointer-table LOAD's source address belongs to the table segment, but
    // the value it produces belongs to one of the relocation targets.  Record
    // those targets before generic constant/load folding can mistake the source
    // table base for the resulting pointer's provenance.
    std::set<uint64_t> PointerTargets;
    bool RelativeSymbolized = false;
    if (recoverRelativeDataPointerTargets(V, PointerTargets,
                                          RelativeSymbolized)) {
      for (uint64_t Target : PointerTargets)
        Bases.insert({Target, InvalidVA});
      SawRawOriginalBase |= !RelativeSymbolized;
      SawSymbolizedBase |= RelativeSymbolized;
      return BaseProof::HasBase;
    }
    std::set<DataAddressIdentity> PointerIdentities;
    if (recoverAbsoluteDataPointerLoadIdentities(V, PointerIdentities)) {
      for (const DataAddressIdentity &Identity : PointerIdentities) {
        if (!isOwnedReadOnlyTableBase(Identity.VA, Identity.OwnerVA))
          return BaseProof::NoBase;
        Bases.insert({Identity.VA, Identity.OwnerVA});
      }
      SawSymbolizedBase = true;
      return BaseProof::HasBase;
    }

    bool SawLoad = false;
    bool SawArithmetic = false;
    uint16_t OriginSize = V.Size;
    if (auto C =
            traceTableBaseConst(V, 0, &SawLoad, &OriginSize, &SawArithmetic)) {
      // Do not let whole-expression constant folding hide operand provenance.
      // A plain ADD hidden under COPY/ZEXT must still be proven structurally;
      // only a literal-pool fold or a pure forwarding chain introduces a base.
      std::optional<DataBaseIdentity> PureIdentity;
      if (!SawLoad && !SawArithmetic)
        PureIdentity = pureReadOnlyBaseIdentity(
            V, /*DirectPhiConstantBypassesGetVar=*/false);
      bool FoldPreservesRole =
          SawLoad || (PureIdentity && PureIdentity->VA == *C);
      if (FoldPreservesRole) {
        if (auto Base = readOnlyBaseIdentity(V, *C)) {
          Bases.insert(*Base);
          // A non-constant arm is not automatically relocatable: low-VA COPYs
          // remain original numeric addresses. Classify it with the exact rule
          // getVar itself uses, while literal-pool arithmetic always stays raw.
          bool Symbolized = PureIdentity && PureIdentity->Symbolized;
          SawRawOriginalBase |= !Symbolized;
          SawSymbolizedBase |= Symbolized;
          return BaseProof::HasBase;
        }
      }
    }
    if (const PhiNode *Phi = findPhi(V)) {
      // A runtime cursor may advance by a field of the current node,
      // or by a loop-carried index. Audit its entire source graph before
      // interpreting a cycle as a recurrence of a static table base.
      if (LinkedARM && Depth && noLiteralSource(V, true))
        return BaseProof::NoBase;
      // A recurrent PHI still transports the provenance supplied by every
      // initialization edge.  Skip only an individually proven recurrence;
      // treating the whole PHI as scalar lets AND(p,mask) or ADD(p,other_base)
      // hide a table pointer from the fail-closed outer-expression audit.
      bool Recurrent = phiIsSelfRecurrent(*Phi);
      const bool StructuralCycle = phiHasPureForwardingCycle(*Phi);
      const std::set<ReadOnlyBaseIdentity> BasesBefore = Bases;
      auto markPointerPhi = [&]() {
        SawPhi = true;
        SawNonRecurrentPhi |= !Recurrent;
        if (!EvidencePhi)
          EvidencePhi = Phi;
      };
      bool SawFeasible = false;
      bool SawInitialization = false;
      bool SawBaseArm = false;
      bool SawScalarArm = false;
      bool SawCycleArm = false;
      // Both the normal edge of a guarded call and a handler's restore
      // can bring the very same PHI here. Each such join otherwise doubles
      // the walk around a loop. Share only within this parent, whose active
      // ancestors are the same. A constant copied into a register can have a
      // different relocation from a direct PHI constant.
      llvm::SmallPtrSet<const PhiNode *, 4> VisitedInputs;
      const auto incomingPhi = [&](const MedVar &Arg) -> const PhiNode * {
        const MedVar *Source = &Arg;
        if (const MedOp *Copy = findDef(Arg)) {
          if (Copy->Opcode != NdOp::COPY || !pointerPreservingInput(*Copy) ||
              addressProvenanceVarKey(Copy->Output) !=
                  addressProvenanceVarKey(Arg) ||
              Copy->Inputs[0].Size != Arg.Size || Copy->Inputs[0].isConst() ||
              Copy->Inputs[0].TheArch != Arg.TheArch ||
              varIsFrameDerived(Arg) ||
              Seen.count({static_cast<int>(Arg.Kind), Arg.Id, Arg.SSAVer}))
            return nullptr;
          Source = &Copy->Inputs[0];
        }
        const PhiNode *P = findPhi(*Source);
        return P && addressProvenanceVarKey(P->Output) ==
                           addressProvenanceVarKey(*Source)
                   ? P
                   : nullptr;
      };
      for (const auto &[Pred, Arg] : Phi->Args) {
        if (!phiIncomingEdgeFeasible(*Phi, Pred))
          continue;
        SawFeasible = true;
        if (Recurrent && phiIncomingIsRecurrent(*Phi, Pred, Arg))
          continue;
        SawInitialization = true;
        if (Arg.isConst()) {
          std::optional<ReadOnlyBaseIdentity> Base =
              readOnlyBaseIdentity(Arg, Arg.ConstVal);
          if (!Base) {
            SawScalarArm = true;
            continue;
          }
          markPointerPhi();
          if (Phi->Output.Size == 0 || Arg.Size == 0 ||
              Phi->Output.Size < Arg.Size) {
            Bases.insert(*Base);
            SawInvalidPointerExpression = true;
            return BaseProof::Invalid;
          }
          Bases.insert(*Base);
          bool Symbolized = dataOccurrenceSymbolizes(
              Arg, /*DirectPhiConstantBypassesGetVar=*/true);
          SawRawOriginalBase |= !Symbolized;
          SawSymbolizedBase |= Symbolized;
          SawBaseArm = true;
          continue;
        }
        if (const PhiNode *Input = incomingPhi(Arg);
            Input && !VisitedInputs.insert(Input).second)
          continue;
        BaseProof Arm = walk(Arg, Depth + 1, Seen);
        if (Arm == BaseProof::Invalid)
          return BaseProof::Invalid;
        if (Arm == BaseProof::HasBase) {
          markPointerPhi();
          if (Phi->Output.Size == 0 || Arg.Size == 0 ||
              Phi->Output.Size < Arg.Size) {
            SawInvalidPointerExpression = true;
            return BaseProof::Invalid;
          }
          SawBaseArm = true;
        } else if (Arm == BaseProof::Cycle) {
          SawCycleArm = true;
        } else {
          SawScalarArm = true;
        }
      }
      if (!SawFeasible || !SawInitialization)
        return BaseProof::Invalid;
      if (StructuralCycle && !Recurrent) {
        size_t DistinctComponentBases = 0;
        for (const ReadOnlyBaseIdentity &Base : Bases)
          DistinctComponentBases += BasesBefore.count(Base) == 0;
        if (DistinctComponentBases > 1) {
          markPointerPhi();
          SawInvalidPointerExpression = true;
          return BaseProof::Invalid;
        }
      }
      if (SawBaseArm && SawScalarArm) {
        // A runtime value can legally share a pointer PHI with a fully
        // symbolized static base (for example an incoming caller pointer on
        // one path and &table on another).  Preserve the merge and decide its
        // address model after the complete walk: it is safe only when no raw
        // original-image base remains to be uniformly re-anchored.
        markPointerPhi();
        SawPointerValueMerge = true;
        SawNonBaseValueMerge = true;
        return BaseProof::HasBase;
      }
      if (SawBaseArm)
        return BaseProof::HasBase;
      if (SawCycleArm && SawScalarArm) {
        SawInvalidPointerExpression = true;
        return BaseProof::Invalid;
      }
      return SawCycleArm ? BaseProof::Cycle : BaseProof::NoBase;
    }
    if (!Def)
      return BaseProof::NoBase;
    if (auto Forwarded = pointerPreservingInput(*Def)) {
      // Calling-convention lowering can retain an entry live-in as an exact
      // identity COPY (for example `COPY EDI EDI`).  It has the same opaque
      // scalar provenance as a parameter with no defining op.  Keep this
      // shortcut narrower than MedVar::operator==: a width/arch change or a
      // longer forwarding cycle may still hide independently relocatable
      // pointer provenance and must remain fail-closed.
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          isExactSameVar(Def->Output, V) && isExactSameVar(*Forwarded, V))
        return BaseProof::NoBase;
      // Pure forwarding changes representation, not provenance complexity.
      // Keep the structural depth budget for branching/arithmetic nodes; Seen
      // already bounds COPY/ZEXT/SUBBYTES cycles and arbitrarily long valid
      // forwarding chains therefore cannot hide a table base.
      return walk(*Forwarded, Depth, Seen);
    }
    switch (Def->Opcode) {
    case NdOp::SELECT: {
      if (Def->NumInputs < 3)
        return BaseProof::NoBase;
      BaseProof T = walk(Def->Inputs[1], Depth + 1, Seen);
      BaseProof F = walk(Def->Inputs[2], Depth + 1, Seen);
      if (!selectPreservesPointerValues(*Def)) {
        if (T != BaseProof::NoBase || F != BaseProof::NoBase)
          SawInvalidPointerExpression = true;
        return T == BaseProof::NoBase && F == BaseProof::NoBase
                   ? BaseProof::NoBase
                   : BaseProof::Invalid;
      }
      return mergeSelectedProofs(T, F);
    }
    case NdOp::INT_OR: {
      if (Def->NumInputs < 2)
        return BaseProof::Invalid;
      // Only an exact complementary-mask SELECT preserves the selected value.
      // Apply the same all-arms address model as SELECT: a runtime pointer can
      // share the merge with a symbolized static address, but the final audit
      // must still reject any raw original-image base in such a merge.
      MedVar Cond, ArmT, ArmF;
      if (isMaskedSelectOr(*Def, Cond, ArmT, ArmF)) {
        BaseProof T = walk(ArmT, Depth + 1, Seen);
        BaseProof F = walk(ArmF, Depth + 1, Seen);
        return mergeSelectedProofs(T, F);
      }
      BaseProof L = walk(Def->Inputs[0], Depth + 1, Seen);
      BaseProof R = walk(Def->Inputs[1], Depth + 1, Seen);
      if (L != BaseProof::NoBase || R != BaseProof::NoBase) {
        SawInvalidPointerExpression = true;
        return BaseProof::Invalid;
      }
      return BaseProof::NoBase;
    }
    case NdOp::INT_ADD: {
      if (Def->NumInputs < 2)
        return BaseProof::Invalid;
      BaseProof L = walk(Def->Inputs[0], Depth + 1, Seen);
      BaseProof R = walk(Def->Inputs[1], Depth + 1, Seen);
      const bool LeftPointer = L == BaseProof::HasBase || L == BaseProof::Cycle;
      const bool RightPointer =
          R == BaseProof::HasBase || R == BaseProof::Cycle;
      if (L == BaseProof::Invalid || R == BaseProof::Invalid ||
          (LeftPointer && RightPointer)) {
        if (L != BaseProof::NoBase || R != BaseProof::NoBase)
          SawInvalidPointerExpression = true;
        markTableShapedInvalidFold(V);
        return BaseProof::Invalid;
      }
      if (LeftPointer || RightPointer) {
        const MedVar &PointerInput =
            LeftPointer ? Def->Inputs[0] : Def->Inputs[1];
        const MedVar &OffsetInput =
            LeftPointer ? Def->Inputs[1] : Def->Inputs[0];
        if (!offsetPreservesAddress(OffsetInput)) {
          SawInvalidPointerExpression = true;
          return BaseProof::Invalid;
        }
        if (Def->Output.Size == 0 || PointerInput.Size == 0 ||
            Def->Output.Size < PointerInput.Size) {
          SawInvalidPointerExpression = true;
          markTableShapedInvalidFold(V);
          return BaseProof::Invalid;
        }
        return LeftPointer ? L : R;
      }
      if (auto Result = traceValueVA(V);
          Result && isReadOnlyTableBase(*Result)) {
        SawInvalidPointerExpression = true;
        SawTableShapedInvalidExpression = true;
        return BaseProof::Invalid;
      }
      return BaseProof::NoBase;
    }
    case NdOp::INT_SUB: {
      if (Def->NumInputs < 2)
        return BaseProof::Invalid;
      BaseProof L = walk(Def->Inputs[0], Depth + 1, Seen);
      BaseProof R = walk(Def->Inputs[1], Depth + 1, Seen);
      if (L == BaseProof::Invalid || R == BaseProof::Invalid) {
        if (L != BaseProof::NoBase || R != BaseProof::NoBase)
          SawInvalidPointerExpression = true;
        markTableShapedInvalidFold(V);
        return BaseProof::Invalid;
      }
      if ((L == BaseProof::HasBase || L == BaseProof::Cycle) &&
          R == BaseProof::NoBase) {
        if (!offsetPreservesAddress(Def->Inputs[1])) {
          SawInvalidPointerExpression = true;
          return BaseProof::Invalid;
        }
        if (Def->Output.Size == 0 || Def->Inputs[0].Size == 0 ||
            Def->Output.Size < Def->Inputs[0].Size) {
          SawInvalidPointerExpression = true;
          markTableShapedInvalidFold(V);
          return BaseProof::Invalid;
        }
        return L;
      }
      if (L == BaseProof::NoBase && R == BaseProof::NoBase) {
        if (auto Result = traceValueVA(V);
            Result && isReadOnlyTableBase(*Result)) {
          SawInvalidPointerExpression = true;
          SawTableShapedInvalidExpression = true;
          return BaseProof::Invalid;
        } else {
          return BaseProof::NoBase;
        }
      }
      SawInvalidPointerExpression = true;
      markTableShapedInvalidFold(V);
      return BaseProof::Invalid;
    }
    case NdOp::INT_AND:
    case NdOp::INT_XOR:
    case NdOp::INT_MULT:
    case NdOp::INT_DIV:
    case NdOp::INT_SDIV:
    case NdOp::INT_REM:
    case NdOp::INT_SREM:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR: {
      bool SawAddressInput = false;
      for (uint8_t I = 0; I < Def->NumInputs; ++I)
        SawAddressInput |=
            walk(Def->Inputs[I], Depth + 1, Seen) != BaseProof::NoBase;
      if (SawAddressInput) {
        SawInvalidPointerExpression = true;
        return BaseProof::Invalid;
      }
      if (auto Result = traceValueVA(V);
          Result && isReadOnlyTableBase(*Result)) {
        SawInvalidPointerExpression = true;
        SawTableShapedInvalidExpression = true;
        return BaseProof::Invalid;
      }
      return BaseProof::NoBase;
    }
    case NdOp::INT_LEFT: {
      // emitOp materializes direct SHL operands with GetRawInput: a mapped-VA
      // immediate is a bit pattern here, not a relocatable address.  Computed
      // operands still pass through getVar and therefore retain the ordinary
      // provenance audit.
      bool SawAddressInput = false;
      for (uint8_t I = 0; I < Def->NumInputs; ++I)
        if (!Def->Inputs[I].isConst())
          SawAddressInput |=
              walk(Def->Inputs[I], Depth + 1, Seen) != BaseProof::NoBase;
      if (SawAddressInput) {
        SawInvalidPointerExpression = true;
        return BaseProof::Invalid;
      }
      if (auto Result = traceValueVA(V);
          Result && isReadOnlyTableBase(*Result)) {
        SawInvalidPointerExpression = true;
        SawTableShapedInvalidExpression = true;
        return BaseProof::Invalid;
      }
      return BaseProof::NoBase;
    }
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::SUBBYTES: {
      if (Def->NumInputs < 1)
        return BaseProof::NoBase;
      BaseProof Input = walk(Def->Inputs[0], Depth + 1, Seen);
      if (Input != BaseProof::NoBase) {
        SawInvalidPointerExpression = true;
        return BaseProof::Invalid;
      }
      return BaseProof::NoBase;
    }
    case NdOp::LOAD: {
      // Stack spill/reload: a register-constrained target (i386 PIC) spills
      // each table base (GOT-relative `lea`) to a frame slot, then cmov-selects
      // the reloads. Use the same all-path reaching-store proof as the indexed
      // resolver so an unrelated or partial store cannot become provenance.
      std::vector<MedVar> Sources;
      const bool CompleteFrameSources =
          collectFrameReloadSources(*Def, Sources);
      if (!CompleteFrameSources || Sources.empty()) {
        // A pointer-width frame reload is an implicit value merge. If its
        // all-path reaching stores cannot be established, it may carry an
        // uninitialized or later-written table pointer. Record that uncertainty
        // so it cannot be treated as the scalar side of a separately proven
        // table base; by itself it is not evidence that this address contains
        // any original-image table VA, so ordinary unresolved memory remains
        // on the generic path.
        const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
        if (Def->NumInputs >= 1 && Def->Output.Size == PointerSize &&
            varIsFrameDerived(Def->Inputs[0])) {
          SawUnprovedFrameReload = true;
          UnprovedFrameReloads.push_back(V);
        }
        return BaseProof::NoBase;
      }
      const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
      if (PointerSize != 0 && Def->Output.Size < PointerSize) {
        // A narrow frame reload cannot itself transport a complete native
        // pointer, but its reaching stores may still contain the low fragment
        // of an independently relocatable table address.  Scan value-carrying
        // leaves once before recursing through the full merge audit.  Proven
        // scalar recurrences (including a later-iteration frame cycle) have no
        // address leaf and remain an offset; an address leaf or an incomplete
        // scan keeps the existing fail-closed path below.
        enum class NarrowLeafScan { ScalarOnly, AddressEvidence, Incomplete };
        auto scanNarrowSources = [&]() {
          std::vector<MedVar> Work = Sources;
          SeenSet ScanSeen;
          size_t Budget = ::neverd::limits::backend::
              kMedLLVMLiteralTableScanNarrowSourcesBudget;
          while (!Work.empty()) {
            if (Budget-- == 0)
              return NarrowLeafScan::Incomplete;
            MedVar Current = Work.back();
            Work.pop_back();
            if (Current.isConst()) {
              if (Current.Provenance == ConstantAddressProvenance::Scalar)
                continue;
              if (readOnlyBaseIdentity(Current, Current.ConstVal) ||
                  isAddressProvenance(Current.Provenance) ||
                  getVarMayRelocateConstant(Current.ConstVal, Current.Size) ||
                  hasObjectDataProvenance(Current.ConstVal))
                return NarrowLeafScan::AddressEvidence;
              continue;
            }
            auto CurrentKey = std::make_tuple(static_cast<int>(Current.Kind),
                                              Current.Id, Current.SSAVer);
            if (!ScanSeen.insert(CurrentKey).second)
              continue;
            if (const PhiNode *Phi = findPhi(Current)) {
              for (const auto &[Pred, Arg] : Phi->Args)
                if (phiIncomingEdgeFeasible(*Phi, Pred))
                  Work.push_back(Arg);
              continue;
            }
            const MedOp *CurrentDef = findDef(Current);
            if (!CurrentDef)
              continue;
            if (CurrentDef->Opcode == NdOp::LOAD) {
              std::vector<MedVar> ReloadSources;
              if (!collectFrameReloadSources(*CurrentDef, ReloadSources))
                return NarrowLeafScan::Incomplete;
              Work.insert(Work.end(), ReloadSources.begin(),
                          ReloadSources.end());
              continue;
            }
            if (CurrentDef->Opcode == NdOp::SELECT &&
                CurrentDef->NumInputs >= 3) {
              Work.push_back(CurrentDef->Inputs[1]);
              Work.push_back(CurrentDef->Inputs[2]);
              continue;
            }
            switch (CurrentDef->Opcode) {
            case NdOp::COPY:
            case NdOp::INT_ZEXT:
            case NdOp::INT_SEXT:
            case NdOp::SUBBYTES:
            case NdOp::INT_ADD:
            case NdOp::INT_SUB:
            case NdOp::INT_AND:
            case NdOp::INT_OR:
            case NdOp::INT_XOR:
            case NdOp::INT_MULT:
            case NdOp::INT_DIV:
            case NdOp::INT_SDIV:
            case NdOp::INT_REM:
            case NdOp::INT_SREM:
            case NdOp::INT_LEFT:
            case NdOp::INT_RIGHT:
            case NdOp::INT_ASHR:
            case NdOp::INT_NEGATE:
            case NdOp::INT_NEG2:
              for (uint8_t I = 0; I < CurrentDef->NumInputs; ++I)
                Work.push_back(CurrentDef->Inputs[I]);
              break;
            default:
              break;
            }
          }
          return NarrowLeafScan::ScalarOnly;
        };
        const NarrowLeafScan Scan = scanNarrowSources();
        if (Scan == NarrowLeafScan::ScalarOnly)
          return BaseProof::NoBase;
        if (Scan == NarrowLeafScan::Incomplete) {
          SawInvalidPointerExpression = true;
          return BaseProof::Invalid;
        }
      }
      bool SawBaseSource = false;
      bool SawScalarSource = false;
      bool SawInvalidSource = false;
      bool SawCycleSource = false;
      const std::set<ReadOnlyBaseIdentity> BasesBefore = Bases;
      for (const MedVar &Source : Sources) {
        // The store has put the rebuilt address into the slot already.
        if (auto Rebuilt = rebuiltStoredAddress(Def->Inputs[0], Source))
          if (auto Base = readOnlyBaseIdentity(Source, *Rebuilt)) {
            Bases.insert(*Base);
            SawSymbolizedBase = true;
            SawBaseSource = true;
            continue;
          }
        BaseProof SourceProof = walk(Source, Depth + 1, Seen);
        SawBaseSource |= SourceProof == BaseProof::HasBase;
        SawScalarSource |= SourceProof == BaseProof::NoBase;
        SawInvalidSource |= SourceProof == BaseProof::Invalid;
        SawCycleSource |= SourceProof == BaseProof::Cycle;
      }
      if (SawCycleSource && SawScalarSource) {
        SawInvalidPointerExpression = true;
        return BaseProof::Invalid;
      }
      if (SawBaseSource && SawScalarSource) {
        SawPointerValueMerge = true;
        SawNonBaseValueMerge = true;
      }
      size_t DistinctReloadBases = 0;
      for (const ReadOnlyBaseIdentity &Base : Bases)
        DistinctReloadBases += BasesBefore.count(Base) == 0;
      // A frame slot is an implicit value merge.  Multiple independently
      // reaching raw table bases need the same all-arms owner as an explicit
      // PHI/SELECT.  collectFrameReloadSources proved every structural path,
      // so the complete reload value can be relocated uniformly when all bases
      // share one embedded run; the run check below still fails closed across
      // segments.
      SawPointerValueMerge |= DistinctReloadBases > 1;
      if (SawInvalidSource)
        return BaseProof::Invalid;
      if (SawBaseSource)
        return BaseProof::HasBase;
      return SawCycleSource ? BaseProof::Cycle : BaseProof::NoBase;
    }
    default:
      return BaseProof::NoBase;
    }
  };
  walk = [&](const MedVar &V, int Depth, SeenSet Seen) {
    if (!V.isConst() && ProvenWithoutBase.count(addressProvenanceVarKey(V)))
      return BaseProof::NoBase;
    const size_t Before = CycleEpoch;
    const BaseProof Result = walkUncached(V, Depth, std::move(Seen));
    if (!V.isConst() && Result == BaseProof::NoBase && Before == CycleEpoch &&
        !AuditIncomplete)
      ProvenWithoutBase.insert(addressProvenanceVarKey(V));
    return Result;
  };
  BaseProof Proof = walk(BaseVar, 0, {});

  if (SawOpaqueRuntimeOffset) {
    std::optional<uint64_t> Run;
    bool CompleteMirror =
        !SawRawOriginalBase && SawSymbolizedBase && CycleEpoch == 0;
    for (const auto &Base : Bases) {
      const auto Owner = completePointerMirrorRun(Base.VA);
      const auto ExactOwner = Base.OwnerVA == InvalidVA
                                  ? Owner
                                  : completePointerMirrorRun(Base.OwnerVA);
      if (!Owner || ExactOwner != Owner || (Run && *Run != *Owner)) {
        CompleteMirror = false;
        break;
      }
      Run = Owner;
    }
    if (!CompleteMirror || !Run ||
        (NeedsOriginalStorage && !pointerRunHasOriginalStorage(*Run))) {
      Proof = BaseProof::Invalid;
      SawInvalidPointerExpression = true;
    } else if (NeedsOriginalStorage && SawUnprovedFrameReload) {
      // Only a qualified displacement consumer needs this extra memory audit.
      // A plain unresolved frame address must not start a whole-function
      // runtime-source query before this walk has found any pointer run.
      SawUnprovedFrameReload =
          llvm::any_of(UnprovedFrameReloads, [&](const MedVar &Reload) {
            return !valueIsOpaqueRuntimeOffset(Reload,
                                               /*AllowEscapedFrame=*/true);
          });
    }
  }

  // An invalid relocatable leaf can be hidden by constant arithmetic whose
  // old-image value happens to fold back into a read-only table.  The child
  // walk intentionally rejects that leaf before recording a raw table base;
  // classify the complete expression as table-shaped here so it cannot fall
  // through to a narrower resolver and be emitted with a stale link-time
  // delta.  Keeping this at the root covers ADD/SUB and destructive bitwise
  // forms uniformly.
  if (Proof == BaseProof::Invalid && SawInvalidPointerExpression &&
      Bases.empty() && !SawTableShapedInvalidExpression)
    if (auto Result = traceValueVA(BaseVar);
        Result && isReadOnlyTableBase(*Result))
      SawTableShapedInvalidExpression = true;
  const bool NeedsPredicatedPathProof =
      Proof == BaseProof::Invalid ||
      (Proof == BaseProof::HasBase && SawNonBaseValueMerge &&
       SawRawOriginalBase && !SawSymbolizedBase);
  if (NeedsPredicatedPathProof && !AuditIncomplete &&
      !SawTableShapedInvalidExpression && PredicatedAccessGuard) {
    SawPredicatedLiteralLoad = false;
    if (auto PredicatedBase = predicatedTableBase(BaseVar, 0, {});
        PredicatedBase && SawPredicatedLiteralLoad) {
      // The path proof selected one concrete literal-pool base and excluded
      // every scalar PHI/SELECT arm at this LOAD. Anchor only that reachable
      // base; retaining bases observed on unreachable arms would reintroduce
      // the all-path ambiguity this proof just discharged.
      Bases.clear();
      Bases.insert({*PredicatedBase, InvalidVA});
      SawInvalidPointerExpression = false;
      SawNonBaseValueMerge = false;
      SawRawOriginalBase = true;
      SawSymbolizedBase = false;
      SawOpaqueRuntimeOffset = false;
      Proof = BaseProof::HasBase;
    }
  }
  // A role-neutral LEA inside a pointer-mirror run deliberately stays raw
  // until its consumer chooses the address model. A selection with a runtime
  // pointer cannot be uniformly re-anchored: rebuild each exact static arm at
  // this use instead. Validate the complete tree before materializing anything;
  // legacy numeric coincidences and PHI/frame merges keep the normal audit.
  if (!AuditIncomplete && Proof == BaseProof::HasBase && SawNonBaseValueMerge &&
      SawRawOriginalBase && !SawInvalidPointerExpression &&
      !SawUnprovedFrameReload) {
    struct SelectionNode {
      enum Kind { Runtime, Static, Selection } Type = Runtime;
      MedVar Value;
      MedVar Condition;
      uint64_t Address = 0;
      size_t True = 0, False = 0;
    };
    std::vector<SelectionNode> Plan;
    size_t Budget = ::neverd::limits::backend::
        kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTableBudget;
    std::function<std::optional<size_t>(const MedVar &, unsigned)> plan =
        [&](const MedVar &V, unsigned Depth) -> std::optional<size_t> {
      const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
      if (Depth >
              ::neverd::limits::backend::
                  kMedLLVMLiteralTableMedLLVMEmitterTryResolveSelectMergeTablePlanPlanDepthLimit ||
          Budget == 0 || V.Size < PointerSize)
        return std::nullopt;
      --Budget;
      const MedOp *Def = V.isConst() ? nullptr : findDef(V);
      // The audit treats a live-in's identity copy as a leaf. Following
      // the same edge here would exhaust the budget on a valid argument.
      if (Def && Def->Opcode == NdOp::COPY && isBoundEntryWord(V))
        Def = nullptr;
      if (Def)
        if (auto Input = pointerPreservingInput(*Def))
          return plan(*Input, Depth + 1);
      MedVar Condition, T, F;
      bool Selection = false;
      if (Def && selectPreservesPointerValues(*Def)) {
        Condition = Def->Inputs[0];
        T = Def->Inputs[1];
        F = Def->Inputs[2];
        Selection = true;
      } else if (Def) {
        Selection = isMaskedSelectOr(*Def, Condition, T, F);
      }
      if (Selection) {
        auto True = plan(T, Depth + 1);
        auto False = plan(F, Depth + 1);
        if (!True || !False)
          return std::nullopt;
        Plan.push_back(
            {SelectionNode::Selection, V, Condition, 0, *True, *False});
      } else if (V.isConst() && V.Size == PointerSize && !V.ConstVal &&
                 V.Provenance == ConstantAddressProvenance::Scalar) {
        // Rebuild the image arm only. The null alternative has no image
        // owner and must remain zero when the segment moves.
        Plan.push_back({SelectionNode::Runtime, V});
      } else if (V.isConst()) {
        if ((V.Provenance != ConstantAddressProvenance::Address &&
             V.Provenance != ConstantAddressProvenance::DataAddress) ||
            !readOnlyBaseIdentity(V, V.ConstVal))
          return std::nullopt;
        Plan.push_back({SelectionNode::Static, V, {}, V.ConstVal});
      } else {
        // The result of a call is already a runtime value. Get its SSA
        // value below without replaying the call or relocating its bits.
        const bool CallResult = isPointerSizedCallResult(V, Def);
        if (findPhi(V) || (Def && Def->Opcode != NdOp::LOAD && !CallResult) ||
            walk(V, 0, {}) != BaseProof::NoBase || AuditIncomplete ||
            SawInvalidPointerExpression || SawUnprovedFrameReload)
          return std::nullopt;
        Plan.push_back({SelectionNode::Runtime, V});
      }
      return Plan.size() - 1;
    };
    if (auto Root = plan(AddrVar, 0)) {
      std::vector<llvm::Value *> Values;
      auto *PointerTy = llvm::PointerType::get(*Ctx, 0);
      bool Complete = true;
      for (const SelectionNode &Node : Plan) {
        llvm::Value *Value = nullptr;
        if (Node.Type == SelectionNode::Static) {
          Value = tryResolveReadOnlyDataOccurrence(
              Node.Value, Node.Address, std::max<uint16_t>(SizeHint, 1));
        } else if (Node.Type == SelectionNode::Runtime) {
          Value = getVar(Node.Value, Builder);
          if (Value && Value->getType()->isIntegerTy())
            Value = Builder.CreateIntToPtr(Value, PointerTy);
        } else {
          llvm::Value *Condition = getVar(Node.Condition, Builder);
          if (Condition && Condition->getType()->isIntegerTy()) {
            if (!Condition->getType()->isIntegerTy(1))
              Condition = Builder.CreateIsNotNull(Condition);
            Value = Builder.CreateSelect(Condition, Values[Node.True],
                                         Values[Node.False], "ptrsel");
          }
        }
        if (!Value || !Value->getType()->isPointerTy()) {
          Complete = false;
          break;
        }
        Values.push_back(Value);
      }
      if (Complete)
        return Values[*Root];
    }
  }
  auto failAmbiguousAddress = [&](const char *SnapshotBranch) {
    if (SawAmbiguous)
      *SawAmbiguous = true;
    if (!FailClosed)
      return;
    if (!FatalDataPointerResolution) {
      detail::failure_snapshot::capture(
          Img, CurMedFunc, SnapshotBranch, BaseVar, FatalCodePointerResolution,
          nullptr,
          {{"proof", static_cast<uint64_t>(Proof)},
           {"audit_incomplete", AuditIncomplete},
           {"invalid_pointer_expression", SawInvalidPointerExpression},
           {"table_shaped_invalid_expression", SawTableShapedInvalidExpression},
           {"unproved_frame_reload", SawUnprovedFrameReload},
           {"raw_original_base", SawRawOriginalBase},
           {"symbolized_base", SawSymbolizedBase},
           {"non_base_value_merge", SawNonBaseValueMerge},
           {"base_count", Bases.size()}});
    }
    if (EvidencePhi) {
      failAmbiguousDataPointerPhi(*EvidencePhi);
      return;
    }
    if (!FatalDataPointerResolution)
      syncError() << "med_llvm_emitter: ambiguous reachable read-only table-"
                     "base address "
                  << BaseVar.display() << " in " << CurMedFunc->Name
                  << "; refusing stale-address fallback\n";
    FatalDataPointerResolution = true;
  };
  if (AuditIncomplete) {
    failAmbiguousAddress("literal-ambiguity-L1598");
    return nullptr;
  }
  if (Proof == BaseProof::Invalid && SawInvalidPointerExpression &&
      (!Bases.empty() || SawTableShapedInvalidExpression)) {
    // A single read-only table base with an unprovable runtime index
    // (`table[obj->field]`) is invalid only because the offset is not a proven
    // address offset, not because the base is ambiguous.  Redirect it through
    // the region's read-only run mirror before refusing; a true ambiguity (a
    // pointer merge, a PHI, a frame reload or a mutable base) still falls
    // through.
    if (!SawPhi && !SawPointerValueMerge)
      if (llvm::Value *Table = tryResolveRuntimeIndexedReadOnlyTable(
              AddrVar, SizeHint, Bases.size(),
              Bases.size() == 1 ? Bases.begin()->VA : 0, Builder))
        return Table;
    failAmbiguousAddress("literal-ambiguity-L1603");
    return nullptr;
  }
  if (Proof == BaseProof::HasBase && SawUnprovedFrameReload) {
    failAmbiguousAddress("literal-ambiguity-L1607");
    return nullptr;
  }
  if (Proof == BaseProof::HasBase && SawRawOriginalBase && SawSymbolizedBase) {
    failAmbiguousAddress("literal-ambiguity-L1611");
    return nullptr;
  }
  if (Proof == BaseProof::HasBase && SawNonBaseValueMerge &&
      SawRawOriginalBase) {
    failAmbiguousAddress("literal-ambiguity-L1616");
    return nullptr;
  }
  if (Proof != BaseProof::HasBase)
    return nullptr;

  // A pure recurrent PHI still belongs to the induction resolver: it owns the
  // recurrence step as well as the initialization base.  Every other complete
  // proof is owned here, including a deeply nested single-base expression.
  // Deferring the latter to the shallower indexed recognizer makes address
  // safety depend on expression depth even though this audit has already
  // inspected every reachable operand.
  if (SawPhi && !SawNonRecurrentPhi && !SawPointerValueMerge)
    return nullptr;

  // PHI edge constants bypass getVar and still carry original-image VAs;
  // computed arms have already passed through normal LLVM emission and carry
  // relocatable ptrtoint values. Mixing the two representations cannot be
  // repaired by either a raw-VA anchor or a direct pointer use.
  if (SawRawOriginalBase && SawSymbolizedBase) {
    failAmbiguousAddress("literal-ambiguity-L1636");
    return nullptr;
  }

  // The audit above is the authority for all reachable pointer-valued arms.
  // Once it proves that the expression is not a pointer merge and did not
  // itself encounter a pointer-valued PHI, let the one-base indexed owner
  // preserve the exact additive/subtractive index role and canonical `tblptr`
  // representation.  A PHI can have only one reachable/distinct base after
  // edge pruning, but it still owns the emitted current-pointer model; handing
  // that shape to the indexed resolver would either select one convenient arm
  // or re-anchor an already computed address.  Scalar index PHIs do not set
  // SawPhi because the scalar-domain proof consumes them before this pointer
  // audit, so ordinary `base +/- scalar_phi` remains eligible.
  // A complete mutable pointer run already owns the symbolized address.
  // An immutable byte mirror would split aliases with stores to that run.
  const bool KeepPointerRun =
      LinkedARM && SawOpaqueRuntimeOffset && Bases.size() == 1 &&
      !isReadOnlyAfterReloc(Img->getSegmentFor(Bases.begin()->VA));
  if (!SawPointerValueMerge && !SawPhi && !NeedsOriginalStorage &&
      !KeepPointerRun) {
    if (SawOpaqueRuntimeOffset) {
      if (llvm::Value *Indexed = tryResolveRuntimeIndexedReadOnlyTable(
              AddrVar, SizeHint, Bases.size(),
              Bases.size() == 1 ? Bases.begin()->VA : 0, Builder))
        return Indexed;
      failAmbiguousAddress("literal-runtime-index");
      return nullptr;
    }
    // An i386 memory operation zero-extends the complete effective address
    // to the IR address width. Once the audit has proved a single relocated
    // base, keep the addition at the machine width for the indexed resolver.
    const MedVar *IndexedAddress = &AddrVar;
    if (TargetArch == Arch::X86 && AddrVar.Size == 8 && SawSymbolizedBase &&
        !SawRawOriginalBase && Bases.size() == 1)
      if (const auto *Extend = lookupDef(AddrVar);
          Extend && Extend->Opcode == NdOp::INT_ZEXT &&
          Extend->NumInputs == 1 && Extend->Inputs[0].Size == 4)
        IndexedAddress = &Extend->Inputs[0];
    if (llvm::Value *Indexed = tryResolveIndexedGlobalPtr(
            *IndexedAddress, SizeHint, FailClosed, Builder))
      return Indexed;
    if (FatalDataPointerResolution || FatalCodePointerResolution)
      return nullptr;
  }

  if (StoredBasesFor != CurMedFunc) {
    StoredBasesFor = CurMedFunc;
    StoredConstBases.clear();
    for (const auto &Blk : CurMedFunc->Blocks)
      for (const auto &Op : Blk.Ops)
        if (Op.Opcode == NdOp::STORE &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.NumInputs >= 1)
          if (auto SB = indexedConstBase(Op.Inputs[0]))
            StoredConstBases.insert(*SB);
  }
  for (const ReadOnlyBaseIdentity &B : Bases)
    if (StoredConstBases.count(B.VA)) {
      return nullptr;
    }

  unsigned Bits = AddrVar.Size > 0 ? AddrVar.Size * 8 : 64;
  auto *Ty = llvm::IntegerType::get(*Ctx, Bits);
  llvm::Value *Cur = getVar(AddrVar, Builder);
  if (!Cur)
    return nullptr;

  // Uniform computed/symbolized arms already contain recompiled addresses.
  // Re-anchoring them against an original VA would add the global base twice.
  if (SawSymbolizedBase && !SawRawOriginalBase) {
    if (Cur->getType()->isPointerTy())
      return Cur;
    if (Cur->getType() != Ty)
      Cur = Builder.CreateZExtOrTrunc(Cur, Ty);
    return Builder.CreateIntToPtr(Cur, llvm::PointerType::get(*Ctx, 0),
                                  "selmrgrawptr");
  }

  // All raw bases must share one read-only segment so a single materialized
  // global covers every table the select can reach. Mach-O keeps non-code data
  // such as __TEXT,__cstring inside an executable segment, while Mach-O/ELF
  // RELRO and COFF .rdata can carry relocated pointer slots. Preserve the same
  // representation owner as direct global-data resolution: executable bytes
  // use their bounded segment mirror, relocation-backed pointer tables use the
  // pointer mirror, and only pointer-free immutable data may use a raw rodata
  // embedding.
  const Segment *Seg = nullptr;
  std::optional<uint64_t> ExactOwner;
  bool SawUnownedBase = false;
  for (const ReadOnlyBaseIdentity &B : Bases) {
    const uint64_t LookupVA = B.OwnerVA == InvalidVA ? B.VA : B.OwnerVA;
    const Segment *BaseSeg = Img->getSegmentFor(LookupVA);
    if (!BaseSeg || (Seg && Seg != BaseSeg)) {
      failAmbiguousAddress("literal-ambiguity-L1706");
      return nullptr;
    }
    Seg = BaseSeg;
    if (B.OwnerVA == InvalidVA) {
      SawUnownedBase = true;
      continue;
    }
    if (ExactOwner && *ExactOwner != B.OwnerVA) {
      failAmbiguousAddress("literal-ambiguity-L1715");
      return nullptr;
    }
    ExactOwner = B.OwnerVA;
  }
  // An exact relocation occurrence and a value-only legacy candidate cannot
  // jointly prove one raw address model.  The same numeric VA may denote the
  // one-past end of one object and the beginning of another.
  if ((ExactOwner && SawUnownedBase) || !Seg) {
    failAmbiguousAddress("literal-ambiguity-L1724");
    return nullptr;
  }

  // Anchor the whole access uniformly: the merged value still carries the
  // original VA of whichever table was selected, so
  // `@run + (addr - run_start)` lands on the correct element of the rebuilt
  // canonical run for any reachable table + index.
  auto [G, Anchor] = materializeReadOnlyDataRun(Seg);
  if (!G) {
    if (!FatalCodePointerResolution && !FatalDataPointerResolution)
      failAmbiguousAddress("literal-ambiguity-L1735");
    else if (SawAmbiguous)
      *SawAmbiguous = true;
    return nullptr;
  }

  if (Cur->getType()->isPointerTy())
    Cur = Builder.CreatePtrToInt(Cur, Ty);
  else if (Cur->getType() != Ty)
    Cur = Builder.CreateZExtOrTrunc(Cur, Ty);
  llvm::Value *Off =
      Builder.CreateSub(Cur, llvm::ConstantInt::get(Ty, Anchor), "selmrgoff");
  return Builder.CreateGEP(llvm::Type::getInt8Ty(*Ctx), G, Off, "selmrgptr");
}

llvm::Value *MedLLVMEmitter::tryResolveLiteralPoolBase(
    const MedVar &AddrVar, uint16_t SizeHint, llvm::IRBuilder<> & /*Builder*/) {
  if (!CurMedFunc || !Img || AddrVar.isConst())
    return nullptr;

  // The whole address must fold to a constant VA *through* a literal-pool LOAD
  // (the ARM `ldr rN,[pc]; add rN,pc` address-of).  SawLoad distinguishes a
  // genuine PC-relative address-of from a plain computed constant that merely
  // equals a data VA, exactly as the function-pointer resolver does.
  bool SawLoad = false;
  auto VA = traceTableBaseConst(AddrVar, 0, &SawLoad);
  if (!VA || !SawLoad)
    return nullptr;

  // Redirect only into a genuine read-only data constant (a `.rodata` aggregate
  // initializer); a code VA is a function pointer and an executable literal
  // pool is left to the code-pointer path.
  // Never redirect a load aliasing an indexed store into the same base (a
  // read-write table the function mutates); the read-only gate above already
  // excludes it, but keep the symmetry with tryResolveLiteralPoolTable.
  if (StoredBasesFor != CurMedFunc) {
    StoredBasesFor = CurMedFunc;
    StoredConstBases.clear();
    for (const auto &Blk : CurMedFunc->Blocks)
      for (const auto &Op : Blk.Ops)
        if (Op.Opcode == NdOp::STORE &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.NumInputs >= 1)
          if (auto SB = indexedConstBase(Op.Inputs[0]))
            StoredConstBases.insert(*SB);
  }
  if (StoredConstBases.count(*VA))
    return nullptr;

  auto *G = tryResolveReadOnlyDataOccurrence(AddrVar, *VA, SizeHint);
  if (!G)
    return nullptr;
  if (auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(G->stripPointerCasts()))
    if (!GV->isConstant())
      return nullptr;
  return G;
}

} // namespace neverd
