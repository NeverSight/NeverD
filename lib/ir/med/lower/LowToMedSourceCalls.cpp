#include "../../../loader/Swift/SwiftBooleanProjection.h"
#include "../../../loader/Swift/SwiftBooleanSourceBinding.h"
#include "../../../loader/Swift/SwiftErrorRuntime.h"
#include "../../../loader/Swift/SwiftErrorSourceProjection.h"
#include "../../../loader/Swift/SwiftMangledValueConstructorABI.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/SourceCallOccurrence.h"
#include "neverd/ir/med/AArch64/AArch64LinuxCallbacks.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/MachO/CFunctionParameterCalls.h"
#include "neverd/loader/MachO/ImmutableNativeCalls.h"
#include "neverd/loader/ObjC/ObjCBlockCallHints.h"
#include "neverd/loader/ObjC/ObjCCallHints.h"
#include "neverd/loader/Swift/SwiftConsumedInputEffects.h"
#include "neverd/loader/Swift/SwiftOpaqueValueEffects.h"
#include "neverd/loader/Swift/SwiftValueWitnessCalls.h"
#include "neverd/loader/Swift/SwiftVirtualCalls.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/Support/MD5.h"
#include "llvm/Transforms/Utils/KCFIHash.h"

#include <algorithm>
#include <optional>
#include <set>

namespace neverd {

namespace {
// check_class_changing compares prev_class in x2 against p->sched_class,
// then tests the switching_to field before calling it. The field offsets
// vary by build and the guarded call may be in a separate cold block.
bool classSwitchGuard(const LowFunc &Low, const BinaryImage &Image, va_t Site,
                      const LowBlock *Block) {
  const auto *Call = Image.readVA(Site, 4);
  if (!Call || (readLE<uint32_t>(Call) & 0xfffffc1f) != 0xd63f0000 ||
      Image.hasBytePatchIn(Site, 4))
    return false;
  const unsigned Reg = (readLE<uint32_t>(Call) >> 5) & 31; // BLR Xn
  if (Reg < 3 || Reg == 31)
    return false;
  // Walk the unique incoming path back from BLR. A second definition of
  // the tested register, or a second predecessor, invalidates the binding.
  llvm::DenseMap<int, const LowBlock *> Blocks;
  Blocks.reserve(Low.Blocks.size());
  for (const auto &B : Low.Blocks)
    Blocks.try_emplace(B.Id, &B);
  for (size_t N = 0; N < Low.Blocks.size(); ++N) {
    for (const auto &Op : Block->Ops) {
      if (Op.Opcode == NdOp::INDIR_CALL && Op.Addr == Site)
        break;
      if (Op.Opcode == NdOp::CALL ||
          (Op.Output.isReg() && Op.Output.Offset == a64reg::X0 + 8 * Reg))
        return false;
    }
    if (Block->Preds.size() != 1 || !Block->ExceptionalPreds.empty())
      return false;
    const va_t Next = Block->StartAddr;
    Block = Blocks.lookup(Block->Preds.front());
    if (!Block || Block->Ops.empty())
      return false;
    if (Block->Ops.back().Opcode != NdOp::COND_BR)
      continue;
    const auto PC = Block->Ops.back().Addr;
    const auto *Code = PC >= 12 ? Image.readVA(PC - 12, 16) : nullptr;
    if (!Code)
      continue;
    const auto Compare = readLE<uint32_t>(Code);
    const auto Test = readLE<uint32_t>(Code + 12);
    if ((Compare == (0xeb00005f | (Reg << 16)) ||
         Compare == (0xeb02001f | (Reg << 5))) && // CMP X2,Xn or CMP Xn,X2
        (readLE<uint32_t>(Code + 4) & 0xff00001f) == 0x54000000 && // B.EQ
        (readLE<uint32_t>(Code + 8) & 0xffc003ff) ==
            (0xf9400000 | (Reg << 5) | Reg) &&       // LDR Xn,[Xn,#offset]
        (Test & 0xfe00001f) == (0xb4000000 | Reg)) { // CBZ/CBNZ Xn
      const va_t NonNull =
          Test & (1u << 24)
              ? PC + *branch::a64ConditionalBranchDisplacement(Test)
              : PC + 4;
      return Next == NonNull;
    }
  }
  return false;
}

// Use the same declaration for cross-DSO CFI and for either form of KCFI.
// Compute the compiler's type IDs once, never per call or per instruction.
struct LinuxCallbackType {
  uint64_t Slow;
  uint32_t Ordinary;
  uint32_t Normalized;
  unsigned Inputs;
  unsigned ESRBytes;

  LinuxCallbackType(llvm::StringRef Name, llvm::StringRef Canonical, unsigned N,
                    unsigned ESR = 0)
      : Slow(llvm::MD5Hash(Name)),
        Ordinary(llvm::getKCFITypeID(Name, llvm::KCFIHashAlgorithm::xxHash64)),
        Normalized(
            llvm::getKCFITypeID(Canonical, llvm::KCFIHashAlgorithm::xxHash64)),
        Inputs(N), ESRBytes(ESR) {}
};

llvm::ArrayRef<LinuxCallbackType>
linuxCallbackTypes(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  switch (ABI) {
  case Kind::PSCICpuSuspendEnter: {
    static const LinuxCallbackType T("_ZTSFijmE",
                                     "_ZTSFu3i32u3u32u3u64E.normalized", 2);
    return T;
  }
  case Kind::PCIFixupDevice: {
    static const LinuxCallbackType T("_ZTSFvP7pci_devE",
                                     "_ZTSFvP7pci_devE.normalized", 1);
    return T;
  }
  case Kind::ArmPMUFreeIRQ: {
    static const LinuxCallbackType T("_ZTSFvjiPvE",
                                     "_ZTSFvu3u32u3i32PvE.normalized", 3);
    return T;
  }
  case Kind::CPUIdleReflect: {
    static const LinuxCallbackType T("_ZTSFvP14cpuidle_deviceiE",
                                     "_ZTSFvP14cpuidle_deviceu3i32E.normalized",
                                     2);
    return T;
  }
  case Kind::EFIReboot: {
    static const LinuxCallbackType T(
        "_ZTSFvimmPtE", "_ZTSFvu3i32u3u64S0_Pu3u16E.normalized", 4);
    return T;
  }
  case Kind::IRQChipWord: {
    static const LinuxCallbackType T(
        "_ZTSFiP8irq_datajE", "_ZTSFu3i32P8irq_datau3u32E.normalized", 2);
    return T;
  }
  case Kind::IRQChipGetState:
  case Kind::IRQGetState: {
    static const LinuxCallbackType T(
        "_ZTSFiP8irq_data17irqchip_irq_statePbE",
        "_ZTSFu3i32P8irq_data17irqchip_irq_statePu2u8E.normalized", 3);
    return T;
  }
  case Kind::IRQChipSetState:
  case Kind::IRQSetState: {
    static const LinuxCallbackType T(
        "_ZTSFiP8irq_data17irqchip_irq_statebE",
        "_ZTSFu3i32P8irq_data17irqchip_irq_stateu2u8E.normalized", 3);
    return T;
  }
  case Kind::BreakHookDispatch: {
    static const LinuxCallbackType Types[] = {
        {"_ZTSFiP7pt_regsjE", "_ZTSFu3i32P7pt_regsu3u32E.normalized", 2, 4},
        {"_ZTSFiP7pt_regsmE", "_ZTSFu3i32P7pt_regsu3u64E.normalized", 2, 8}};
    return Types;
  }
  case Kind::SysInstrDispatch: {
    static const LinuxCallbackType Types[] = {
        {"_ZTSFvjP7pt_regsE", "_ZTSFvu3u32P7pt_regsE.normalized", 2, 4},
        {"_ZTSFvmP7pt_regsE", "_ZTSFvu3u64P7pt_regsE.normalized", 2, 8}};
    return Types;
  }
  default:
    return {};
  }
}

// Clang checks the type word immediately before the callee. Verify both
// registers, the conditional edge and the BRK operands; the check and
// the exceptional path stay in the lifted program.
bool linuxKCFICall(const LowFunc &Low, const BinaryImage &Image, va_t Site,
                   const LowBlock &Call, const LinuxCallbackType &Type) {
  if (Site < 24 || Image.hasBytePatchIn(Site - 24, 28))
    return false;
  const auto Find = [&](int Id) -> const LowBlock * {
    if (static_cast<size_t>(Id) < Low.Blocks.size() && Low.Blocks[Id].Id == Id)
      return &Low.Blocks[Id];
    const auto It = llvm::find_if(
        Low.Blocks, [&](const LowBlock &B) { return B.Id == Id; });
    return It == Low.Blocks.end() ? nullptr : &*It;
  };
  const auto *Pred = aarch64LinuxCFISetup(Call, Site, Find, isLinuxCFIBreak);
  if (!Pred || Pred->StartAddr > Site - 24)
    return false;
  const auto *Code = Image.readVA(Site - 24, 28);
  if (!Code)
    return false;
  const uint32_t Branch = readLE<uint32_t>(Code + 24);
  const unsigned Target = (Branch >> 5) & 31;
  if ((Branch & 0xfffffc1f) != 0xd63f0000 || Target < Type.Inputs ||
      Target == 16 || Target == 17 || Target == 31)
    return false;
  const unsigned Break = 0x8000 | (17 << 5) | Target;
  if (readLE<uint32_t>(Code) !=
          (0xb85fc010 | (Target << 5)) ||          // LDUR W16,[Xn,#-4]
      readLE<uint32_t>(Code + 12) != 0x6b11021f || // CMP W16,W17
      readLE<uint32_t>(Code + 16) != 0x54000040 || // B.EQ to BLR
      readLE<uint32_t>(Code + 20) != (0xd4200000 | (Break << 5)))
    return false;
  const auto Matches = [&](uint32_t ID) {
    return readLE<uint32_t>(Code + 4) == (0x72800011 | ((ID & 0xffff) << 5)) &&
           readLE<uint32_t>(Code + 8) == (0x72a00011 | ((ID >> 16) << 5));
  };
  return Matches(Type.Ordinary) || Matches(Type.Normalized);
}

/// Kernel routines with one declared, guarded indirect call. Keep the
/// machine target; only the register contract comes from the declaration.
std::optional<std::pair<va_t, SourceCallTypeHint>>
linuxKernelCallback(const LowFunc &Low, const BinaryImage &Image,
                    AArch64LinuxRoutineABI Dispatch) {
  const auto &ABIs = Image.AArch64LinuxKernel->RoutineABIs;
  if (Image.functionHasBytePatch(Low.Entry) || !Low.hasCompleteLiftCoverage() ||
      !Low.UnsafeIndirectBranchAddresses.empty())
    return std::nullopt;

  std::optional<SourceCallOccurrenceKey> Indirect, CFI;
  const LowBlock *IndirectBlock = nullptr, *CFIBlock = nullptr;
  for (const auto &Block : Low.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      const auto Site = sourceCallOccurrenceKey(Op, Arch::AArch64);
      if (!Site)
        return std::nullopt;
      if (Op.Opcode == NdOp::INDIR_CALL) {
        if (Indirect || Site->StaticTarget)
          return std::nullopt;
        Indirect = Site;
        IndirectBlock = &Block;
        continue;
      }
      if (!Site->StaticTarget)
        return std::nullopt;
      const auto ABI = ABIs.find(*Site->StaticTarget);
      if (ABI == ABIs.end() ||
          (ABI->second != AArch64LinuxRoutineABI::CFISlowPath &&
           ABI->second != AArch64LinuxRoutineABI::CFISlowPathDiagnostic))
        continue;
      if (CFI)
        return std::nullopt;
      CFI = Site;
      CFIBlock = &Block;
    }
  if (!Indirect)
    return std::nullopt;
  SourceCallTypeHint Hint;
  if (Dispatch == AArch64LinuxRoutineABI::CheckClassChanging) {
    if (!classSwitchGuard(Low, Image, Indirect->Instruction, IndirectBlock))
      return std::nullopt;
    Hint.Signature.ReturnType = NdType::makeVoid();
    Hint.Signature.Parameters = {
        {"runqueue", NdType::makePtr(NdType::makeNamedRecord("rq"))},
        {"p", NdType::makePtr(NdType::makeNamedRecord("task_struct"))}};
  } else {
    const bool PMU = Dispatch == AArch64LinuxRoutineABI::ArmPMUFreeIRQ;
    const bool PCI = Dispatch == AArch64LinuxRoutineABI::PCIFixupDevice;
    const auto Types = linuxCallbackTypes(Dispatch);
    auto Type = Types.end();
    if (CFI) {
      if (CFIBlock->Succs.size() != 1 ||
          CFIBlock->Succs.front() != IndirectBlock->Id ||
          CFIBlock->Preds.size() != 1 ||
          !llvm::is_contained(IndirectBlock->Preds, CFIBlock->Preds.front()))
        return std::nullopt;
      // Clang cross-DSO CFI uses the canonical function type name.
      const auto ID =
          constantRegisterValueAtCall(Low, *CFI, NdVar::reg(a64reg::X0, 8))
              .Value;
      Type = llvm::find_if(Types, [&](const auto &T) { return ID == T.Slow; });
    } else if (Dispatch != AArch64LinuxRoutineABI::PSCICpuSuspendEnter) {
      Type = llvm::find_if(Types, [&](const auto &T) {
        return linuxKCFICall(Low, Image, Indirect->Instruction, *IndirectBlock,
                             T);
      });
    }
    if (Type == Types.end())
      return std::nullopt;
    if (aarch64LinuxESRDispatch(Dispatch)) {
      // The guarded prototype, not the OS release or a W-register spill,
      // identifies the width and the position of the exception syndrome.
      const auto ESR = NdType::makeInt(Type->ESRBytes, false);
      const auto Regs = NdType::makePtr(NdType::makeNamedRecord("pt_regs"));
      if (Dispatch == AArch64LinuxRoutineABI::BreakHookDispatch) {
        Hint.Signature.ReturnType = NdType::makeInt(4, true);
        Hint.Signature.Parameters = {{"regs", Regs}, {"esr", ESR}};
      } else {
        Hint.Signature.ReturnType = NdType::makeVoid();
        Hint.Signature.Parameters = {{"esr", ESR}, {"regs", Regs}};
      }
    } else if (aarch64LinuxIRQDispatch(Dispatch)) {
      Hint.Signature = aarch64LinuxIRQSignature(Dispatch, /*Callback=*/true);
    } else if (Dispatch == AArch64LinuxRoutineABI::CPUIdleReflect) {
      Hint.Signature = aarch64LinuxIdleReflectSignature();
    } else if (Dispatch == AArch64LinuxRoutineABI::EFIReboot) {
      Hint.Signature = aarch64LinuxEFIResetSignature();
    } else if (PCI) {
      Hint.Signature.ReturnType = NdType::makeVoid();
      Hint.Signature.Parameters = {
          {"dev", NdType::makePtr(NdType::makeNamedRecord("pci_dev"))}};
    } else if (PMU) {
      // pmu_irq_ops.free_pmuirq is unchanged by the addition of the
      // per-CPU bank argument to the enclosing routine.
      Hint.Signature.ReturnType = NdType::makeVoid();
      Hint.Signature.Parameters = {{"irq", NdType::makeInt(4, false)},
                                   {"cpu", NdType::makeInt(4, true)},
                                   {"devid", NdType::makePtr()}};
    } else {
      Hint.Signature.ReturnType = NdType::makeInt(4, true);
      Hint.Signature.Parameters = {{"state", NdType::makeInt(4, false)},
                                   {"entry_point", NdType::makeInt(8, false)}};
    }
  }
  std::string Error;
  if (!assignAnalystCallABI(Hint, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::make_pair(Indirect->Instruction, std::move(Hint));
}

/// A partial result defines one end of a physical register. The other bytes
/// come from the call's unknown clobber. Keep that dependency visible to SSA.
void appendPartialReturnRegister(std::vector<MedOp> &Ops, va_t Address,
                                 MedVar Register, MedVar Value,
                                 unsigned ByteOffset,
                                 llvm::function_ref<MedVar(uint16_t)> Temp) {
  MedOp Unused;
  Unused.Opcode = NdOp::SUBBYTES;
  Unused.Addr = Address;
  Unused.Output = Temp(Register.Size - Value.Size);
  Unused.addInput(Register);
  Unused.addInput(MedVar::makeConst(ByteOffset ? 0 : Value.Size, 4));
  MedOp Merge;
  Merge.Opcode = NdOp::CONCAT;
  Merge.Addr = Address;
  Merge.Output = Register;
  Merge.addInput(ByteOffset ? Value : Unused.Output);
  Merge.addInput(ByteOffset ? Unused.Output : Value);
  Ops.push_back(std::move(Unused));
  Ops.push_back(std::move(Merge));
}

/// The logical result uses object-byte offsets. Gather each integer register
/// in target byte order and preserve the call clobber in unoccupied lanes.
void appendMIPSByteResult(
    std::vector<MedOp> &Ops, const MedOp &Call,
    llvm::ArrayRef<SourceABIValueLocation> Pieces, Arch Target,
    llvm::function_ref<MedVar(uint16_t)> Temp,
    llvm::function_ref<MedVar(uint64_t, uint16_t)> Register) {
  const auto Emit = [&](NdOp Opcode, MedVar Out, MedVar A, MedVar B) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Addr = Call.Addr;
    Op.Output = Out;
    Op.addInput(A);
    if (B.Size)
      Op.addInput(B);
    Ops.push_back(std::move(Op));
    return Out;
  };
  unsigned ObjectOffset = 0;
  for (const auto &P : Pieces) {
    const unsigned Width = P.ValueBytes;
    const auto Result =
        Register(P.RegisterOffset, P.CarrierBytes ? P.CarrierBytes : Width);
    MedVar Word;
    for (unsigned I = 0; I < Width; ++I) {
      const unsigned At =
          ObjectOffset + (archLittleEndian(Target) ? Width - 1 - I : I);
      auto Byte =
          Emit(NdOp::SUBBYTES, Temp(1), Call.Output, MedVar::makeConst(At, 4));
      Word = I ? Emit(NdOp::CONCAT, Temp(I + 1), Word, Byte) : Byte;
    }
    if (P.CarrierBytes)
      appendPartialReturnRegister(Ops, Call.Addr, Result, Word,
                                  P.RegisterByteOffset, Temp);
    else
      Emit(NdOp::COPY, Result, Word, {});
    ObjectOffset += Width;
  }
}

/// Wide moves whose low lane reaches a declared narrow return. The same
/// physical register can hold unrelated pointers before its result is written.
std::vector<llvm::SmallBitVector>
narrowReturnCopies(const MedFunc &Func, const SourceABIValueLocation &Return,
                   const TargetRegInfo &TRI, BinaryFormat Fmt) {
  const auto Bytes = Return.ValueBytes;
  auto WideCopy = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
           Op.Output.Kind == MedVar::Reg && Op.Inputs[0].Kind == MedVar::Reg &&
           Op.Output.Size > Bytes &&
           (Op.Output.Size == 2 || Op.Output.Size == 4 ||
            Op.Output.Size == 8) &&
           Op.Inputs[0].Size == Op.Output.Size &&
           !TRI.isFrameOrLinkReg(Op.Output.RegOff) &&
           !TRI.isStackPointer(Op.Output.RegOff) &&
           !TRI.isVectorReg(Op.Output.RegOff) &&
           !TRI.isFrameOrLinkReg(Op.Inputs[0].RegOff) &&
           !TRI.isStackPointer(Op.Inputs[0].RegOff) &&
           !TRI.isVectorReg(Op.Inputs[0].RegOff);
  };

  using Registers = llvm::SmallSetVector<uint64_t, 4>;
  struct Demands {
    Registers AtExit, AtException;
  };
  std::vector<Demands> Demanded(Func.Blocks.size());
  std::vector<llvm::SmallBitVector> Copies(Func.Blocks.size());
  llvm::DenseMap<int, size_t> Indices;
  llvm::SmallSetVector<size_t, 16> Pending;
  for (auto [I, Block] : llvm::enumerate(Func.Blocks)) {
    Indices.try_emplace(Block.Id, I);
    if (llvm::any_of(Block.Ops,
                     [](const MedOp &Op) { return Op.Opcode == NdOp::RETURN; }))
      Pending.insert(I);
  }
  while (!Pending.empty()) {
    const auto I = Pending.pop_back_val();
    const auto &Block = Func.Blocks[I];
    const auto &Unwind = Demanded[I].AtException;
    auto Live = Demanded[I].AtExit;
    Live.insert(Unwind.begin(), Unwind.end());
    for (size_t OI = Block.Ops.size(); OI-- > 0;) {
      const auto &Op = Block.Ops[OI];
      if (Op.Opcode == NdOp::RETURN)
        Live.insert(Return.RegisterOffset);
      for (const auto &V : Op.IntrinsicOutputs)
        if (V.Kind == MedVar::Reg && V.Size >= Bytes)
          Live.remove(V.RegOff);
      if (Op.Output.Kind == MedVar::Reg && Op.Output.Size >= Bytes &&
          Live.remove(Op.Output.RegOff) && WideCopy(Op)) {
        if (Copies[I].empty())
          Copies[I].resize(Block.Ops.size());
        Copies[I].set(OI);
        Live.insert(Op.Inputs[0].RegOff);
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        Live.remove_if([&](uint64_t Reg) {
          return callClobbersRegister(Op, Reg, Bytes, TRI, Fmt);
        });
      // A protected range can leave at an interior operation. Retain copies
      // feeding a handler even across later ordinary-path overwrites.
      Live.insert(Unwind.begin(), Unwind.end());
    }
    const auto Propagate = [&](int Id, bool Exceptional) {
      const auto At = Indices.find(Id);
      if (At == Indices.end())
        return;
      auto &Pred = Demanded[At->second];
      auto &Needed = Exceptional ? Pred.AtException : Pred.AtExit;
      const auto Before = Needed.size();
      Needed.insert(Live.begin(), Live.end());
      if (Needed.size() != Before)
        Pending.insert(At->second);
    };
    for (int Pred : Block.Preds)
      Propagate(Pred, false);
    for (const auto &Edge : Block.ExceptionalPreds)
      Propagate(Edge.BlockId, true);
  }
  return Copies;
}
} // namespace

const SourceFunctionTypeHint *
LowToMedConverter::bindSourceCalls(MedFunc &Func, const LowFunc &Low,
                                   BinaryFormat Fmt,
                                   bool &BoundMIPSRecordCall) {
  // Bind the proved occurrence before SSA and DCE. Even if this access
  // feeds no value on one edge, the original program still read the object.
  if (AArch64BTF && SourceCallHintsEnabled && Image &&
      Image->AArch64LinuxKernel && !Image->IsRelocatable &&
      TargetArch == Arch::AArch64) {
    if (Func.ReturnValueEvidence == MedReturnValueEvidence::Unknown &&
        AArch64BTF->WideRecordResults.contains(Low.Entry))
      Func.ReturnValueEvidence = MedReturnValueEvidence::ReturnsAggregate;
    const auto It = AArch64BTF->ObservedLoads.find(Low.Entry);
    if (It != AArch64BTF->ObservedLoads.end())
      for (auto &Op : Func.Blocks.front().Ops)
        if (Op.Opcode == NdOp::LOAD &&
            It->second.contains({Op.Addr, Op.OriginSeq}))
          Op.SourceObserved = true;
  }

  // Image-independent IR clients supply explicit source contracts. Their
  // physical carriers do not depend on a container format. Runtime discovery
  // from a loaded image remains restricted to its supported Mach-O path.
  const bool ExplicitSites =
      SourceCallSiteHints && !SourceCallSiteHints->empty();
  const bool RuntimeHints =
      SourceCallRuntimeHintsEnabled && Image && Fmt == BinaryFormat::MachO;
  // Standalone clients historically supplied one shared map. The pipeline
  // keeps entry declarations separate from call-only thunk declarations.
  const auto *EntryHints =
      SourceEntryTypeHints ? SourceEntryTypeHints : SourceCalleeTypeHints;
  const bool ExplicitEntry = EntryHints && EntryHints->count(Low.Entry);
  const auto *Kernel = SourceCallHintsEnabled && SourceCalleeTypeHints &&
                               !SourceCalleeTypeHints->empty() && Image
                           ? Image->AArch64LinuxKernel.get()
                           : nullptr;
  std::optional<AArch64LinuxRoutineABI> GuardedEntry;
  if (Kernel) {
    const auto It = Kernel->RoutineABIs.find(Low.Entry);
    if (It != Kernel->RoutineABIs.end() &&
        (ExplicitEntry || aarch64LinuxESRDispatch(It->second)) &&
        aarch64LinuxGuardedCallback(It->second))
      GuardedEntry = It->second;
  }
  const auto isKernelTarget = [&](va_t Target) {
    return (Kernel->RoutineABIs.contains(Target) ||
            (AArch64BTF && AArch64BTF->CallTargets.contains(Target))) &&
           SourceCalleeTypeHints->contains(Target) &&
           (!UserPrototypeCallees || !UserPrototypeCallees->count(Target));
  };
  const bool KernelCalls =
      Kernel &&
      (!Kernel->RoutineABIs.empty() ||
       (AArch64BTF && !AArch64BTF->CallTargets.empty())) &&
      llvm::any_of(Low.Blocks, [&](const LowBlock &Block) {
        return llvm::any_of(Block.Ops, [&](const LowOp &Op) {
          return Op.Opcode == NdOp::CALL && Op.NumInputs &&
                 Op.Inputs[0].isConst() && isKernelTarget(Op.Inputs[0].Offset);
        });
      });
  const bool MIPSRecords =
      isMIPS(TargetArch) && Fmt == BinaryFormat::ELF &&
      ((ExplicitEntry && EntryHints->at(Low.Entry).MIPSRecords) ||
       (ExplicitSites && llvm::any_of(*SourceCallSiteHints,
                                      [](const auto &S) {
                                        return S.second.Signature.MIPSRecords;
                                      })) ||
       (SourceCalleeTypeHints && !SourceCalleeTypeHints->empty() &&
        llvm::any_of(Low.Blocks, [&](const auto &B) {
          return llvm::any_of(B.Ops, [&](const auto &Op) {
            if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
                !Op.Inputs[0].isConst())
              return false;
            auto It = SourceCalleeTypeHints->find(Op.Inputs[0].Offset);
            return It != SourceCalleeTypeHints->end() && It->second.MIPSRecords;
          });
        })));
  if (!SourceCallHintsEnabled ||
      (Image && !RuntimeHints && !ExplicitSites && !ExplicitEntry &&
       !MIPSRecords && !KernelCalls && !GuardedEntry) ||
      (Image && (Image->IsRelocatable || Image->Arch != TargetArch)) ||
      (TargetArch != Arch::AArch64 && TargetArch != Arch::X64 && !MIPSRecords))
    return nullptr;
  const std::map<unsigned, ObjCReceiverTypeHint> *BlockParameters = nullptr;
  if (ObjCBlockParameterReceivers)
    if (auto It = ObjCBlockParameterReceivers->find(Low.Entry);
        It != ObjCBlockParameterReceivers->end())
      BlockParameters = &It->second;
  const std::map<uint64_t, ObjCReceiverTypeHint> *BlockCaptures = nullptr;
  if (ObjCBlockCaptureReceivers)
    if (auto It = ObjCBlockCaptureReceivers->find(Low.Entry);
        It != ObjCBlockCaptureReceivers->end())
      BlockCaptures = &It->second;
  auto Hints =
      RuntimeHints
          ? buildObjCSourceCallHints(*Image, Low, BlockParameters,
                                     BlockCaptures, SourceCalleeTypeHints)
          : std::map<va_t, SourceCallTypeHint>();
  if (GuardedEntry)
    if (auto Callback = linuxKernelCallback(Low, *Image, *GuardedEntry))
      Hints.insert(std::move(*Callback));
  // The call uses a physical pointer. Borrow the idmap entry's ABI, not
  // its linked address; other callers need not have this continuation.
  if (Kernel && Kernel->InitTransfer) {
    const auto &T = *Kernel->InitTransfer;
    if (Kernel->transfersToHost(*Image, Low.Entry, T.Site) &&
        isKernelTarget(T.Switch)) {
      SourceCallTypeHint Hint;
      Hint.Signature = SourceCalleeTypeHints->at(T.Switch);
      Hint.DoesNotReturn = true;
      Hints.emplace(T.Site, std::move(Hint));
    }
  }
  if (RuntimeHints) {
    auto SwiftHints = buildSwiftValueWitnessCallHints(*Image, Low);
    for (auto &[Address, Hint] : SwiftHints) {
      auto [It, Inserted] = Hints.emplace(Address, std::move(Hint));
      if (!Inserted)
        Hints.erase(It);
    }
    auto VirtualHints = buildSwiftVirtualCallHints(*Image, Low);
    for (auto &[Address, Hint] : VirtualHints) {
      auto [It, Inserted] = Hints.emplace(Address, std::move(Hint));
      if (!Inserted)
        Hints.erase(It);
    }
  }
  if (RuntimeHints) {
    for (auto &[Address, Hint] :
         buildSwiftConsumedInputCallHints(*Image, Low)) {
      const auto Existing = Hints.find(Address);
      if (Existing != Hints.end() &&
          Existing->second.CallKind == Hint.CallKind &&
          Existing->second.TargetAddress == Hint.TargetAddress &&
          Existing->second.TargetName == Hint.TargetName &&
          equalSourceABIs(Existing->second.Signature, Hint.Signature))
        Existing->second.SwiftConsumedInput = Hint.SwiftConsumedInput;
    }
  }
  const SourceFunctionTypeHint *EntrySignature = nullptr;
  if (EntryHints)
    if (auto It = EntryHints->find(Low.Entry); It != EntryHints->end()) {
      std::string Diagnostic;
      if ((!MIPSRecords || It->second.MIPSRecords) &&
          It->second.Architecture == TargetArch &&
          validateSourceABI(It->second, Diagnostic))
        EntrySignature = &It->second;
    }
  if (RuntimeHints) {
    const ObjCBlockCaptureCallFields *Captures = nullptr;
    if (ObjCBlockCaptureFields)
      if (auto It = ObjCBlockCaptureFields->find(Low.Entry);
          It != ObjCBlockCaptureFields->end())
        Captures = &It->second;
    auto BlockHints =
        buildObjCBlockCallHints(*Image, Low, EntrySignature, &Hints, Captures);
    Hints.insert(BlockHints.begin(), BlockHints.end());
  }
  if (RuntimeHints && EntrySignature) {
    auto FunctionPointers = buildCFunctionParameterCallHints(
        *Image, Low, *EntrySignature, SourceCalleeTypeHints);
    for (auto &[Address, Hint] : FunctionPointers) {
      const auto [It, Inserted] = Hints.emplace(Address, std::move(Hint));
      if (!Inserted)
        Hints.erase(It);
    }
  }
  if (RuntimeHints && SourceCalleeTypeHints) {
    auto NativeHints =
        buildImmutableNativeCallHints(*Image, Low, *SourceCalleeTypeHints);
    for (auto &[Address, Hint] : NativeHints) {
      const auto [It, Inserted] = Hints.emplace(Address, std::move(Hint));
      if (!Inserted)
        Hints.erase(It);
    }
  }
  std::optional<SourceFunctionTypeHint> ProvisionalBooleanEntry;
  if (RuntimeHints && !EntrySignature) {
    bool HasBooleanCandidate = false;
    for (const auto &Block : Low.Blocks) {
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        const auto Site = sourceCallOccurrenceKey(Op);
        if (Site && Site->StaticTarget &&
            swiftBooleanRuntimeVeneerCandidate(*Image, *Site->StaticTarget)) {
          HasBooleanCandidate = true;
          break;
        }
      }
      if (HasBooleanCandidate)
        break;
    }
    if (HasBooleanCandidate)
      ProvisionalBooleanEntry =
          provisionalNativeSwiftBooleanEntry(*Image, Low.Entry);
  }
  if (RuntimeHints && (EntrySignature || ProvisionalBooleanEntry)) {
    const auto Booleans = qualifySwiftBooleanProjections(
        *Image, Low,
        EntrySignature ? *EntrySignature : *ProvisionalBooleanEntry,
        SourceCalleeTypeHints);
    for (const auto &Boolean : Booleans) {
      const auto Signature =
          swiftBooleanNormalizedSignature(Boolean.Runtime.ImportName);
      if (!Signature)
        continue;
      SourceCallTypeHint Hint;
      Hint.CallKind = SourceCallTypeHint::Kind::SwiftBooleanProjection;
      Hint.BooleanResult = SourceCallTypeHint::BooleanResultProjection{
          Low.Entry, Boolean.Normalization.Site};
      Hint.Signature = *Signature;
      Hint.TargetAddress = Boolean.Runtime.ImportSlot;
      Hint.TargetName =
          llvm::StringRef(Boolean.Runtime.ImportName).drop_front().str();
      Hints.emplace(Boolean.Normalization.Site.Instruction, std::move(Hint));
    }
  }
  const auto OpaqueHints =
      RuntimeHints && SourceCalleeFunctions && SourceCalleeTypeHints
          ? buildSwiftOpaqueValueCallHints(*Image, Low, *SourceCalleeTypeHints,
                                           *SourceCalleeFunctions)
          : std::map<va_t, SourceCallTypeHint>{};
  const auto ConstructorHints =
      RuntimeHints && SourceCalleeFunctions && SourceCalleeTypeHints
          ? buildSwiftFixedRecordConstructorCallHints(
                *Image, Low, *SourceCalleeTypeHints, *SourceCalleeFunctions)
          : std::map<va_t, SourceCallTypeHint>{};
  const auto &TRI = getTargetRegInfo(TargetArch);
  auto Temporary = [&](uint16_t Size) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = allocVarId();
    V.Size = Size;
    V.TheArch = TargetArch;
    return V;
  };
  std::set<SourceCallOccurrenceKey> UnboundCalls;
  std::optional<std::map<SourceCallOccurrenceKey, va_t>> ConstantCalls;
  for (const auto &Block : Low.Blocks)
    for (const auto &Op : Block.Ops)
      if (const auto Site = sourceCallOccurrenceKey(Op))
        UnboundCalls.insert(*Site);
  for (auto &Block : Func.Blocks) {
    std::vector<MedOp> Ops;
    for (auto Op : Block.Ops) {
      std::optional<MedVar> ReturnTarget;
      if (Op.Opcode == NdOp::RETURN && EntrySignature &&
          EntrySignature->MIPSRecords) {
        // JR captures its target before the delay slot. Keep that dependency
        // live through SSA alongside the source result written in the slot.
        if (Op.NumInputs != 1)
          throw LowToMedConversionError(
              "MIPS return lacks its captured target");
        ReturnTarget = Op.Inputs[0];
      }
      if (Op.Opcode == NdOp::RETURN && EntrySignature &&
          EntrySignature->ReturnType->Kind == NdTypeKind::Void) {
        // RET reads the architecture's conventional result register in the
        // generic LowIR model.  An authenticated source signature returning
        // void makes that machine value unobservable; keeping it would retain
        // an undefined caller-saved carrier and reject an otherwise complete
        // source projection.
        Op.NumInputs = 0;
      } else if (Op.Opcode == NdOp::RETURN && EntrySignature &&
                 EntrySignature->ReturnType->Kind == NdTypeKind::Struct &&
                 EntrySignature->ReturnLocation.Kind !=
                     SourceABICarrierKind::IndirectResultPointer) {
        Op.NumInputs = 0;
        for (const auto &Piece : EntrySignature->ReturnComponents) {
          auto Value =
              ndVarToMedVar(NdVar::reg(Piece.RegisterOffset, Piece.ValueBytes));
          if (Piece.Kind == SourceABICarrierKind::BooleanRegister) {
            MedOp Bit;
            Bit.Opcode = NdOp::INT_AND;
            Bit.Addr = Op.Addr;
            Bit.Output = Temporary(1);
            Bit.addInput(Value);
            Bit.addInput(MedVar::makeConst(1, 1));
            Value = Bit.Output;
            Ops.push_back(std::move(Bit));
          }
          Op.addInput(Value);
        }
      } else if (Op.Opcode == NdOp::RETURN && EntrySignature &&
                 !EntrySignature->ReturnComponents.empty()) {
        // Publish both physical dependencies before SSA. They are separate
        // registers, not one contiguous register-bank slice (notably RAX/RDX).
        MedOp Result;
        Result.Opcode = NdOp::CONCAT;
        Result.Addr = Op.Addr;
        Result.Output = Temporary(EntrySignature->ReturnType->Size);
        for (const auto I : {1U, 0U}) {
          const auto &Piece = EntrySignature->ReturnComponents[I];
          Result.addInput(ndVarToMedVar(
              NdVar::reg(Piece.RegisterOffset, Piece.ValueBytes)));
        }
        Op.NumInputs = 0;
        Op.addInput(Result.Output);
        Ops.push_back(std::move(Result));
      } else if (Op.Opcode == NdOp::RETURN && EntrySignature &&
                 (EntrySignature->ReturnLocation.Kind ==
                      SourceABICarrierKind::IntegerRegister ||
                  (EntrySignature->MIPSRecords &&
                   EntrySignature->ReturnLocation.Kind ==
                       SourceABICarrierKind::FloatingRegister))) {
        // RET itself does not read X0/RAX. Publish the declared source lane
        // before SSA so PHIs carry its low bytes without requiring unknown
        // upper bits from a narrow call result.
        const auto &Return = EntrySignature->ReturnLocation;
        Op.NumInputs = 0;
        Op.addInput(ndVarToMedVar(
            NdVar::reg(Return.RegisterOffset, Return.ValueBytes)));
      }
      if (ReturnTarget)
        Op.addInput(*ReturnTarget);
      if (Op.Opcode == NdOp::RETURN && EntrySignature)
        if (const auto Error = sourceABIErrorResult(*EntrySignature)) {
          // This normally preserved register is also an observable Swift
          // output. Publish it before SSA, separately from the ordinary result.
          Op.addInput(ndVarToMedVar(NdVar::reg(Error->Location.RegisterOffset,
                                               Error->Location.ValueBytes)));
          Op.HasSourceErrorResult = true;
        }
      // Generic callee summaries can already have published integer/vector
      // register uses (notably SysV x64). A validated source ABI owns their
      // order and lanes. Only replace that complete summary shape; explicit
      // LowIR arguments and exact formatted calls retain their own contract.
      // Prototype argument counts can annotate explicit operands too: the
      // original single-target call occurrence must authorize reconstruction.
      const bool KernelCall = KernelCalls && Op.Opcode == NdOp::CALL &&
                              Op.NumInputs && Op.Inputs[0].isConst() &&
                              isKernelTarget(Op.Inputs[0].ConstVal);
      // A synthetic tail stub binds the named callee's declared ABI. The
      // transfer owns no decoded call occurrence at the callee address.
      const bool KernelTail =
          KernelCall && Op.OriginSeq < 0 && Op.Addr == Op.Inputs[0].ConstVal;
      const bool SummaryArguments =
          !Op.ExactArguments && Op.CalleeRegisterArgs >= 0 &&
          Op.NumInputs == 1u + Op.CalleeRegisterArgs +
                              std::max<int>(0, Op.CalleeVectorArgs) &&
          (KernelTail ||
           UnboundCalls.count({Op.Addr, Op.OriginSeq, Op.Opcode,
                               Op.Inputs[0].isConst()
                                   ? std::optional<va_t>(Op.Inputs[0].ConstVal)
                                   : std::nullopt}));
      const SourceCallOccurrenceKey Site{
          Op.Addr, Op.OriginSeq, Op.Opcode,
          Op.NumInputs && Op.Inputs[0].isConst()
              ? std::optional<va_t>(Op.Inputs[0].ConstVal)
              : std::nullopt};
      const auto SiteHint =
          SourceCallSiteHints ? SourceCallSiteHints->find(Site)
                              : std::map<SourceCallOccurrenceKey,
                                         SourceCallTypeHint>::const_iterator{};
      const bool ExplicitSite =
          ExplicitSites && SiteHint != SourceCallSiteHints->end();
      if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
          (Op.NumInputs != 1 && !SummaryArguments && !ExplicitSite)) {
        Ops.push_back(std::move(Op));
        continue;
      }
      std::optional<SourceCallTypeHint> Hint;
      if (ExplicitSite)
        Hint = SiteHint->second;
      else if (auto It = Hints.find(Op.Addr); It != Hints.end())
        Hint = It->second;
      else if ((RuntimeHints || !Image || MIPSRecords || KernelCall) &&
               SourceCalleeTypeHints && Op.Opcode == NdOp::CALL &&
               Op.Inputs[0].isConst()) {
        auto It = SourceCalleeTypeHints->find(Op.Inputs[0].ConstVal);
        if (It != SourceCalleeTypeHints->end()) {
          Hint.emplace();
          if (MIPSRecords || KernelCall)
            Hint->CallKind = SourceCallTypeHint::Kind::Native;
          Hint->Signature = It->second;
          Hint->TargetAddress = It->first;
          if (KernelCall) {
            Hint->TargetName = Image->getFunctionNameAt(It->first);
            // A typed call bypasses the ordinary extern declaration path.
            // Carry a proved terminal edge through that binding as well;
            // a void signature alone says nothing about continuation.
            Hint->DoesNotReturn =
                Op.DoesNotReturn && libc::isNoReturnTarget(*Image, It->first);
          }
          // The real native name is resolved by the ordinary call ABI pass.
        }
      }
      // The user's supported prototype already supplied the ordinary call's
      // arguments. An automatic SDK binding must not replace them with the
      // platform declaration. Match both import slots and direct-call stubs.
      if (Hint && !ExplicitSite &&
          Hint->CallKind == SourceCallTypeHint::Kind::DarwinRuntimeCall &&
          UserPrototypeCallees &&
          (UserPrototypeCallees->count(Hint->TargetAddress) ||
           (Op.Inputs[0].isConst() &&
            UserPrototypeCallees->count(Op.Inputs[0].ConstVal))))
        Hint.reset();
      if (Hint) {
        const auto Constructor = ConstructorHints.find(Op.Addr);
        if (Constructor != ConstructorHints.end() &&
            Hint->CallKind == Constructor->second.CallKind &&
            Hint->TargetAddress == Constructor->second.TargetAddress &&
            equalSourceABIs(Hint->Signature, Constructor->second.Signature))
          Hint->SwiftValueConstructor =
              Constructor->second.SwiftValueConstructor;
        const auto Found = OpaqueHints.find(Op.Addr);
        if (Found != OpaqueHints.end() &&
            Hint->CallKind == Found->second.CallKind &&
            Hint->TargetAddress == Found->second.TargetAddress &&
            equalSourceABIs(Hint->Signature, Found->second.Signature))
          Hint->SwiftOpaqueValue = Found->second.SwiftOpaqueValue;
      }
      std::vector<SourceABIParameter> Parameters;
      const bool NativeError =
          Hint && isNativeSwiftErrorSourceCall(*Hint, TargetArch) &&
          Op.Opcode == NdOp::CALL && Op.Inputs[0].isConst() &&
          Op.Inputs[0].ConstVal == Hint->TargetAddress &&
          SourceCalleeFunctions &&
          SourceCalleeFunctions->count(Hint->TargetAddress) &&
          SourceCalleeFunctions->at(Hint->TargetAddress) &&
          SourceCalleeFunctions->at(Hint->TargetAddress)->Entry ==
              Hint->TargetAddress;
      if (!Hint || (MIPSRecords && !Hint->Signature.MIPSRecords) ||
          Hint->Signature.Architecture != TargetArch ||
          !sourceABIParameters(Hint->Signature, Parameters) ||
          (Hint->Signature.ReturnLocation.Kind ==
               SourceABICarrierKind::IndirectResultPointer &&
           !sourceCallRetainsResultStorage(*Hint) &&
           sourceAggregateMembers(Hint->Signature.ReturnType).empty()) ||
          (hasSwiftErrorResult(Hint->Signature) &&
           !isSwiftWillThrowSourceCall(*Hint, TargetArch) && !NativeError) ||
          // Logical by-value reconstruction needs a separate copy-storage
          // proof. Analyst and recovered native calls retain the original ABI
          // pointer without reconstructing the value or introducing a copy.
          (Hint->CallKind != SourceCallTypeHint::Kind::Analyst &&
           !sourceCallRetainsNativeCarriers(*Hint) &&
           hasIndirectSourceParameters(Hint->Signature) &&
           (!isObjCByValueCopyHint(*Hint, Low.Entry, TargetArch) ||
            Op.Opcode != NdOp::CALL || !Op.Inputs[0].isConst() ||
            Hint->ByValueCopy->Site.Instruction != Op.Addr ||
            Hint->ByValueCopy->Site.Sequence != Op.OriginSeq ||
            Hint->ByValueCopy->Site.StaticTarget != Op.Inputs[0].ConstVal))) {
        Ops.push_back(std::move(Op));
        continue;
      }
      if (Hint->ImmutableNativeCall &&
          (!isImmutableNativeCallHint(*Hint, Low.Entry, TargetArch) ||
           Op.Opcode != NdOp::INDIR_CALL || Op.Inputs[0].isConst() ||
           Hint->ImmutableNativeCall->Site.Instruction != Op.Addr ||
           Hint->ImmutableNativeCall->Site.Sequence != Op.OriginSeq)) {
        Ops.push_back(std::move(Op));
        continue;
      }
      if (Hint->BooleanResult &&
          (!isSwiftBooleanSourceBinding(*Hint) ||
           Hint->BooleanResult->FunctionEntry != Low.Entry ||
           Hint->BooleanResult->Site.Instruction != Op.Addr ||
           Hint->BooleanResult->Site.Sequence != Op.OriginSeq ||
           Hint->BooleanResult->Site.Opcode != Op.Opcode ||
           !Op.Inputs[0].isConst() ||
           Hint->BooleanResult->Site.StaticTarget != Op.Inputs[0].ConstVal)) {
        Ops.push_back(std::move(Op));
        continue;
      }
      const auto &Signature = Hint->Signature;
      const bool HasStack =
          std::any_of(Parameters.begin(), Parameters.end(),
                      [](const SourceABIParameter &P) {
                        return P.Location.Kind == SourceABICarrierKind::Stack;
                      });
      std::optional<int64_t> Bias = 0;
      if (HasStack && TargetArch == Arch::X64)
        Bias = sourceCallReturnAddressBias(Image, TargetArch, Op.Addr);
      constexpr unsigned MaxParameters = limits::ir::
          kLowToMedSourceCallsLowToMedConverterBindSourceCallsParametersSizeLimit;
      static_assert(MaxParameters <= 64,
                    "ExactPointerInputs must cover all parameters");
      if (!Bias || Parameters.size() > MaxParameters) {
        Ops.push_back(std::move(Op));
        continue;
      }
      const bool ConstantNativeCall =
          ExplicitSite && Op.Opcode == NdOp::INDIR_CALL &&
          !Op.Inputs[0].isConst() &&
          Hint->CallKind == SourceCallTypeHint::Kind::Native &&
          Signature.Origin ==
              SourceFunctionTypeHint::OriginKind::NativeAnalysis;
      if (ConstantNativeCall) {
        if (!ConstantCalls)
          ConstantCalls = constantRegisterCallTargets(Low);
        const auto Found = ConstantCalls->find(Site);
        if (Found == ConstantCalls->end() ||
            Found->second != Hint->TargetAddress) {
          Ops.push_back(std::move(Op));
          continue;
        }
      }
      // Do this only after every binding check succeeds, so an unavailable
      // or invalid source declaration leaves the generic arguments intact.
      if (ConstantNativeCall) {
        // This source operation now names a proved callee and its complete
        // source declaration. Original LowIR and the physical occurrence key
        // above retain the register call for byte/stack validation. Never
        // turn a constant memory-call slot into its apparent code address.
        Op.Opcode = NdOp::CALL;
        Op.Inputs[0] =
            MedVar::makeConst(Hint->TargetAddress, TRI.PointerSize,
                              ConstantAddressProvenance::CodeAddress);
      }
      Op.NumInputs = 1;
      Op.ExactPointerInputs = 0;
      Op.IntegerCallSignature.reset();
      Op.ScalarCallSignature.reset();
      Op.CalleeRegisterArgs = -1;
      Op.CalleeVariadicFrom = -1;
      Op.CalleeVariadicRegisterFrom = -1;
      Op.CalleeVectorArgs = -1;
      Op.CalleeVectorSlots = 0;
      Op.CalleeVectorArgWidths = 0;
      Op.CalleeFloatReturnBytes = 0;
      Op.CalleeStackArgs = -1;
      for (size_t I = 0; I < Parameters.size(); ++I) {
        const auto &Location = Parameters[I].Location;
        MedVar Argument;
        if (Parameters[I].ParameterIndex == 1 &&
            Hint->SelectorReferenceAddress) {
          MedOp Load;
          Load.Opcode = NdOp::LOAD;
          Load.Addr = Op.Addr;
          Load.Output = Temporary(8);
          Load.addInput(
              MedVar::makeConst(Hint->SelectorReferenceAddress, 8,
                                ConstantAddressProvenance::DataAddress));
          Argument = Load.Output;
          Ops.push_back(std::move(Load));
        } else if (Location.Kind == SourceABICarrierKind::Stack) {
          MedOp Address;
          Address.Opcode = NdOp::INT_ADD;
          Address.Addr = Op.Addr;
          const auto Width = TRI.addressRegisterBytes();
          Address.Output = Temporary(Width);
          Address.addInput(ndVarToMedVar(NdVar::reg(TRI.StackPointer, Width)));
          Address.addInput(
              MedVar::makeConst(Location.EntryStackOffset - *Bias, Width,
                                ConstantAddressProvenance::Scalar));
          MedOp Load;
          Load.Opcode = NdOp::LOAD;
          Load.Addr = Op.Addr;
          Load.Output = Temporary(Location.ValueBytes);
          Load.addInput(Address.Output);
          Argument = Load.Output;
          Ops.push_back(std::move(Address));
          Ops.push_back(std::move(Load));
        } else if (Signature.MIPSRecords && Location.CarrierBytes) {
          MedOp Extract;
          Extract.Opcode = NdOp::SUBBYTES;
          Extract.Addr = Op.Addr;
          Extract.Output = Temporary(Location.ValueBytes);
          Extract.addInput(ndVarToMedVar(
              NdVar::reg(Location.RegisterOffset, Location.CarrierBytes)));
          Extract.addInput(MedVar::makeConst(Location.RegisterByteOffset, 4));
          Argument = Extract.Output;
          Ops.push_back(std::move(Extract));
        } else if (TargetArch == Arch::AArch64 &&
                   Location.Kind == SourceABICarrierKind::IntegerRegister &&
                   Location.ValueBytes < 4) {
          // AArch64 writes to Wn define the complete 32-bit register, even
          // when the source value carried by a call is only a byte or half.
          // Publish that architectural carrier before SSA, then extract the
          // declared source lane. Reading the narrow physical alias directly
          // would create a separate SSA web that misses converging Wn writes.
          MedOp Extract;
          Extract.Opcode = NdOp::SUBBYTES;
          Extract.Addr = Op.Addr;
          Extract.Output = Temporary(Location.ValueBytes);
          Extract.addInput(
              ndVarToMedVar(NdVar::reg(Location.RegisterOffset, 4)));
          Extract.addInput(
              MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar));
          Argument = Extract.Output;
          Ops.push_back(std::move(Extract));
        } else {
          Argument = ndVarToMedVar(
              NdVar::reg(Location.RegisterOffset, Location.ValueBytes));
        }
        // Use the validated, flattened ABI here. The source parameter's
        // index need not match its argument slot after splitting records.
        if (Parameters[I].Type->Kind == NdTypeKind::Ptr)
          Op.ExactPointerInputs |= uint64_t{1} << I;
        Op.addInput(Argument);
      }
      const auto &Return = Signature.ReturnLocation;
      const bool IndirectResult =
          Return.Kind == SourceABICarrierKind::IndirectResultPointer;
      const bool SwiftBool =
          Hint->CallKind == SourceCallTypeHint::Kind::SwiftBooleanProjection;
      const bool WritesWord =
          ZeroExtendedWordResults &&
          ((KernelCall && !ExplicitSite) ||
           (TargetArch == Arch::X64 && ExplicitSite &&
            Hint->CallKind == SourceCallTypeHint::Kind::Native)) &&
          Return.Kind == SourceABICarrierKind::IntegerRegister &&
          (Return.ValueBytes == 4 ||
           (TargetArch == Arch::AArch64 &&
            (Return.ValueBytes == 1 || Return.ValueBytes == 2))) &&
          Return.RegisterOffset == TRI.IntReturnReg &&
          ZeroExtendedWordResults->contains(Hint->TargetAddress);
      Op.Output = Return.Kind == SourceABICarrierKind::None || IndirectResult
                      ? MedVar()
                      : ndVarToMedVar(NdVar::reg(Return.RegisterOffset,
                                                 Return.ValueBytes));
      std::vector<MedOp> ReturnOps;
      const auto ReturnCarrier = [&](const SourceABIValueLocation &Location)
          -> std::optional<std::pair<uint64_t, uint16_t>> {
        if (Signature.MIPSRecords && Location.CarrierBytes)
          return {{Location.RegisterOffset, Location.CarrierBytes}};
        if (Location.Kind != SourceABICarrierKind::FloatingRegister ||
            !TRI.isVectorReg(Location.RegisterOffset))
          return std::nullopt;
        auto [Offset, Bytes] =
            TRI.findWideReg(Location.RegisterOffset, Location.ValueBytes);
        if (TRI.FPABIRegWidth)
          Bytes = std::min(Bytes, TRI.FPABIRegWidth);
        if (Bytes <= Location.ValueBytes ||
            TRI.subRegByteOffset(Location.RegisterOffset, Location.ValueBytes,
                                 Offset, Bytes) != 0)
          return std::nullopt;
        return std::make_pair(Offset, Bytes);
      };
      const auto AppendCarrier = [&](MedVar Value,
                                     std::pair<uint64_t, uint16_t> Wide,
                                     unsigned ByteOffset) {
        appendPartialReturnRegister(
            ReturnOps, Op.Addr,
            ndVarToMedVar(NdVar::reg(Wide.first, Wide.second)), Value,
            ByteOffset, Temporary);
      };
      if (NativeError) {
        // A single source operation owns both observable call results. Define
        // x21/R12 explicitly before SSA can treat its incoming value as an
        // ordinary preserved register and fold a following error test.
        Op.Output = Temporary(16);
        const auto Error = sourceABIErrorResult(Signature);
        for (const auto &[Offset, Register] :
             {std::pair<uint64_t, uint64_t>{0, Return.RegisterOffset},
              {8, Error->Location.RegisterOffset}}) {
          MedOp Extract;
          Extract.Opcode = NdOp::SUBBYTES;
          Extract.Addr = Op.Addr;
          Extract.Output = ndVarToMedVar(NdVar::reg(Register, 8));
          Extract.addInput(Op.Output);
          Extract.addInput(MedVar::makeConst(Offset, 4));
          ReturnOps.push_back(std::move(Extract));
        }
      } else if (IndirectResult && sourceCallRetainsResultStorage(*Hint)) {
        const auto Storage =
            ndVarToMedVar(NdVar::reg(Return.RegisterOffset, Return.ValueBytes));
        Op.addInput(Storage);
        if (Signature.MIPSRecords && isMIPSO32(TargetArch)) {
          // o32 returns its incoming hidden pointer in v0. Capture it before
          // the call clobbers argument registers. n32 and n64 leave v0 free.
          MedOp Save;
          Save.Opcode = NdOp::COPY;
          Save.Addr = Op.Addr;
          Save.Output = Temporary(Return.ValueBytes);
          Save.addInput(Storage);
          MedOp Result;
          Result.Opcode = NdOp::COPY;
          Result.Addr = Op.Addr;
          Result.Output =
              ndVarToMedVar(NdVar::reg(TRI.IntReturnReg, Return.ValueBytes));
          Result.addInput(Save.Output);
          Ops.push_back(std::move(Save));
          ReturnOps.push_back(std::move(Result));
        }
      } else if (IndirectResult) {
        // Preserve the pre-call hidden pointer before SSA introduces the
        // caller-saved x8 clobber. A declared result initializes every record
        // field; the logical call keeps the ordinary source parameter list.
        MedOp Address;
        Address.Opcode = NdOp::COPY;
        Address.Addr = Op.Addr;
        Address.Output = Temporary(8);
        Address.addInput(ndVarToMedVar(NdVar::reg(Return.RegisterOffset, 8)));
        const auto Buffer = Address.Output;
        Ops.push_back(std::move(Address));
        Op.Output = Temporary(Signature.ReturnType->Size);
        for (const auto &Member :
             sourceAggregateMembers(Signature.ReturnType)) {
          MedOp Extract;
          Extract.Opcode = NdOp::SUBBYTES;
          Extract.Addr = Op.Addr;
          Extract.Output = Temporary(Member.Type->Size);
          Extract.addInput(Op.Output);
          Extract.addInput(MedVar::makeConst(Member.ByteOffset, 4));
          MedOp Field;
          Field.Opcode = NdOp::INT_ADD;
          Field.Addr = Op.Addr;
          Field.Output = Temporary(8);
          Field.addInput(Buffer);
          Field.addInput(MedVar::makeConst(Member.ByteOffset, 8));
          MedOp Store;
          Store.Opcode = NdOp::STORE;
          Store.Addr = Op.Addr;
          Store.addInput(Field.Output);
          Store.addInput(Extract.Output);
          ReturnOps.push_back(std::move(Extract));
          ReturnOps.push_back(std::move(Field));
          ReturnOps.push_back(std::move(Store));
        }
      } else if (Signature.MIPSRecords &&
                 mips::isByteRecord(Signature.ReturnType)) {
        Op.Output = Temporary(Signature.ReturnType->Size);
        appendMIPSByteResult(ReturnOps, Op, Signature.ReturnComponents,
                             TargetArch, Temporary,
                             [&](uint64_t Offset, uint16_t Width) {
                               return ndVarToMedVar(NdVar::reg(Offset, Width));
                             });
      } else if (!Signature.ReturnComponents.empty()) {
        Op.Output = Temporary(Signature.ReturnType->Size);
        const auto Members = Signature.MIPSRecords
                                 ? sourceValueMembers(Signature.ReturnType)
                                 : sourceAggregateMembers(Signature.ReturnType);
        for (size_t I = 0; I < Signature.ReturnComponents.size(); ++I) {
          const auto &Piece = Signature.ReturnComponents[I];
          const auto Wide = ReturnCarrier(Piece);
          const bool Boolean =
              Piece.Kind == SourceABICarrierKind::BooleanRegister;
          MedOp Extract;
          Extract.Opcode = NdOp::SUBBYTES;
          Extract.Addr = Op.Addr;
          Extract.Output = (Wide || Boolean)
                               ? Temporary(Piece.ValueBytes)
                               : ndVarToMedVar(NdVar::reg(Piece.RegisterOffset,
                                                          Piece.ValueBytes));
          Extract.addInput(Op.Output);
          Extract.addInput(MedVar::makeConst(
              Members.empty() ? I * Piece.ValueBytes : Members[I].ByteOffset,
              4));
          const auto Value = Extract.Output;
          ReturnOps.push_back(std::move(Extract));
          if (Boolean) {
            // The genuine _Bool field normalizes bit zero. Keep every other
            // physical bit dependent on this call's unknown clobber, including
            // bits 7:1 of the low byte. A byte-valued extract alone would
            // silently define them. Ordinary DCE can remove an unused carrier.
            MedOp Upper;
            Upper.Opcode = NdOp::INT_AND;
            Upper.Addr = Op.Addr;
            Upper.Output = Temporary(8);
            Upper.addInput(ndVarToMedVar(NdVar::reg(Piece.RegisterOffset, 8)));
            Upper.addInput(MedVar::makeConst(~uint64_t(1), 8));
            MedOp Extend;
            Extend.Opcode = NdOp::INT_ZEXT;
            Extend.Addr = Op.Addr;
            Extend.Output = Temporary(8);
            Extend.addInput(Value);
            MedOp Merge;
            Merge.Opcode = NdOp::INT_OR;
            Merge.Addr = Op.Addr;
            Merge.Output = ndVarToMedVar(NdVar::reg(Piece.RegisterOffset, 8));
            Merge.addInput(Upper.Output);
            Merge.addInput(Extend.Output);
            ReturnOps.push_back(std::move(Upper));
            ReturnOps.push_back(std::move(Extend));
            ReturnOps.push_back(std::move(Merge));
          } else if (Wide)
            AppendCarrier(Value, *Wide, Piece.RegisterByteOffset);
        }
      } else if (SwiftBool || WritesWord) {
        // The Swift caller proves the high bytes unobservable at this site.
        // For W0/EAX the callee proves them zero on every return. Neither
        // follows from the signedness or width of a C prototype.
        Op.Output = Temporary(SwiftBool ? 1 : Return.ValueBytes);
        MedOp Extend;
        Extend.Opcode = NdOp::INT_ZEXT;
        Extend.Addr = Op.Addr;
        Extend.Output = ndVarToMedVar(NdVar::reg(Return.RegisterOffset, 8));
        Extend.addInput(Op.Output);
        ReturnOps.push_back(std::move(Extend));
      } else if (Return.Kind == SourceABICarrierKind::IntegerRegister &&
                 Return.ValueBytes < 8) {
        // A scalar ABI result does not define the rest of its register. Keep
        // those bits tied to this call's unknown clobber instead of either
        // preserving the pre-call input or inventing an architectural write.
        Op.Output = Temporary(Return.ValueBytes);
        MedVar Value = Op.Output;
        if (Return.ExtendTo32Bits) {
          MedOp Extend;
          Extend.Opcode =
              Signature.ReturnType->IsSigned ? NdOp::INT_SEXT : NdOp::INT_ZEXT;
          Extend.Addr = Op.Addr;
          Extend.Output = Temporary(4);
          Extend.addInput(Value);
          Value = Extend.Output;
          ReturnOps.push_back(std::move(Extend));
        }
        MedOp Upper;
        Upper.Opcode = NdOp::SUBBYTES;
        Upper.Addr = Op.Addr;
        Upper.Output = Temporary(8 - Value.Size);
        Upper.addInput(ndVarToMedVar(NdVar::reg(Return.RegisterOffset, 8)));
        Upper.addInput(MedVar::makeConst(Value.Size, 4));
        MedOp Merge;
        Merge.Opcode = NdOp::CONCAT;
        Merge.Addr = Op.Addr;
        Merge.Output = ndVarToMedVar(NdVar::reg(Return.RegisterOffset, 8));
        Merge.addInput(Upper.Output);
        Merge.addInput(Value);
        ReturnOps.push_back(std::move(Upper));
        ReturnOps.push_back(std::move(Merge));
      } else if (const auto Wide = ReturnCarrier(Return)) {
        AppendCarrier(Op.Output, *Wide, 0);
      }
      // These hints were matched to an exact imported runtime declaration by
      // the loader and passed ABI validation above. Carry its termination
      // effect into MedIR as well as source flow. Native candidate signatures
      // are not declarations of this effect and use the separate fixed point.
      if (Hint->DoesNotReturn &&
          Signature.ReturnType->Kind == NdTypeKind::Void &&
          (Hint->CallKind == SourceCallTypeHint::Kind::ObjCRuntimeCall ||
           Hint->CallKind == SourceCallTypeHint::Kind::DarwinRuntimeCall ||
           Hint->CallKind == SourceCallTypeHint::Kind::SwiftRuntimeCall))
        Op.DoesNotReturn = true;
      BoundMIPSRecordCall |= Signature.MIPSRecords;
      Op.SourceCallHint =
          std::make_shared<const SourceCallTypeHint>(std::move(*Hint));
      Ops.push_back(std::move(Op));
      for (auto &ReturnOp : ReturnOps)
        Ops.push_back(std::move(ReturnOp));
    }
    Block.Ops = std::move(Ops);
  }

  if (!EntrySignature ||
      EntrySignature->ReturnLocation.Kind !=
          SourceABICarrierKind::IntegerRegister ||
      EntrySignature->ReturnLocation.ValueBytes >= 8)
    return EntrySignature;
  const auto Bytes = EntrySignature->ReturnLocation.ValueBytes;
  const auto Copies =
      narrowReturnCopies(Func, EntrySignature->ReturnLocation, TRI, Fmt);
  for (auto [BI, Block] : llvm::enumerate(Func.Blocks)) {
    if (Copies[BI].empty())
      continue;
    std::vector<MedOp> Ops;
    Ops.reserve(Block.Ops.size());
    for (auto [OI, Original] : llvm::enumerate(Block.Ops)) {
      auto Op = std::move(Original);
      if (Copies[BI].test(OI)) {
        // A saved full register can carry a narrow result through several
        // merges before the final return. Expose its low-lane dependency now
        // so subregister normalization builds narrow PHIs along that path.
        // CONCAT preserves every upper bit; it is not a narrow register write.
        const auto Input = Op.Inputs[0];
        MedOp Low;
        Low.Opcode = NdOp::SUBBYTES;
        Low.Addr = Op.Addr;
        Low.Output = Temporary(Bytes);
        Low.addInput(ndVarToMedVar(NdVar::reg(Input.RegOff, Bytes)));
        Low.addInput(MedVar::makeConst(0, 4));
        MedVar Value = Low.Output;
        Ops.push_back(std::move(Low));
        // Reassemble with ordinary 1/2/4/8-byte values. A seven-byte "high"
        // would leak a nonexistent uint56_t into C when this register also
        // carries a pointer along another path.
        for (uint16_t Width = Bytes; Width < Input.Size; Width *= 2) {
          MedOp Upper;
          Upper.Opcode = NdOp::SUBBYTES;
          Upper.Addr = Op.Addr;
          Upper.Output = Temporary(Width);
          Upper.addInput(Input);
          Upper.addInput(MedVar::makeConst(Width, 4));
          const bool Last = Width * 2 == Input.Size;
          MedOp Piece;
          Piece.Opcode = NdOp::CONCAT;
          Piece.Addr = Op.Addr;
          Piece.Output = Last ? Op.Output : Temporary(Width * 2);
          Piece.addInput(Upper.Output);
          Piece.addInput(Value);
          Value = Piece.Output;
          Ops.push_back(std::move(Upper));
          if (Last) {
            Op.Opcode = Piece.Opcode;
            Op.NumInputs = 0;
            Op.addInput(Piece.Inputs[0]);
            Op.addInput(Piece.Inputs[1]);
          } else {
            Ops.push_back(std::move(Piece));
          }
        }
      }
      Ops.push_back(std::move(Op));
    }
    Block.Ops = std::move(Ops);
  }
  return EntrySignature;
}
} // namespace neverd
