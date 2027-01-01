//===- MedLLVMFuncBody.cpp - Per-function body emission --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-function LLVM body emission for MedLLVMEmitter: the synthetic frame
/// alloca and parameter seeding, basic-block creation and terminator
/// selection, the operation dispatch loop, the deferred computed-goto
/// dispatch stores, phi placement with critical-edge splitting, and the
/// native EH lowering hand-off.  The emitter core (types, the
/// memory-pointer primitive, function declaration and module emission)
/// lives in MedLLVMEmitter.cpp.
///
/// This is one indivisible member function plus the synthetic-stack
/// overflow helpers it alone uses, so it is a single translation unit.
///
//===----------------------------------------------------------------------===//

#include "../X86/MedLLVMSourceSEHFilter.h"
#include "MedLLVMDeadSlots.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/analysis/LLVMPrivateFrameRegions.h"
#include "neverd/backend/LLVMAnalysisDispatch.h"
#include "neverd/backend/LLVMControlFlowFailure.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/ParameterSites.h"
#include "neverd/backend/llvm/AArch64/LLVMAArch64ReturnProtection.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/WindowsEHNativeSource.h"
#include "neverd/backend/llvm/X86/I386SegmentPair.h"
#include "neverd/backend/llvm/X86/X64GuestEntryAsm.h"
#include "neverd/backend/llvm/X86/X86RegistrationFrame.h"
#include "neverd/backend/llvm/X86/X86ReturnTransferAsm.h"
#include "neverd/backend/llvm/X86/X86SystemStateNative.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/AArch64/AArch64AuthenticatedCall.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/MIPS/MIPSAccessChecks.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedMutableSource.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/WindowsStartup.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/ir/med/X86/X64LinuxBoot.h"
#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/HybridTransfer.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"
#include "neverd/loader/X86/X64DispatchFrame.h"
#include "neverd/loader/X86/X86GetPcThunk.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace neverd {

namespace {

uint64_t checkedSyntheticStackAdd(uint64_t Left, uint64_t Right) {
  if (Left > std::numeric_limits<uint64_t>::max() - Right)
    llvm::report_fatal_error("LLVM synthetic stack size overflow");
  return Left + Right;
}

uint64_t checkedSyntheticStackMul(uint64_t Left, uint64_t Right) {
  if (Right != 0 && Left > std::numeric_limits<uint64_t>::max() / Right)
    llvm::report_fatal_error("LLVM synthetic stack size overflow");
  return Left * Right;
}

uint64_t alignSyntheticStack(uint64_t Size) {
  constexpr uint64_t Mask = kSyntheticStackAlignment - 1;
  return checkedSyntheticStackAdd(Size, Mask) & ~Mask;
}

uint64_t positiveRangeEnd(int64_t Start, uint64_t Size) {
  if (Start >= 0)
    return checkedSyntheticStackAdd(static_cast<uint64_t>(Start), Size);
  uint64_t Distance = static_cast<uint64_t>(-(Start + 1)) + 1;
  return Size > Distance ? Size - Distance : 0;
}

// The unlocked lift expresses the failed write cycle as a store of Old.
// Fuse only the complete, same-instruction SSA chain from X86LiftAtomic.
// In particular a later independent store must remain a separate effect.
bool isSegmentPair(llvm::ArrayRef<MedOp> Ops) {
  if (Ops.size() < 4)
    return false;
  const auto &Load = Ops[0], &Compare = Ops[1], &Select = Ops[2],
             &Store = Ops[3];
  if (Load.Addr == InvalidVA || Load.NumInputs != 1 || Load.Output.Size != 8 ||
      Load.Output.Kind != MedVar::Temp || Load.ReturnAddressRead ||
      (Load.MemoryAddressSpace != NdMemoryAddressSpace::X86FS &&
       Load.MemoryAddressSpace != NdMemoryAddressSpace::X86GS))
    return false;
  for (const auto &Op : Ops.take_front(4))
    if (Op.Dead || Op.Addr != Load.Addr ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
  return Compare.Opcode == NdOp::INT_EQUAL && Compare.NumInputs == 2 &&
         Compare.Inputs[0] == Load.Output && Compare.Inputs[1].Size == 8 &&
         Compare.Inputs[1] != Load.Output && Compare.Output.Size == 1 &&
         Select.Opcode == NdOp::SELECT && Select.NumInputs == 3 &&
         Select.Inputs[0] == Compare.Output && Select.Inputs[1].Size == 8 &&
         Select.Inputs[1] != Load.Output && Select.Inputs[2] == Load.Output &&
         Select.Output.Size == 8 && Store.Opcode == NdOp::STORE &&
         Store.NumInputs == 2 &&
         Store.MemoryAddressSpace == Load.MemoryAddressSpace &&
         Store.Inputs[0] == Load.Inputs[0] && Store.Inputs[1] == Select.Output;
}

bool isPredicatedObservableEffect(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::LOAD:
  case NdOp::STORE:
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG:
  case NdOp::INTRINSIC:
  case NdOp::INDIR_BR:
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::RETURN:
    return true;
  default:
    return false;
  }
}

/// Find the end of a flattened predicated instruction with an observable
/// effect.  LowToMed keeps every operation's source address, so an internal
/// guard and the effects it skips remain one same-address slice after SSA
/// construction.  Loads are observable here as well as stores and controls:
/// even a discarded load may fault or touch MMIO.  Ordinary conditional
/// branches have no later observable effect at that address and are not
/// matched.
std::optional<size_t> predicatedEffectEnd(const MedBlock &Block,
                                          size_t GuardIndex) {
  if (GuardIndex >= Block.Ops.size() ||
      Block.Ops[GuardIndex].Opcode != NdOp::COND_BR)
    return std::nullopt;

  size_t End = GuardIndex + 1;
  while (End < Block.Ops.size() &&
         Block.Ops[End].Addr == Block.Ops[GuardIndex].Addr)
    ++End;
  for (size_t I = GuardIndex + 1; I < End; ++I)
    if (isPredicatedObservableEffect(Block.Ops[I].Opcode))
      return End;
  return std::nullopt;
}

} // anonymous namespace

llvm::Function *MedLLVMEmitter::emitFunc(const MedFunc &Func) {
  EmittingMutableBody = false;
  MutableValueBlock = nullptr;
  MutableBlockValues.clear();
  if (Func.Blocks.empty())
    return nullptr;

  CurMedFunc = &Func;
  // The index-constraint proofs keep one view of this function while it is
  // emitted; an emission nested inside keeps its own.
  const MedFunc *OuterIndexConstraintScope = IndexConstraintScope;
  auto OuterIndexConstraintView = std::move(IndexConstraintView);
  IndexConstraintScope = &Func;
  IndexConstraintView.reset();
  llvm::scope_exit RestoreIndexConstraintScope([&] {
    IndexConstraintScope = OuterIndexConstraintScope;
    IndexConstraintView = std::move(OuterIndexConstraintView);
  });
  AArch64ReturnProtectionOps.clear();
  AArch64ReturnProtectionPhis.clear();
  AArch64ReturnProtectionAddressReads.clear();
  AggregateCallResults.clear();
  AArch64AuthenticatedCalls.clear();
  AArch64CallAuthentications.clear();
  if (TargetArch == Arch::AArch64)
    for (const auto &Call : findAArch64AuthenticatedCalls(Func)) {
      AArch64AuthenticatedCalls.try_emplace(Call.Call, Call.Authentication);
      AArch64CallAuthentications.insert(Call.Authentication);
    }
  auto ReturnProtection =
      TargetArch == Arch::AArch64
          ? findAArch64ReturnProtection(Func, TargetFormat,
                                        Img && Img->AArch64LinuxKernel)
          : std::nullopt;
  if (ReturnProtection) {
    AArch64ReturnProtectionAddressReads =
        std::move(ReturnProtection->AddressReads);
    AArch64ReturnProtectionOps.insert(ReturnProtection->Operations.begin(),
                                      ReturnProtection->Operations.end());
    AArch64ReturnProtectionPhis.insert(ReturnProtection->Phis.begin(),
                                       ReturnProtection->Phis.end());
  }
  const bool RegistrationSEH =
      Func.ExceptionMetadata &&
      classifyWindowsEHNativeSource(*Func.ExceptionMetadata, TargetArch,
                                    TargetFormat,
                                    WindowsEHNativeCapability::IRLowering)
              .Model == WindowsEHNativeSourceModel::X86RegistrationSEH;
  ensureFeasibleEdgeCache();
  auto IsDeadBlock = [&](int Id) {
    return !Func.SkippedSSA && !RegistrationSEH &&
           FeasibleEdgeState == FeasibleEdgeCacheState::Ready &&
           !FeasibleBlocks.count(Id);
  };
  MutableReturnValue.reset();
  const MedMutableSourcePlan *MutablePlan = nullptr;
  if (Func.SkippedSSA) {
    auto It = MutableSourcePlans.find(&Func);
    if (It == MutableSourcePlans.end())
      throw std::runtime_error("mutable LLVM source lacks its validated plan");
    MutablePlan = &It->second;
    MutableReturnValue = MutablePlan->ReturnValue;
  }
  PendingX87Status = nullptr;
  PendingX87StatusBlock = nullptr;

  const auto Declare = [&] {
    auto *LLVMFunc = declareFunc(Func);
    if (Func.AnalysisOnly)
      LLVMFunc->addFnAttr(llvm_analysis_dispatch::FunctionAttribute);
    if (ReturnProtection)
      setLLVMAArch64ReturnProtection(*LLVMFunc, ReturnProtection->Protection);
    if (Func.HasUnresolvedSEHFrame)
      LLVMFunc->addFnAttr(windows_eh_md::UnresolvedSourceFrame);
    return LLVMFunc;
  };
  // A proved physical body emits one basic asm statement. Its ADRP labels
  // carry the relocations. There are no scalar call arguments or stores
  // from the discarded MedIR expressions to audit.
  if (Func.AArch64SVEContextRestore) {
    auto *LLVMFunc = Declare();
    if (Func.ReturnsNoValue)
      llvm_value_provenance::markReturnsNoValue(*LLVMFunc);
    LLVMFunc->addFnAttr(llvm::Attribute::Naked);
    LLVMFunc->addFnAttr(llvm::Attribute::NoInline);
    LLVMFunc->addFnAttr(AArch64SVEContextRestoreAttribute);
    if (Img && Img->AArch64LinuxKernel &&
        Img->AArch64LinuxKernel->isExceptionVectorTable(Func.Entry))
      LLVMFunc->setAlignment(
          llvm::Align(AArch64LinuxKernelMetadata::VectorAlignment));
    llvm::IRBuilder<> Builder(&LLVMFunc->getEntryBlock());
    auto *Type = llvm::FunctionType::get(Builder.getVoidTy(), false);
    Builder.CreateCall(llvm::InlineAsm::get(
        Type, *Func.AArch64SVEContextRestore, "~{memory}", true));
    Builder.CreateUnreachable();
    if (SourceMap)
      SourceMap->Functions[Func.Entry] = LLVMFunc;
    return LLVMFunc;
  }
  // A page fragment or truncated exact address is an incomplete relocation
  // relation, not a runtime value.
  // Build one function-wide taint closure, then audit every observable sink
  // before opcode/ABI-specific lowering can bypass a local pointer helper.
  // This is linear in the SSA graph (including arbitrarily deep chains) and
  // cycle-safe, unlike repeating a bounded recursive walk for every load,
  // store, atomic, branch, call argument, indirect target, and return.
  using FragmentKey = AddressProvenanceVarKey;
  auto FragmentVarKey = [](const MedVar &V) {
    return addressProvenanceVarKey(V);
  };
  auto IsDirectFragment = [&](const MedVar &V) {
    return V.isConst() && occurrenceHasAddressFragmentTaint(V);
  };
  std::map<FragmentKey, std::vector<FragmentKey>> FragmentUses;
  AddressFragmentTaintFor = &Func;
  AddressFragmentTaint.clear();
  std::vector<FragmentKey> FragmentWork;
  std::vector<const MedOp *> FragmentReloads;
  bool HasFragmentConstant = false;
  auto SeedOutput = [&](const MedVar &Output) {
    if (!Output.isConst() && Output.Size > 0) {
      const FragmentKey Key = FragmentVarKey(Output);
      if (AddressFragmentTaint.insert(Key).second)
        FragmentWork.push_back(Key);
    }
  };
  auto AddFlow = [&](const MedVar &Input, const MedVar &Output) {
    if (Output.isConst() || Output.Size == 0)
      return;
    if (IsDirectFragment(Input)) {
      SeedOutput(Output);
      return;
    }
    if (!Input.isConst())
      FragmentUses[FragmentVarKey(Input)].push_back(FragmentVarKey(Output));
  };
  for (const MedBlock &Block : Func.Blocks) {
    if (IsDeadBlock(Block.Id))
      continue;
    for (const MedOp &Op : Block.Ops) {
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        HasFragmentConstant |= IsDirectFragment(Op.Inputs[I]);
      // Track semantic value flow, not mere operand use.  A memory address
      // does not taint the value loaded from it, a call target/argument does
      // not taint the callee's return value, and SELECT's condition does not
      // taint either value arm.  All ordinary arithmetic/forwarding operations
      // remain conservative: if a fragment participates, the result stays
      // tainted until LowToMed has replaced a canonical completion with an
      // exact-address COPY.
      switch (Op.Opcode) {
      case NdOp::LOAD:
        FragmentReloads.push_back(&Op);
        break;
      case NdOp::STORE:
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_ADD:
      case NdOp::ATOMIC_CMPXCHG:
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::RETURN:
      case NdOp::BRANCH:
      case NdOp::COND_BR:
      case NdOp::INDIR_BR:
        break;
      case NdOp::INTRINSIC:
        if (!atomicIntrinsicAddressInput(Op))
          for (uint8_t I = 0; I < Op.NumInputs; ++I)
            AddFlow(Op.Inputs[I], Op.Output);
        break;
      case NdOp::SELECT:
        for (uint8_t I = 1; I < Op.NumInputs; ++I)
          AddFlow(Op.Inputs[I], Op.Output);
        break;
      default:
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          AddFlow(Op.Inputs[I], Op.Output);
        break;
      }
    }
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args) {
        if (classifyPhiIncomingEdge(Phi, Pred) ==
            PhiEdgeFeasibility::Infeasible)
          continue;
        HasFragmentConstant |= IsDirectFragment(Arg);
        AddFlow(Arg, Phi.Output);
      }
  }
  // No SSA value or frame reload can acquire an incomplete relocation when
  // the function contains no such constant. Reaching-store analysis is a
  // whole-CFG proof per reload; building thousands of those proofs merely to
  // propagate an empty taint set made large scalar functions quadratic.
  // Scan STORE inputs too: a fragment can first enter SSA through a reload.
  if (HasFragmentConstant)
    for (const MedOp *Load : FragmentReloads) {
      ++AddressProvenanceWork.FragmentReloadProofs;
      std::vector<MedVar> Sources;
      if (collectFrameReloadSources(*Load, Sources))
        for (const MedVar &Source : Sources)
          AddFlow(Source, Load->Output);
    }
  while (!FragmentWork.empty()) {
    const FragmentKey Current = FragmentWork.back();
    FragmentWork.pop_back();
    auto It = FragmentUses.find(Current);
    if (It == FragmentUses.end())
      continue;
    for (const FragmentKey &User : It->second)
      if (AddressFragmentTaint.insert(User).second)
        FragmentWork.push_back(User);
  }
  auto RejectFragment = [&](const MedVar &V, const char *Sink) {
    rejectEscapingAddressFragment(V, Sink);
  };
  for (const MedBlock &Block : Func.Blocks) {
    if (IsDeadBlock(Block.Id))
      continue;
    for (size_t OpIndex = 0; OpIndex < Block.Ops.size(); ++OpIndex) {
      const MedOp &Op = Block.Ops[OpIndex];
      // Audit only values that actually escape or affect observable control.
      // Memory addresses are completed by their format/architecture-specific
      // resolver and are rejected at the raw fallback site if that owner
      // cannot prove them.
      switch (Op.Opcode) {
      case NdOp::STORE:
        // Only a tainted value needs the local-spill exemption. Ordinary
        // scalar stores must not each replay the function-wide alias/reload
        // proof merely to discover that there is no fragment to reject.
        if (Op.NumInputs >= 2 &&
            (!occurrenceHasAddressFragmentTaint(Op.Inputs[1]) ||
             addressFragmentCanStayInLocalFrameSlot(Op.Inputs[0],
                                                    Op.Inputs[1].Size)))
          break;
        [[fallthrough]];
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_ADD:
        if (Op.NumInputs >= 2)
          RejectFragment(Op.Inputs[1], "a stored value");
        break;
      case NdOp::ATOMIC_CMPXCHG:
        for (uint8_t I = 1; I < Op.NumInputs; ++I)
          RejectFragment(Op.Inputs[I], "an atomic stored value");
        break;
      case NdOp::INDIR_CALL:
        if (Op.NumInputs >= 1)
          RejectFragment(Op.Inputs[0], "an indirect call target");
        [[fallthrough]];
      case NdOp::CALL:
        if (const MedCallInfo *CI = Func.findCall(Block.Id, OpIndex))
          for (const MedVar &Arg : CI->Args)
            RejectFragment(Arg, "a call argument");
        break;
      case NdOp::INDIR_BR:
        if (Op.NumInputs >= 1)
          RejectFragment(Op.Inputs[0], "an indirect branch target");
        break;
      case NdOp::COND_BR:
        if (Op.NumInputs >= 2)
          RejectFragment(Op.Inputs[1], "a branch condition");
        break;
      case NdOp::SELECT:
        if (Op.NumInputs >= 1)
          RejectFragment(Op.Inputs[0], "a select condition");
        break;
      case NdOp::INTRINSIC: {
        const std::optional<uint8_t> AddressInput =
            atomicIntrinsicAddressInput(Op);
        for (uint8_t I = 1; I < Op.NumInputs; ++I)
          if (!AddressInput || I != *AddressInput)
            RejectFragment(Op.Inputs[I], "an intrinsic value argument");
        break;
      }
      default:
        break;
      }
    }
  }
  if (FatalDataPointerResolution)
    return nullptr;
  collectSuppressedTableAddressOps(Func);
  if (FatalCodePointerResolution || FatalDataPointerResolution)
    return nullptr;

  auto *LLVMFunc = Declare();
  if (Img && PreserveUnknownSourceValues && !Func.SourceTypeHint &&
      !Func.AnalystStackFrame) {
    const auto Dispatch = x64DispatchFrame(*Img, Func.Entry);
    const auto Assembly =
        Dispatch ? x64DispatchFrameAssembly(*Dispatch)
                 : x86LinuxNativeFrame(*Img, Func.Entry, Func.Name);
    if (!Assembly.empty()) {
      // Source inspection keeps the physical interface intact. In particular,
      // a C prologue cannot run on the guest's interrupted or changing stack.
      if (!Dispatch && Func.ReturnsNoValue)
        llvm_value_provenance::markReturnsNoValue(*LLVMFunc);
      LLVMFunc->addFnAttr(llvm::Attribute::Naked);
      LLVMFunc->addFnAttr(llvm::Attribute::NoInline);
      if (Dispatch)
        LLVMFunc->setCallingConv(llvm::CallingConv::Win64);
      LLVMFunc->addFnAttr(Dispatch ? "neverd.x64_dispatch_frame"
                                   : "neverd.x86_linux_frame",
                          Assembly);
      auto *Entry = LLVMFunc->empty()
                        ? llvm::BasicBlock::Create(*Ctx, "entry", LLVMFunc)
                        : &LLVMFunc->getEntryBlock();
      llvm::IRBuilder<> Builder(Entry);
      auto *Type = llvm::FunctionType::get(llvm::Type::getVoidTy(*Ctx), false);
      std::string Escaped;
      for (char C : Assembly) {
        Escaped += C;
        if (C == '$')
          Escaped += C;
      }
      Builder.CreateCall(
          llvm::InlineAsm::get(Type, Escaped, "~{memory}", true));
      Builder.CreateUnreachable();
      if (SourceMap)
        SourceMap->Functions[Func.Entry] = LLVMFunc;
      return LLVMFunc;
    }
  }
  if (Img)
    if (auto Reg = x86GetPcThunkRegister(*Img, Func.Entry)) {
      // These helpers return in a selected machine register, including
      // callee-saved registers that no ordinary C signature describes.
      LLVMFunc->addFnAttr(llvm::Attribute::Naked);
      LLVMFunc->addFnAttr(llvm::Attribute::NoInline);
      LLVMFunc->addFnAttr("neverd.x86_get_pc_thunk", std::to_string(*Reg));
      // Module emission has already prepared the original entry block for
      // block-address users. Fill that block instead of appending an
      // unreachable second entry after the empty skeleton.
      auto *Entry = LLVMFunc->empty()
                        ? llvm::BasicBlock::Create(*Ctx, "entry", LLVMFunc)
                        : &LLVMFunc->getEntryBlock();
      llvm::IRBuilder<> Builder(Entry);
      auto *Type = llvm::FunctionType::get(llvm::Type::getVoidTy(*Ctx), false);
      Builder.CreateCall(llvm::InlineAsm::get(Type, x86GetPcThunkAssembly(*Reg),
                                              "~{memory}", true));
      Builder.CreateUnreachable();
      if (SourceMap)
        SourceMap->Functions[Func.Entry] = LLVMFunc;
      return LLVMFunc;
    }

  if (Func.ReturnsNoValue &&
      !LLVMFunc->hasFnAttribute(windows_eh_md::HandlerResumesParent))
    llvm_value_provenance::markReturnsNoValue(*LLVMFunc);
  // PUSHF/POPF assembly writes below the compiler's stack pointer. A memory
  // clobber does not reserve that footprint: SysV spills must use a real frame.
  if (TargetArch == Arch::X86 || TargetArch == Arch::X64)
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
            Op.Inputs[0].isConst() &&
            (static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
                 Intrinsic::Pushf ||
             static_cast<Intrinsic>(Op.Inputs[0].ConstVal) == Intrinsic::Popf))
          LLVMFunc->addFnAttr(llvm::Attribute::NoRedZone);
  emitExceptionMetadata(Func, *LLVMFunc);
  CurFunc = LLVMFunc;
  if (SourceMap)
    SourceMap->Functions[Func.Entry] = LLVMFunc;
  VarAllocs.clear();
  DeferredCodeCopies.clear();
  CallSiteAddrs.clear();
  RegistrationChainIR.clear();
  RegistrationIncomingIR.clear();
  RegistrationMemoryIR.clear();
  SEHRegisterSlots.clear();
  ParamArgs.clear();
  ParamRegoffMap.clear();
  DynVlaBases.clear();
  PendingDispatchStores.clear();
  FrameAlloca = nullptr;
  FrameBaseInt = nullptr;
  FrameEntrySPOffset = 0;
  EHExceptionAlloca = nullptr;
  EHSelectorAlloca = nullptr;
  SEHExceptionCodeSlots.clear();

  // Where each argument arrives, for a writer binding a debug signature: the
  // places MedToHigh gives HighC's parameters.
  if (LLVMFunc->arg_size() == Func.Params.size()) {
    std::vector<parameter_sites::Site> Sites;
    for (const MedVar &Param : Func.Params)
      Sites.push_back({Param.RegOff, Param.Id});
    parameter_sites::setParameterSites(*LLVMFunc, Sites);
  }
  unsigned PI = 0;
  for (auto &Arg : LLVMFunc->args()) {
    if (PI < Func.Params.size()) {
      std::string PName;
      if (Func.hasTypeInfo() && PI < Func.TypedParams.size())
        PName = Func.TypedParams[PI].Name;
      else
        PName = Func.Params[PI].display();
      Arg.setName(PName);
      ParamArgs[PName] = &Arg;
      std::string OrigName = Func.Params[PI].display();
      if (OrigName != PName)
        ParamArgs[OrigName] = &Arg;
      if ((Func.Params[PI].Kind == MedVar::Param ||
           Func.Params[PI].Kind == MedVar::Reg) &&
          Func.Params[PI].RegOff != kNoParamReg)
        ParamRegoffMap[Func.Params[PI].RegOff] = &Arg;
    }
    ++PI;
  }

  const bool NeedsWindowsEHPrologue =
      TargetArch == Arch::X64 && TargetFormat == BinaryFormat::COFF &&
      Func.ExceptionMetadata &&
      (Func.ExceptionMetadata->Personality ==
           ExceptionPersonality::CSpecificHandler ||
       Func.ExceptionMetadata->Personality ==
           ExceptionPersonality::CxxFrameHandler3);
  const bool NeedsFrameSetup =
      Func.FrameSize > 0 || Func.FrameHeadroom > 0 || Func.IsVariadic ||
      !Func.MutableStackParamHomes.empty() || !Func.EntryFrameWords.empty();
  llvm::BasicBlock *FrameSetupBB = nullptr;
  if (NeedsFrameSetup || NeedsWindowsEHPrologue) {
    llvm::BasicBlock *InsertBefore =
        LLVMFunc->empty() ? nullptr : &LLVMFunc->getEntryBlock();
    FrameSetupBB = llvm::BasicBlock::Create(*Ctx, kFrameSetupBlock, LLVMFunc,
                                            InsertBefore);
    if (NeedsFrameSetup) {
      const auto &TRI = getTargetRegInfo(TargetArch);
      llvm::IRBuilder<> FrameB(FrameSetupBB);
      // Preserve the target ABI's entry-SP residue: AArch64 enters aligned,
      // x86-64 is 8 mod 16, and System V and Darwin i386 are 12 mod 16.
      uint64_t AlignedFrameSize = alignSyntheticStack(
          Func.FrameSize > 0 ? static_cast<uint64_t>(Func.FrameSize) : 0);
      const int64_t Bias = privateFrameBias(Func, TargetArch, TargetFormat);
      uint64_t EntryResidue =
          Bias ? 0
               : syntheticEntryStackResidue(TargetArch, TargetFormat,
                                            Func.EntryKind);
      uint64_t FrameBaseOffset =
          checkedSyntheticStackAdd(AlignedFrameSize, EntryResidue);
      uint64_t FrameAlignment = 16;
      if (TargetArch == Arch::X86 && TargetFormat == BinaryFormat::COFF)
        std::tie(FrameBaseOffset, FrameAlignment) =
            x86RegistrationFrameStorage(Func, FrameBaseOffset, FrameAlignment);
      FrameEntrySPOffset = FrameBaseOffset;
      // A variadic function reads its overflow (incoming-stack) arguments at
      // entry_sp + base + i*slot, above frame_end.  Reserve headroom there
      // (kept separate from frame_end so the SP self-copy stays at frame_end)
      // and spill the recovered overflow stack parameters into it below.
      uint64_t Headroom = 0;
      // If no overflow arguments were recovered as LLVM parameters, the
      // variadic walk still reads the caller's native entry-stack area. Putting
      // generic positive stack slots in local headroom would shadow that area
      // with uninitialised storage.  Explicitly seeded homes below remain safe.
      // A convention that reserves a home slot for each register argument
      // (Win64) is the exception: its variadic prologue spills the registers
      // there itself and the walk reads them back, so the headroom must hold
      // them.
      const bool RegisterHomes =
          TRI.integerArgumentLayout(TargetFormat).CallStackBase > 0;
      uint64_t MaxHomeEnd = 0;
      if (!Bias &&
          !(Func.IsVariadic && Func.VariadicOverflowCount == 0 &&
            !RegisterHomes) &&
          Func.FrameHeadroom > 0)
        MaxHomeEnd = static_cast<uint64_t>(Func.FrameHeadroom);
      if (Func.IsVariadic && Func.VariadicOverflowCount > 0) {
        uint64_t OverflowBytes = checkedSyntheticStackMul(
            static_cast<uint64_t>(Func.VariadicOverflowCount),
            static_cast<uint64_t>(TRI.PointerSize));
        MaxHomeEnd =
            std::max(MaxHomeEnd, positiveRangeEnd(Func.VariadicOverflowBase,
                                                  OverflowBytes));
      }
      // Written incoming stack-argument home slots (a parameter updated in
      // place) also live above frame_end and are seeded at entry below, so the
      // headroom must cover them too.
      for (const auto &Home : Func.MutableStackParamHomes)
        MaxHomeEnd = std::max(MaxHomeEnd,
                              positiveRangeEnd(Home.second, TRI.PointerSize));
      for (const int64_t Word : Func.EntryFrameWords)
        MaxHomeEnd =
            std::max(MaxHomeEnd, positiveRangeEnd(Word, TRI.PointerSize));
      if (MaxHomeEnd > 0) {
        // Only a va_arg walk can read past its last materialized word.
        // Fixed incoming accesses already include their complete widths.
        if (Func.IsVariadic)
          MaxHomeEnd = checkedSyntheticStackAdd(
              MaxHomeEnd, static_cast<uint64_t>(limits::kVariadicOverflowSlop));
        Headroom = alignSyntheticStack(MaxHomeEnd);
      }
      uint64_t StorageSize =
          checkedSyntheticStackAdd(FrameBaseOffset, Headroom);
      auto *FrameTy =
          llvm::ArrayType::get(llvm::Type::getInt8Ty(*Ctx), StorageSize);
      FrameAlloca = FrameB.CreateAlloca(FrameTy, nullptr, "frame");
      FrameAlloca->setAlignment(llvm::Align(FrameAlignment));
      if (Func.ObjectRegions)
        setFrameRegions(*FrameAlloca, *Func.ObjectRegions);
      auto *FrameEnd = FrameB.CreateInBoundsGEP(
          llvm::Type::getInt8Ty(*Ctx), FrameAlloca,
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), FrameBaseOffset),
          "frame_end");
      auto *AddressType = hasMIPS32BitAddressIn64BitGPR(TargetArch)
                              ? FrameB.getInt32Ty()
                              : FrameB.getInt64Ty();
      FrameBaseInt = FrameB.CreateSExtOrTrunc(
          FrameB.CreatePtrToInt(FrameEnd, AddressType, kRspInitValue),
          FrameB.getInt64Ty(), kRspInitValue);
      // The raw register can point below the allocation. Subtract only
      // after ptrtoint: no out-of-bounds inbounds GEP may denote it.
      if (Bias)
        FrameBaseInt =
            FrameB.CreateSub(FrameBaseInt, FrameB.getInt64(Bias), "biased_sp");

      // Spill the variadic overflow stack parameters (the trailing parameters)
      // into the headroom at entry_sp + base + i*slot, so the unchanged va_arg
      // walk — which the LLVM optimizer resolves to those addresses — reads the
      // caller's overflow arguments instead of uninitialised frame memory.
      if (Func.IsVariadic && Func.VariadicOverflowCount > 0) {
        const int K = Func.VariadicOverflowCount;
        const int NumParams = static_cast<int>(Func.Params.size());
        std::vector<llvm::Argument *> OverflowArgs;
        int PIdx = 0;
        for (auto &A : LLVMFunc->args()) {
          if (PIdx >= NumParams - K && PIdx < NumParams)
            OverflowArgs.push_back(&A);
          ++PIdx;
        }
        for (int I = 0; I < static_cast<int>(OverflowArgs.size()); ++I) {
          int64_t Off = Func.VariadicOverflowBase +
                        static_cast<int64_t>(I) * TRI.PointerSize;
          auto *AddrInt = FrameB.CreateAdd(
              FrameBaseInt, llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx),
                                                   static_cast<uint64_t>(Off)));
          auto *AddrPtr =
              FrameB.CreateIntToPtr(AddrInt, llvm::PointerType::get(*Ctx, 0));
          FrameB.CreateStore(OverflowArgs[I], AddrPtr);
        }
      }

      // Seed each written incoming stack-argument home slot with its parameter
      // so the in-IR memory loads/stores through [frame_end + Off] read the
      // argument and observe later in-place writes (mirrors the variadic
      // overflow spill).
      if (!Func.MutableStackParamHomes.empty()) {
        const int NumParams = static_cast<int>(Func.Params.size());
        std::vector<llvm::Argument *> ArgPtrs;
        for (auto &A : LLVMFunc->args())
          ArgPtrs.push_back(&A);
        for (const auto &[PIdx, Off] : Func.MutableStackParamHomes) {
          if (PIdx < 0 || PIdx >= NumParams ||
              PIdx >= static_cast<int>(ArgPtrs.size()))
            continue;
          auto *AddrInt = FrameB.CreateAdd(
              FrameBaseInt, llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx),
                                                   static_cast<uint64_t>(Off)));
          auto *AddrPtr =
              FrameB.CreateIntToPtr(AddrInt, llvm::PointerType::get(*Ctx, 0));
          FrameB.CreateStore(ArgPtrs[PIdx], AddrPtr);
        }
      }

      // The machine frame a processor exception enters below: what a call
      // would leave as the return address and home slots, read where the
      // stack holds it. The address (not the value) of the C return slot is
      // the stack pointer at entry, which inlining would lose.
      if (!Func.EntryFrameWords.empty()) {
        LLVMFunc->addFnAttr(llvm::Attribute::NoInline);
        auto *Entry = FrameB.CreateIntrinsic(
            llvm::Intrinsic::addressofreturnaddress, {FrameB.getPtrTy()}, {},
            nullptr, "entry_sp");
        const llvm::Align Alignment(TRI.PointerSize);
        const auto Incoming = [&](int64_t Off) -> llvm::Value * {
          return Off ? FrameB.CreateConstGEP1_64(FrameB.getInt8Ty(), Entry, Off)
                     : Entry;
        };
        const auto Slot = [&](int64_t Off) {
          return FrameB.CreateIntToPtr(
              FrameB.CreateAdd(FrameBaseInt, FrameB.getInt64(Off)),
              FrameB.getPtrTy());
        };
        for (const auto &[Off, Bytes] : Func.entryFrameRuns(TRI.PointerSize)) {
          if (Bytes > kX64MachineFrameBytes + kX64ErrorCodeBytes) {
            FrameB.CreateMemCpy(Slot(Off), Alignment, Incoming(Off), Alignment,
                                Bytes);
            continue;
          }
          for (int64_t Word = Off; Word < Off + int64_t(Bytes);
               Word += TRI.PointerSize)
            FrameB.CreateAlignedStore(
                FrameB.CreateAlignedLoad(FrameB.getIntNTy(TRI.PointerSize * 8),
                                         Incoming(Word), Alignment,
                                         "machine_frame"),
                Slot(Word), Alignment);
        }
      }
    }
  }

  DataSizeHints.clear();
  {
    constexpr uint64_t kMin = limits::kMinGlobalDataAddr;
    std::map<std::pair<int, int>, uint64_t> ConstMap;
    for (const auto &Blk : Func.Blocks) {
      for (const auto &Op : Blk.Ops) {
        if (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
            Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal > kMin) {
          ConstMap[{Op.Output.Id, Op.Output.SSAVer}] = Op.Inputs[0].ConstVal;
        }
        uint64_t AddrVal = 0;
        uint16_t DataWidth = 0;
        if (Op.Opcode == NdOp::LOAD &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.NumInputs >= 1) {
          DataWidth = Op.Output.Size;
          if (Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal > kMin)
            AddrVal = Op.Inputs[0].ConstVal;
          else {
            auto It = ConstMap.find({Op.Inputs[0].Id, Op.Inputs[0].SSAVer});
            if (It != ConstMap.end())
              AddrVal = It->second;
          }
        } else if (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                   (Op.Opcode == NdOp::STORE ||
                    Op.Opcode == NdOp::ATOMIC_XCHG ||
                    Op.Opcode == NdOp::ATOMIC_ADD ||
                    Op.Opcode == NdOp::ATOMIC_CMPXCHG) &&
                   Op.NumInputs >= 2) {
          DataWidth = Op.Inputs[1].Size;
          if (Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal > kMin)
            AddrVal = Op.Inputs[0].ConstVal;
          else {
            auto It = ConstMap.find({Op.Inputs[0].Id, Op.Inputs[0].SSAVer});
            if (It != ConstMap.end())
              AddrVal = It->second;
          }
        }
        if (AddrVal && DataWidth > 0) {
          auto &Cur = DataSizeHints[AddrVal];
          if (DataWidth > Cur)
            Cur = DataWidth;
        }
      }
    }
  }

  std::map<int, llvm::BasicBlock *> BBMap;
  std::map<int, std::vector<llvm::BasicBlock *>> ConceptualExits;
  llvm::DenseMap<va_t, llvm::BasicBlock *> AddressToBlock;
  llvm::DenseMap<int, va_t> BlockToAddress;
  for (auto &Blk : Func.Blocks) {
    auto Prepared = PreparedFuncBlocks.find({Func.Entry, Blk.Id});
    if (Prepared == PreparedFuncBlocks.end())
      llvm::report_fatal_error("missing pre-created MedLLVM block skeleton");
    llvm::BasicBlock *BB = Prepared->second;
    BBMap[Blk.Id] = BB;
    ConceptualExits[Blk.Id].push_back(BB);
    if (Blk.Role == MedBlockRole::HandlerResume)
      continue;
    const va_t Address = Blk.StartAddr != 0 || Blk.Ops.empty()
                             ? Blk.StartAddr
                             : Blk.Ops.front().Addr;
    AddressToBlock.try_emplace(Address, BB);
    BlockToAddress.try_emplace(Blk.Id, Address);
  }

  auto blockAtAddress = [&](va_t Address) -> llvm::BasicBlock * {
    auto It = AddressToBlock.find(Address);
    return It != AddressToBlock.end() ? It->second : nullptr;
  };

  if (!Func.Blocks.empty()) {
    int EntryId = Func.Blocks.front().Id;
    if (FrameSetupBB) {
      llvm::IRBuilder<> FB(FrameSetupBB);
      FB.CreateBr(BBMap[EntryId]);
    } else {
      bool EntryHasPreds = false;
      for (auto &Blk : Func.Blocks) {
        for (int SId : Blk.Succs) {
          if (SId == EntryId) {
            EntryHasPreds = true;
            break;
          }
        }
        if (EntryHasPreds)
          break;
      }
      if (EntryHasPreds) {
        auto *RealEntry = &LLVMFunc->getEntryBlock();
        auto *LoopTarget = BBMap[EntryId];
        auto *NewEntry =
            llvm::BasicBlock::Create(*Ctx, "entry", LLVMFunc, RealEntry);
        llvm::IRBuilder<> EntryB(NewEntry);
        EntryB.CreateBr(LoopTarget);
        LoopTarget->moveAfter(NewEntry);
      }
    }
  }

  SubRegPropMap.clear();

  if (MutablePlan) {
    // Allocate all mutable identities before emitting any block. Seed only
    // validated upward-exposed register reads from their actual arguments;
    // other slots are definitely assigned before every reachable read.
    // This setup also precedes the synthetic entry branch for entry loops.
    for (const auto &V : MutablePlan->Variables) {
      if (V.Kind == MedVar::Param)
        continue;
      auto &Entry = CurFunc->getEntryBlock();
      llvm::IRBuilder<> Setup(&Entry, Entry.begin());
      llvm::Value *Initial = nullptr;
      if (MutablePlan->EntryValues.count(V.Id)) {
        if (!ParamRegoffMap.count(V.RegOff))
          throw std::runtime_error(
              "mutable LLVM source reads an unbound entry register");
        Initial = getVar(V, Setup);
      }
      auto *Slot = Setup.CreateAlloca(sizeToType(V.Size), nullptr, V.display());
      if (Initial)
        Setup.CreateStore(Initial, Slot);
      VarAllocs[{V.Id, V.SSAVer}] = Slot;
    }
  }

  // Use the exact SSA identity, not the parameter fallback by register
  // number: a later clobber must never see this entry value.
  const auto CaptureEntryRegister = [&](const MedVar &V, uint16_t Bytes) {
    auto &Entry = CurFunc->getEntryBlock();
    llvm::IRBuilder<> B(&Entry, Entry.getFirstInsertionPt());
    auto *Word = B.getIntNTy(V.Size * 8);
    auto *Type = llvm::FunctionType::get(B.getIntNTy(Bytes * 8), false);
    auto *Read = llvm::InlineAsm::get(Type, X64GuestEntryAsm,
                                      x64GuestEntryConstraint(V.RegOff, Bytes),
                                      /*hasSideEffects=*/true);
    auto *Slot = B.CreateAlloca(Word, nullptr, V.display());
    B.CreateStore(B.CreateTruncOrBitCast(B.CreateCall(Read), Word), Slot);
    VarAllocs[{V.Id, V.SSAVer}] = Slot;
  };
  bool Captured = false;
  if (PreserveUnknownSourceValues && Img &&
      (TargetArch == Arch::X64 || TargetArch == Arch::X86) &&
      (TargetFormat == BinaryFormat::ELF ||
       TargetFormat == BinaryFormat::COFF)) {
    const auto Inputs = TargetFormat == BinaryFormat::COFF
                            ? windowsStartup(*Img, Func).Inputs
                            : x86LinuxEntryRegisters(*Img, Func);
    if (TargetFormat == BinaryFormat::COFF && !Inputs.empty()) {
      CurFunc->addFnAttr(WindowsStartupAttribute);
      CurFunc->addFnAttr(llvm::Attribute::NoInline);
    }
    for (const MedVar &V : Inputs)
      CaptureEntryRegister(V, TargetFormat == BinaryFormat::ELF
                                  ? x86LinuxEntryCaptureBytes(V.Size)
                                  : V.Size);
    Captured = !Inputs.empty();
  }
  // A function that no call entered keeps the registers of the code it
  // interrupted; they hold what they held there.
  if (PreserveUnknownSourceValues && !Captured && !MutablePlan) {
    const auto Registers = interruptedRegisters(Func, TargetArch, TargetFormat);
    if (!Registers.empty()) {
      CurFunc->addFnAttr(llvm::Attribute::NoInline);
      // Go also saves interrupted state, but a SysV/Win64 snapshot thunk
      // cannot forward its arguments. Keep the direct register reads.
      if (!Img || !isGoCode(*Img, Func.Entry))
        CurFunc->addFnAttr(X64InterruptedEntryAttribute);
    }
    for (const MedVar &V : Registers)
      CaptureEntryRegister(V, V.Size);
  }

  // Pre-pass: create allocas for ALL phi outputs *and* all op outputs across
  // ALL blocks *before* emitting any ops.  A block that appears earlier in
  // Func.Blocks order (e.g. a loop latch) can use a value defined in a later
  // block (the loop header) — this is valid SSA whenever the defining block
  // dominates the using block.  If that value's alloca hasn't been created yet
  // when the earlier block's ops are emitted, getVar() fails the (Id,SSAVer)
  // lookup and wrongly falls back to reading the overlapping *wide* register (a
  // stale, loop-invariant value), silently dropping loop-carried values.
  //
  // This previously only covered phi outputs (bug #210: `add w0, w10, w0` where
  // w0 is both an argument sub-register and the accumulator).  It must also
  // cover non-phi op outputs: e.g. a `cmovg`-derived running max defined in the
  // loop header (`SUBBYTES EDX.5 RDX.2`) but read in the latch's `add edx, ecx`
  // — when the latch is ordered before the header, EDX.5's alloca is missing
  // and getVar falls back to the wide RDX register, which still holds the
  // loop-entry INT_MIN, folding the max back to its initial value.
  // The first local write can also have version zero. Reserve its slot
  // before a physically earlier block reads it. Leave entry copies to
  // getVar's parameter / incoming-register path to avoid shadowing live-ins.
  //
  // Unwritten output storage is unrecovered machine state. Source views keep
  // a distinct entry seed, so a cross-block read cannot manufacture a zero or
  // poison away real control flow. Native emission retains its existing
  // refinement of unspecified state. Always-written seeds disappear in DCE.
  llvm::SmallVector<llvm::StoreInst *, 32> EntrySeeds;
  auto preCreatePhiAlloca = [&](const MedVar &Out) {
    if (Out.isConst() || Out.Size == 0)
      return;
    auto Key = std::make_pair(Out.Id, Out.SSAVer);
    if (VarAllocs.find(Key) != VarAllocs.end())
      return;
    auto &Entry = CurFunc->getEntryBlock();
    llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
    auto *Ty = sizeToType(Out.Size);
    VarAllocs[Key] = AllocBuilder.CreateAlloca(Ty, nullptr, Out.display());
  };
  auto preCreateOpAlloca = [&](const MedOp &Op, bool EntryBlock) {
    const auto &Out = Op.Output;
    if (Out.isConst() || Out.Size == 0)
      return;
    if (Out.SSAVer == 0) {
      if (EntryBlock || MutablePlan || Out.Kind != MedVar::Reg)
        return;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Out.Id)
        return;
    }
    auto Key = std::make_pair(Out.Id, Out.SSAVer);
    if (VarAllocs.find(Key) != VarAllocs.end())
      return;
    auto &Entry = CurFunc->getEntryBlock();
    llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
    auto *Ty = sizeToType(Out.Size);
    auto *Alloca = AllocBuilder.CreateAlloca(Ty, nullptr, Out.display());
    llvm::Value *Initial =
        PreserveUnknownSourceValues
            ? llvm_source_unknown::createEntrySeed(
                  AllocBuilder, llvm::cast<llvm::IntegerType>(Ty))
            : llvm::ConstantInt::get(Ty, 0);
    EntrySeeds.push_back(AllocBuilder.CreateStore(Initial, Alloca));
    VarAllocs[Key] = Alloca;
  };
  for (auto &Blk : Func.Blocks) {
    for (auto &Phi : Blk.Phis)
      if (!AArch64ReturnProtectionPhis.contains(&Phi))
        preCreatePhiAlloca(Phi.Output);
    for (auto &Op : Blk.Ops)
      if (!AArch64ReturnProtectionOps.contains(&Op))
        preCreateOpAlloca(Op, &Blk == &Func.Blocks.front());
  }
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    preCreatePhiAlloca(Clobber.Value);
  // The register of a record's second field as the function was entered, where
  // no caller reads it, is zero (MedFunc::UnsetRecordFieldsUnread), as what a
  // call leaves there is (defineCallClobbers).
  for (const MedVar &Value :
       unreadUnsetValuesOf(Func, getTargetRegInfo(TargetArch))) {
    preCreatePhiAlloca(Value);
    llvm::AllocaInst *Storage = VarAllocs[{Value.Id, Value.SSAVer}];
    new llvm::StoreInst(
        llvm::Constant::getNullValue(Storage->getAllocatedType()), Storage,
        std::next(Storage->getIterator()));
  }

  // Share the source proof with HighIR. Machine lifting retains each
  // check, and an alignment check still owns its address resolution.
  llvm::SmallPtrSet<const MedOp *, 8> ImpliedChecks;
  if (PreserveUnknownSourceValues && isMIPS64(TargetArch))
    findImpliedMIPSChecks(Func, TargetArch, ImpliedChecks);

  EmittingMutableBody = MutablePlan != nullptr;
  for (auto &Blk : Func.Blocks) {
    auto *BB = BBMap[Blk.Id];
    llvm::IRBuilder<> Builder(BB);
    if (IsDeadBlock(Blk.Id)) {
      // Keep the prepared block identity for module references. No source
      // operation or pointer-role audit is needed on a proved unreachable
      // body; every external/exceptional entry was included in the roots.
      Builder.CreateUnreachable();
      continue;
    }
    auto builderHasTerminator = [&]() {
      llvm::BasicBlock *InsertBB = Builder.GetInsertBlock();
      return InsertBB && !InsertBB->empty() && InsertBB->back().isTerminator();
    };

    // A path that left the image has no block to go to (MedFunc::
    // TruncatedPathAddresses).  Returning or falling through there invents
    // control flow, as it does for an indirect branch without a proved
    // target: the path ends in a trap.
    auto LeavesImage = [&](const MedOp &Branch) {
      return Branch.NumInputs >= 1 && Branch.Inputs[0].isConst() &&
             Func.TruncatedPathAddresses.count(Branch.Inputs[0].ConstVal);
    };
    // The block runs off the mapped code.  A block without an extent of its
    // own ends nowhere.
    const bool RunsOff =
        Blk.EndAddr != 0 && Func.TruncatedPathAddresses.count(Blk.EndAddr);
    // x64 code at \p Site whose path goes on at \p Target in a hybrid
    // image's ARM64EC code, as an x64 thunk does to the function it stands
    // for, reaches a function of the image's other view: LLVMC prints the
    // jump, and what the path returns after it, as after an x86 RET's jump
    // to a computed word, is no value the caller could know.
    auto EmitLeftImage = [&](llvm::IRBuilder<> &At, va_t Site = InvalidVA,
                             va_t Target = InvalidVA) {
      if (Img && Target != InvalidVA &&
          coff_loader::entersARM64EC(*Img, Target)) {
        auto *Word = llvm::Type::getInt64Ty(*Ctx);
        auto *Jump = llvm::InlineAsm::get(
            llvm::FunctionType::get(llvm::Type::getVoidTy(*Ctx), {Word}, false),
            x86ReturnTransferAssembly(x86HybridTransferNote(Site, Target)),
            X86ReturnTransferConstraints, /*hasSideEffects=*/true);
        At.CreateCall(Jump, {llvm::ConstantInt::get(Word, Target)});
        llvm::Type *Result = CurFunc->getReturnType();
        if (auto *Integer = llvm::dyn_cast<llvm::IntegerType>(Result))
          At.CreateRet(llvm_source_unknown::create(At, Integer));
        else if (Result->isVoidTy())
          At.CreateRetVoid();
        else
          At.CreateRet(llvm::Constant::getNullValue(Result));
        return;
      }
      At.CreateIntrinsic(llvm::Type::getVoidTy(*Ctx), llvm::Intrinsic::trap,
                         {});
      At.CreateUnreachable();
    };
    const auto RunsOffSite = [&] {
      return Blk.Ops.empty() ? Blk.StartAddr : Blk.Ops.back().Addr;
    };

    for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
      // Pointer resolution has already diagnosed this doomed module. Do not
      // keep allocating IR or running proofs for its remaining operations.
      if (FatalCodePointerResolution || FatalDataPointerResolution)
        return nullptr;
      auto &Op = Blk.Ops[OI];
      if (Op.Opcode == NdOp::INTRINSIC && !ImpliedChecks.empty() &&
          ImpliedChecks.contains(&Op) &&
          Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSRequireWord))
        continue;
      if (Op.Opcode == NdOp::BRANCH) {
        if (!Blk.Succs.empty()) {
          auto SuccIt = BBMap.find(Blk.Succs[0]);
          if (SuccIt != BBMap.end())
            Builder.CreateBr(SuccIt->second);
        } else if (LeavesImage(Op)) {
          EmitLeftImage(Builder, Op.Addr, Op.Inputs[0].ConstVal);
        }
        break;
      }
      if (Op.Opcode == NdOp::COND_BR) {
        if (Op.NumInputs >= 2) {
          auto *Cond = getVar(Op.Inputs[1], Builder);
          if (Cond->getType() != llvm::Type::getInt1Ty(*Ctx)) {
            auto *Zero = llvm::ConstantInt::get(Cond->getType(), 0);
            Cond = Builder.CreateICmpNE(Cond, Zero, "cond");
          }
          if (SourceMap && Op.Addr != InvalidVA && Op.OriginSeq >= 0)
            SourceMap->Observations.push_back(
                {Func.Entry, {Op.Addr, Op.OriginSeq}, Cond});

          // ARM predication is one decoded instruction represented by a
          // `COND_BR next, !predicate` followed by the same-address effects it
          // skips.  Lower it to a real LLVM micro-CFG.  This is required not
          // only for calls and returns: executing a discarded load or a
          // read-modify-write store on a substitute address can still fault,
          // touch MMIO, fire a watchpoint, or dirty a page.
          if (std::optional<size_t> EffectEnd = predicatedEffectEnd(Blk, OI)) {
            llvm::BasicBlock *SkipBB = nullptr;
            if (Op.Inputs[0].isConst())
              SkipBB = blockAtAddress(Op.Inputs[0].ConstVal);
            if (!SkipBB && Blk.Succs.size() == 1) {
              auto SkipIt = BBMap.find(Blk.Succs.front());
              if (SkipIt != BBMap.end())
                SkipBB = SkipIt->second;
            }

            if (SkipBB) {
              auto *EffectBB = llvm::BasicBlock::Create(
                  *Ctx,
                  "predeffect_" + std::to_string(Blk.Id) + "_" +
                      std::to_string(OI),
                  CurFunc, SkipBB);
              ConceptualExits[Blk.Id].push_back(EffectBB);
              Builder.CreateCondBr(Cond, SkipBB, EffectBB);

              llvm::IRBuilder<> EffectBuilder(EffectBB);
              for (size_t EI = OI + 1; EI < *EffectEnd; ++EI) {
                if (FatalCodePointerResolution || FatalDataPointerResolution)
                  return nullptr;
                const MedOp &Effect = Blk.Ops[EI];
                if (Effect.Opcode == NdOp::INDIR_BR) {
                  if (!emitValueDispatch(Blk, Effect, BBMap, EffectBuilder) &&
                      !emitJumpTableSwitch(Blk, Effect, BBMap, EffectBuilder)) {
                    // A guest virtual address cannot be used as an LLVM
                    // blockaddress.  When recovery did not prove its finite
                    // destination set, fail loudly on the selected path; the
                    // guard-taken continuation remains executable.
                    auto *Failure = llvm_control_flow_failure::create(
                        EffectBuilder,
                        llvm_control_flow_failure::Reason::IndirectTargets,
                        Effect.Addr);
                    if (SourceMap && Effect.Addr != InvalidVA &&
                        Effect.OriginSeq >= 0)
                      SourceMap->Observations.push_back(
                          {Func.Entry,
                           {Effect.Addr, Effect.OriginSeq},
                           Failure});
                    EffectBuilder.CreateUnreachable();
                  }
                  break;
                }
                if (Effect.Opcode == NdOp::RETURN) {
                  emitOp(Effect, EffectBuilder, Blk.Id, static_cast<int>(EI));
                  break;
                }
                // The selected half of a predicated branch out of the image.
                if (Effect.Opcode == NdOp::BRANCH && LeavesImage(Effect)) {
                  EmitLeftImage(EffectBuilder, Effect.Addr,
                                Effect.Inputs[0].ConstVal);
                  break;
                }
                emitOp(Effect, EffectBuilder, Blk.Id, static_cast<int>(EI));
                if (!EffectBB->empty() && EffectBB->back().isTerminator())
                  break;
              }
              if (FatalCodePointerResolution || FatalDataPointerResolution)
                return nullptr;
              if (EffectBB->empty() || !EffectBB->back().isTerminator())
                EffectBuilder.CreateBr(SkipBB);
              break;
            }
          }

          llvm::BasicBlock *TakenBB = nullptr;
          llvm::BasicBlock *FallthroughBB = nullptr;
          if (Blk.Succs.size() >= 2) {
            // Use the COND_BR target address to determine which
            // successor is "taken" (cond=true). The ARM32 lifter
            // emits COND_BR with the fallthrough address and an
            // inverted condition, so the target may correspond to
            // Succs[0] rather than Succs[1].
            uint64_t CbrTarget =
                Op.Inputs[0].isConst() ? Op.Inputs[0].ConstVal : 0;
            int TakenId = Blk.Succs[1], FallId = Blk.Succs[0];
            if (CbrTarget != 0) {
              auto AddressIt = BlockToAddress.find(Blk.Succs[0]);
              if (AddressIt != BlockToAddress.end() &&
                  AddressIt->second == CbrTarget) {
                TakenId = Blk.Succs[0];
                FallId = Blk.Succs[1];
              }
            }
            auto ItFall = BBMap.find(FallId);
            auto ItTaken = BBMap.find(TakenId);
            if (ItFall != BBMap.end())
              FallthroughBB = ItFall->second;
            if (ItTaken != BBMap.end())
              TakenBB = ItTaken->second;
          } else if (Blk.Succs.empty() && LeavesImage(Op) && RunsOff) {
            // Neither edge stays in the image.
            EmitLeftImage(Builder);
          } else if (Blk.Succs.size() == 1) {
            auto It0 = BBMap.find(Blk.Succs[0]);
            llvm::BasicBlock *ContBB =
                (It0 != BBMap.end()) ? It0->second : nullptr;
            // Conditional return idiom (`bxCC lr` / predicated `pop {pc}` used
            // as a loop exit): the block ends in COND_BR(target, cond) followed
            // by a RETURN, but the CFG gives it a single successor (the COND_BR
            // target) because the return edge has no block.  Synthesize a
            // return block for the not-taken (cond-false) edge so the
            // predicated return survives — otherwise both CondBr edges aimed at
            // the lone successor and the RETURN was dropped, turning the loop
            // exit into an infinite loop (#385 swfall).
            int RetOpIdx = -1;
            for (size_t RI = OI + 1; RI < Blk.Ops.size(); ++RI)
              if (Blk.Ops[RI].Opcode == NdOp::RETURN) {
                RetOpIdx = static_cast<int>(RI);
                break;
              }
            if (ContBB && RetOpIdx >= 0) {
              auto *RetBB = llvm::BasicBlock::Create(*Ctx, "condret", CurFunc);
              Builder.CreateCondBr(Cond, ContBB, RetBB);
              llvm::IRBuilder<> RetBuilder(RetBB);
              emitOp(Blk.Ops[RetOpIdx], RetBuilder, Blk.Id, RetOpIdx);
            } else if (ContBB) {
              TakenBB = FallthroughBB = ContBB;
              // The lone successor is the edge that stayed in the image.
              const bool TakenLeaves = LeavesImage(Op);
              if (TakenLeaves != RunsOff) {
                auto *LeftBB = llvm::BasicBlock::Create(
                    *Ctx, "left.image." + std::to_string(Blk.Id), CurFunc);
                llvm::IRBuilder<> LeftBuilder(LeftBB);
                EmitLeftImage(LeftBuilder, Op.Addr,
                              TakenLeaves ? Op.Inputs[0].ConstVal
                                          : Blk.EndAddr);
                (TakenLeaves ? TakenBB : FallthroughBB) = LeftBB;
              }
            }
          }
          if (TakenBB && FallthroughBB) {
            llvm::BasicBlock *ProvenSuccessor = nullptr;
            if (OI + 1 == Blk.Ops.size() && Blk.Succs.size() == 2 &&
                !Func.SkippedSSA && !RegistrationSEH &&
                FeasibleEdgeState == FeasibleEdgeCacheState::Ready) {
              // Use the same completed edge proof as PHIs and dead bodies.
              // A finite PHI/SELECT state set can prove one edge impossible
              // even when the older single-constant query cannot fold it.
              const bool First = FeasibleEdges.count({Blk.Id, Blk.Succs[0]});
              const bool Second = FeasibleEdges.count({Blk.Id, Blk.Succs[1]});
              if (First != Second)
                ProvenSuccessor = BBMap.at(Blk.Succs[First ? 0 : 1]);
            }
            // Native registration SEH replays every source block edge. Keep
            // even a known scalar branch until that graph has been checked;
            // removing it here would need a separate control-flow receipt.
            if (ProvenSuccessor)
              Builder.CreateBr(ProvenSuccessor);
            else if (auto Known = traceControlConst(Op.Inputs[1]);
                     Known && !Func.SkippedSSA && !RegistrationSEH)
              Builder.CreateBr(*Known ? TakenBB : FallthroughBB);
            else
              Builder.CreateCondBr(Cond, TakenBB, FallthroughBB);
          }
        }
        break;
      }
      if (Op.Opcode == NdOp::INDIR_BR) {
        if (!emitValueDispatch(Blk, Op, BBMap, Builder) &&
            !emitJumpTableSwitch(Blk, Op, BBMap, Builder) &&
            !emitAnalysisDispatch(Blk, Op, BBMap, Builder)) {
          if (PreserveUnknownSourceValues && TargetArch == Arch::X64 && Img) {
            if (auto Jump = x64LinuxBootJump(*Img, Func, Blk, Op)) {
              auto *Word = Builder.getInt64Ty();
              auto *Type = llvm::FunctionType::get(Builder.getVoidTy(),
                                                   {Word, Word}, false);
              auto *Asm = llvm::InlineAsm::get(Type, X64LinuxBootAsm,
                                               X64LinuxBootConstraints,
                                               /*hasSideEffects=*/true);
              auto *Transfer =
                  Builder.CreateCall(Asm, {Builder.getInt64(Jump->Target),
                                           Builder.getInt64(Jump->BootParams)});
              Transfer->setDoesNotReturn();
              if (SourceMap && Op.OriginSeq >= 0)
                SourceMap->Observations.push_back(
                    {Func.Entry, {Op.Addr, Op.OriginSeq}, Transfer});
              Builder.CreateUnreachable();
              break;
            }
          }
          // Every INDIR_BR that survives tail-call conversion must have a
          // proved finite destination set.  This includes the selected half of
          // a predicated PC write: it may legitimately have zero recovered
          // successors.  Falling through or returning in either case invents
          // control flow, so fail loudly whenever switch reconstruction fails.
          auto *Failure = llvm_control_flow_failure::create(
              Builder, llvm_control_flow_failure::Reason::IndirectTargets,
              Op.Addr);
          if (SourceMap && Op.Addr != InvalidVA && Op.OriginSeq >= 0)
            SourceMap->Observations.push_back(
                {Func.Entry, {Op.Addr, Op.OriginSeq}, Failure});
          Builder.CreateUnreachable();
        }
        break;
      }
      if (Op.Opcode == NdOp::RETURN) {
        emitOp(Op, Builder, Blk.Id, static_cast<int>(OI));
        break;
      }
      if (Op.Opcode == NdOp::INTRINSIC && TargetArch == Arch::X86 &&
          TargetFormat == BinaryFormat::COFF && Func.RegistrationStates &&
          !AnalysisRecoveryForSource &&
          emitX86RegistrationDivision(Blk, OI, Builder))
        continue;
      if (Op.Opcode == NdOp::LOAD && TargetArch == Arch::X86 &&
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
          TargetFormat == BinaryFormat::ELF && !Func.SkippedSSA &&
          isSegmentPair(llvm::ArrayRef(Blk.Ops).drop_front(OI))) {
        const I386SegmentPair Pair{Op.MemoryAddressSpace};
        auto *I32 = Builder.getInt32Ty();
        auto *I64 = Builder.getInt64Ty();
        auto *Type = llvm::FunctionType::get(I64, {I32, I32, I32, I64}, false);
        auto *Asm =
            llvm::InlineAsm::get(Type, Pair.assembly(), Pair.Constraints,
                                 /*hasSideEffects=*/true);
        auto Read = [&](const MedVar &V) -> llvm::Value * {
          if (V.isConst())
            return llvm::ConstantInt::get(sizeToType(V.Size), V.ConstVal);
          return getVar(V, Builder);
        };
        // Like the separate LOAD/STORE paths, this addresses the segment,
        // not the image. A scale or displacement can itself match a VA.
        rejectEscapingAddressFragment(Op.Inputs[0], "a segmented pair address");
        auto *Address = Builder.CreateZExtOrTrunc(
            getRawSegmentOffset(Op.Inputs[0], Builder), I32);
        auto *Expected = Read(Blk.Ops[OI + 1].Inputs[1]);
        auto *Desired = Read(Blk.Ops[OI + 2].Inputs[1]);
        auto *Low = Builder.CreateTrunc(Desired, I32);
        auto *High = Builder.CreateTrunc(Builder.CreateLShr(Desired, 32), I32);
        auto *Old = Builder.CreateCall(Asm, {Address, Low, High, Expected},
                                       "segment_old");
        setVar(Op.Output, Old, Builder);
        if (SourceMap)
          for (const auto *Effect : {&Op, &Blk.Ops[OI + 3]})
            if (Effect->OriginSeq >= 0)
              SourceMap->Observations.push_back(
                  {Func.Entry, {Effect->Addr, Effect->OriginSeq}, Old});
        // Keep the original comparison (ZF) and all scalar users. Only the
        // two memory effects have moved into the native operation.
        for (size_t J = OI + 1; J <= OI + 2; ++J)
          emitOp(Blk.Ops[J], Builder, Blk.Id, static_cast<int>(J));
        OI += 3;
        continue;
      }
      emitOp(Op, Builder, Blk.Id, static_cast<int>(OI));
      // Architecture side-effect emitters may terminate the block themselves
      // (for example AArch64 BRK/HLT), or split it and move the builder to a
      // continuation (for example an x86 divide precondition). Follow the
      // builder so a terminated predecessor does not hide a live continuation.
      if (builderHasTerminator())
        break;
    }
    if (FatalCodePointerResolution || FatalDataPointerResolution)
      return nullptr;

    if (!builderHasTerminator()) {
      auto EmitDefaultRet = [&]() {
        if (CurFunc->getReturnType()->isVoidTy())
          Builder.CreateRetVoid();
        else
          Builder.CreateRet(
              llvm::ConstantInt::get(CurFunc->getReturnType(), 0));
      };

      if (Blk.Succs.size() == 1) {
        auto SuccIt = BBMap.find(Blk.Succs[0]);
        if (SuccIt != BBMap.end())
          Builder.CreateBr(SuccIt->second);
        else
          EmitDefaultRet();
      } else if (Blk.Succs.empty()) {
        // A debugger trap CFGBuilder ends a path with goes on, if a debugger
        // resumes it, in code that is not the function's: the path traps
        // there, as one that leaves the image does, rather than return.
        // An x86 RET's jump to a computed word (X86ReturnSlot.h) may reach
        // the caller again: the path returns after it, so LLVM keeps the
        // caller's continuation, and LLVMC prints nothing after the jump.
        const auto EndsWith = [&](Intrinsic Id) {
          if (Blk.Ops.empty())
            return false;
          const MedOp &Last = Blk.Ops.back();
          return Last.Opcode == NdOp::INTRINSIC && Last.NumInputs >= 1 &&
                 Last.Inputs[0].isConst() &&
                 Last.Inputs[0].ConstVal == static_cast<uint64_t>(Id);
        };
        if (Func.DoesNotReturn)
          Builder.CreateUnreachable();
        else if (EndsWith(Intrinsic::X86ReturnTransfer)) {
          // What reaches a caller after the jump, if anything does, is no
          // value it could know: an unrecovered one, which its code cannot
          // fold.
          if (auto *Integer =
                  llvm::dyn_cast<llvm::IntegerType>(CurFunc->getReturnType()))
            Builder.CreateRet(llvm_source_unknown::create(Builder, Integer));
          else
            EmitDefaultRet();
        } else if (RunsOff)
          EmitLeftImage(Builder, RunsOffSite(), Blk.EndAddr);
        else if ((EndsWith(Intrinsic::Int3) || EndsWith(Intrinsic::Int1)) &&
                 !Blk.Ops.back().DoesNotReturn &&
                 Blk.Ops.back().NumInputs == 1 && Blk.EndAddr != InvalidVA &&
                 Blk.EndAddr > Blk.Ops.back().Addr) {
          // The CFG stopped at the function boundary. Keep the actual
          // continuation: a long or prefixed INT 3 takes more than one byte.
          llvm_control_flow_failure::create(
              Builder, llvm_control_flow_failure::Reason::ResumeOutside,
              Blk.Ops.back().Addr, Blk.EndAddr);
          Builder.CreateUnreachable();
        } else if (!Blk.Ops.empty() && Blk.Ops.back().Opcode == NdOp::INTRINSIC)
          EmitLeftImage(Builder);
        else
          EmitDefaultRet();
      } else {
        auto SuccIt = BBMap.find(Blk.Succs[0]);
        if (SuccIt != BBMap.end())
          Builder.CreateBr(SuccIt->second);
        else
          EmitDefaultRet();
      }
    }

    // A side-effect emitter may have introduced a micro-CFG and left the
    // builder in its final continuation. That continuation, rather than the
    // original Med block skeleton, owns the outgoing CFG edge and phi copies.
    if (llvm::BasicBlock *ExitBB = Builder.GetInsertBlock(); ExitBB != BB)
      ConceptualExits[Blk.Id].push_back(ExitBB);
  }
  EmittingMutableBody = false;
  MutableValueBlock = nullptr;
  MutableBlockValues.clear();

  // Emit the deferred per-predecessor index stores for shared -O0 computed-goto
  // dispatches recovered as switches (synthesizeSharedDispatchIndex): each
  // predecessor stores its own index into the common slot before its
  // terminator. All op-output allocas exist and each predecessor's body is
  // fully emitted, so getVar reads each index correctly (its def dominates the
  // predecessor's terminator) and the store reaches the dispatch's slot load on
  // that edge. Done before the phi/critical-edge pass: the store stays in the
  // predecessor block regardless of any later edge split, so the dispatch load
  // still observes it on the taken edge.
  for (auto &PD : PendingDispatchStores) {
    for (auto &PredIdx : PD.Preds) {
      auto PIt = BBMap.find(PredIdx.first);
      if (PIt == BBMap.end())
        continue;
      auto *Term = PIt->second->getTerminator();
      if (!Term)
        continue;
      llvm::IRBuilder<> SB(Term);
      llvm::Value *V = getVar(PredIdx.second, SB);
      if (FatalCodePointerResolution || FatalDataPointerResolution)
        return nullptr;
      if (!V || !V->getType()->isIntegerTy())
        continue;
      unsigned Have = V->getType()->getIntegerBitWidth();
      unsigned Want = PD.Ty->getIntegerBitWidth();
      if (Have > Want)
        V = SB.CreateTrunc(V, PD.Ty);
      else if (Have < Want)
        V = SB.CreateZExt(V, PD.Ty);
      SB.CreateStore(V, PD.Slot);
    }
  }

  // Phi emission with critical-edge splitting.  When a predecessor has
  // multiple successors (conditional branch), phi copies for one edge
  // must not clobber values needed by another edge.  We split such
  // edges by inserting an intermediate block that holds the copies.
  std::map<llvm::BasicBlock *, std::pair<int, int>> PHICopyEdges;
  {
    // True when the predecessor block writes a register that overlaps `Narrow`
    // at the same offset but is wider — i.e. the narrow phi must re-resolve
    // through the wider register on this edge rather than self-reference.
    auto widerRegWrittenInBlock = [&](int PredId,
                                      const MedVar &Narrow) -> bool {
      if (!CurMedFunc || Narrow.Kind != MedVar::Reg || Narrow.Size == 0)
        return false;
      for (auto &Blk : CurMedFunc->Blocks) {
        if (Blk.Id != PredId)
          continue;
        for (auto &Op : Blk.Ops)
          if (Op.Output.Kind == MedVar::Reg &&
              Op.Output.RegOff == Narrow.RegOff && Op.Output.Size > Narrow.Size)
            return true;
        return false;
      }
      return false;
    };

    // Group: (PredId, TargetBlockId) → list of (PhiOutput, PhiArg)
    using EdgeKey = std::pair<int, int>;
    struct EdgeCopy {
      const MedVar &Dst, &Src;
      llvm::AllocaInst *Original;
      llvm::AllocaInst *ReturnSlot;
      llvm::Constant *Address;
      llvm::Value *Pending = nullptr;
    };
    std::map<EdgeKey, std::vector<EdgeCopy>> EdgePhis;
    // A guarded block that falls through into the block its scope resumes at
    // (MinGW's startup code) reaches that block both ways; its ordinary edge
    // keeps the copies.
    auto IsOnlyExceptionalEdge = [&](int PredId, int TargetId) {
      for (const MedBlock &Pred : Func.Blocks) {
        if (Pred.Id != PredId)
          continue;
        return !llvm::is_contained(Pred.Succs, TargetId) &&
               std::any_of(Pred.ExceptionalSuccs.begin(),
                           Pred.ExceptionalSuccs.end(),
                           [&](const ExceptionalEdge &Edge) {
                             return Edge.BlockId == TargetId;
                           });
      }
      return false;
    };
    for (auto &Blk : Func.Blocks) {
      for (auto &Phi : Blk.Phis) {
        if (AArch64ReturnProtectionPhis.contains(&Phi))
          continue;
        const auto Returned = planReturnedDataPhi(Blk, Phi);
        for (auto &[PredId, Var] : Phi.Args) {
          // A throwing call never reaches its ordinary block terminator.
          // These copies are emitted immediately before the call when it is
          // converted to an invoke by emitNativeItaniumEH().
          if (IsOnlyExceptionalEdge(PredId, Blk.Id))
            continue;
          const auto Static = Returned.Addresses.find(PredId);
          EdgePhis[{PredId, Blk.Id}].push_back(
              {Phi.Output, Var, Returned.Original, Returned.Slot,
               Static == Returned.Addresses.end() ? nullptr : Static->second});
        }
      }
    }

    for (auto &[Edge, Copies] : EdgePhis) {
      auto [PredId, TargetId] = Edge;
      auto TargetIt = BBMap.find(TargetId);
      auto ExitsIt = ConceptualExits.find(PredId);
      if (ExitsIt == ConceptualExits.end() || TargetIt == BBMap.end())
        continue;
      auto *TargetBB = TargetIt->second;
      for (llvm::BasicBlock *PredBB : ExitsIt->second) {
        auto *Term = PredBB->getTerminator();
        if (!Term)
          continue;

        if (!llvm::isa<llvm::UncondBrInst, llvm::CondBrInst>(Term) &&
            !llvm::isa<llvm::SwitchInst>(Term) &&
            !llvm::isa<llvm::IndirectBrInst>(Term))
          continue;

        bool ReachesTarget = false;
        for (unsigned I = 0; I < Term->getNumSuccessors(); ++I)
          ReachesTarget |= Term->getSuccessor(I) == TargetBB;
        if (!ReachesTarget)
          continue;

        const bool NeedSplit = Term->getNumSuccessors() > 1;
        llvm::BasicBlock *InsertBB = PredBB;
        if (NeedSplit) {
          auto *SplitBB = llvm::BasicBlock::Create(PredBB->getContext(),
                                                   PredBB->getName() + ".phi." +
                                                       TargetBB->getName(),
                                                   CurFunc, TargetBB);

          for (unsigned I = 0; I < Term->getNumSuccessors(); ++I)
            if (Term->getSuccessor(I) == TargetBB)
              Term->setSuccessor(I, SplitBB);

          llvm::UncondBrInst::Create(TargetBB, SplitBB);
          PHICopyEdges.emplace(SplitBB, Edge);
          InsertBB = SplitBB;
        }

        auto *InsTerm = InsertBB->getTerminator();
        if (!InsTerm)
          continue;
        llvm::IRBuilder<> InsBuilder(InsTerm);

        for (auto &Copy : Copies) {
          const auto &Dst = Copy.Dst;
          const auto &Src = Copy.Src;
          llvm::Value *Val = nullptr;
          if (!Src.isConst()) {
            auto SrcKey = std::make_pair(Src.Id, Src.SSAVer);
            auto DstKey = std::make_pair(Dst.Id, Dst.SSAVer);
            llvm::AllocaInst *HiddenAlloca = nullptr;
            // A self-edge X=X normally means X is loop-invariant on this edge,
            // so the copy is a no-op self-reference.  Only when a *wider*
            // overlapping register is written in this predecessor block must
            // the narrow view re-resolve through it (hide the alloca so getVar
            // reaches the wide register).  Hiding unconditionally would, for a
            // register that is genuinely loop-invariant in an inner loop, force
            // getVar's wide fallback to pull a different (outer-loop) wide
            // version and corrupt the value.
            if (SrcKey == DstKey && Src.Kind == MedVar::Reg &&
                widerRegWrittenInBlock(PredId, Src)) {
              auto It = VarAllocs.find(SrcKey);
              if (It != VarAllocs.end()) {
                HiddenAlloca = It->second;
                VarAllocs.erase(It);
              }
            }
            Val = getPhiIncomingValue(Src, Dst.Size, InsBuilder);
            if (HiddenAlloca)
              VarAllocs[SrcKey] = HiddenAlloca;
          } else
            Val = getPhiIncomingValue(Src, Dst.Size, InsBuilder);
          if (FatalCodePointerResolution || FatalDataPointerResolution)
            return nullptr;
          Copy.Pending = Val;
        }

        for (const auto &Copy : Copies) {
          setVar(Copy.Dst, Copy.Pending, InsBuilder);
          if (!Copy.ReturnSlot)
            continue;
          // setVar has already converted the runtime value to the exact
          // destination width. Only the static edge needs different bits.
          llvm::Value *Value = Copy.Address;
          if (!Value)
            Value = InsBuilder.CreateLoad(Copy.Original->getAllocatedType(),
                                          Copy.Original);
          InsBuilder.CreateStore(Value, Copy.ReturnSlot);
        }
      }
    }
  }

  // Registration-chain and table-driven WinEH have separate source contracts.
  // Install their runtime edges before promoting the callback SSA slots.
  std::function<llvm::Error()> FinalRegistrationFrameProof;
  const bool NativeRegistration =
      emitNativeX86RegistrationSEH(Func, *LLVMFunc, BBMap, PHICopyEdges) ||
      emitNativeX86RegistrationCxx(Func, *LLVMFunc, BBMap, PHICopyEdges,
                                   FinalRegistrationFrameProof);
  if (!NativeRegistration &&
      !emitSourceX86RegistrationSEH(Func, *LLVMFunc, BBMap, PHICopyEdges) &&
      !emitNativeSEH(Func, *LLVMFunc, BBMap) &&
      !emitSourceMsvcCxx(Func, *LLVMFunc, BBMap) &&
      !emitSourceGo(Func, *LLVMFunc, BBMap) &&
      !emitNativeCxxEH(Func, *LLVMFunc, BBMap) &&
      !emitNativeItaniumEH(Func, *LLVMFunc, BBMap) && Func.ExceptionMetadata &&
      Func.ExceptionMetadata->Itanium &&
      llvm::any_of(
          Func.ExceptionMetadata->Itanium->CallSites,
          [](const ItaniumCallSite &Site) { return Site.LandingPadVA != 0; }))
    // Its landing pads have no IR form: the body keeps no handler.
    LLVMFunc->addFnAttr(language_eh_md::ItaniumUnloweredAttribute);

  if (AnalysisRecoveryForSource && TargetArch == Arch::X86 &&
      TargetFormat == BinaryFormat::COFF)
    x86_registration::discardSourceFilterResults(*LLVMFunc);

  for (auto &BB : *CurFunc) {
    if (BB.empty() || !BB.back().isTerminator()) {
      llvm::IRBuilder<> FixBuilder(&BB);
      if (CurFunc->getReturnType()->isVoidTy())
        FixBuilder.CreateRetVoid();
      else
        FixBuilder.CreateRet(
            llvm::ConstantInt::get(CurFunc->getReturnType(), 0));
    }
  }

  settleDeferredCodeCopies(EntrySeeds);

  // Exception edges are now complete. Remove only entry seeds that no read
  // can observe, before LLVM's SSA promotion sees two definitions per slot.
  discardOverwrittenMedLLVMSeeds(EntrySeeds);

  // Analysis IR retains the original value graph. Native registration bodies
  // use optnone and must not materialize unused, unavailable PHI inputs as
  // physical frame reads that a subsequent reconstruction cannot prove.
  if (NativeRegistration) {
    llvm::SmallVector<llvm::AllocaInst *, 32> PrivateSlots;
    for (const auto &[Key, Slot] : VarAllocs)
      PrivateSlots.push_back(Slot);
    discardDeadMedLLVMSlots(PrivateSlots);
  }
  if (FinalRegistrationFrameProof)
    FinalRegistrationFrameProofs.push_back(
        std::move(FinalRegistrationFrameProof));
  if (TargetArch == Arch::X86 || TargetArch == Arch::X64)
    applyX86SystemNativeTargetFeatures(*LLVMFunc);
  return LLVMFunc;
}

} // namespace neverd
