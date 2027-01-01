//===- LowToMed.cpp - LowIR to MedIR conversion orchestration ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LowIR to MedIR (SSA) conversion: main entry point and nd-var-to-MedVar
/// mapping. Stack analysis, sub-register fixups, call return-value ABI
/// modeling, and the individual passes live in their own translation units.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/LowToMed.h"

#include "../ARM/WindowsGuardCheck.h"
#include "../X86/I386GOTData.h"
#include "../X86/RegistrationEpilogue.h"
#include "../X86/RegistrationPhysicalFrame.h"
#include "../X86/RegistrationPrologue.h"
#include "../X86/RegistrationRoots.h"
#include "../X86/RegistrationSEH4PhysicalFrame.h"
#include "../pass/MedHandlerResumes.h"
#include "AArch64ShadowCallStack.h"
#include "ComputedBranchScalars.h"
#include "GoCurrentGoroutine.h"
#include "GoStackGrowth.h"
#include "GoWrapperHandOff.h"
#include "I386LinuxStackCall.h"
#include "LowToMedCallReturnDetail.h"
#include "M68K/ELFCalls.h"
#include "M68K/LoopCalls.h"
#include "MIPS/PICGlobalPointer.h"
#include "PowerPC/ELFCalls.h"
#include "SPU/Frame.h"
#include "SPU/Insertions.h"
#include "X64LinuxStackCall.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/GoRuntimeEntries.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ExceptionReturn.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVECount.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/RuntimeRoutineIntrinsics.h"
#include "neverd/ir/intrinsics/X86/X64Syscall.h"
#include "neverd/ir/intrinsics/X86/X86DescriptorState.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/intrinsics/X86/X86SgxLeaves.h"
#include "neverd/ir/intrinsics/X86/X86Unsupported.h"
#include "neverd/ir/low/AArch64WindowsLse.h"
#include "neverd/ir/low/AArch64WritebackMemory.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/GoInlinedRoutine.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowIntrinsicOutputs.h"
#include "neverd/ir/low/LowMaskedMerges.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/ir/low/LowRawEnvironment.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/M68K/IntegerTrap.h"
#include "neverd/ir/low/MIPS/MIPSControlTarget.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/ir/low/SEHArm64Cookie.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/X86/X64EntryFrame.h"
#include "neverd/ir/low/X86/X64HomeSlots.h"
#include "neverd/ir/low/X86/X86CompactShape.h"
#include "neverd/ir/low/X86/X86FourSourceShape.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/ir/low/X86ArithmeticFlags.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MIPS/MIPSMergeValues.h"
#include "neverd/ir/med/MIPS/MIPSReturnTargets.h"
#include "neverd/ir/med/MIPS/MIPSSourceAccumulators.h"
#include "neverd/ir/med/MIPS/MIPSSourceVectors.h"
#include "neverd/ir/med/MedBoundCallStackArguments.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/MedConstantDivision.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedDominatedSelects.h"
#include "neverd/ir/med/MedShiftedReturnPaths.h"
#include "neverd/ir/med/MedSyscallConvention.h"
#include "neverd/ir/med/SPU/Arguments.h"
#include "neverd/ir/med/X86/X86CpuidSubleaf.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86PlainFloating.h"
#include "neverd/ir/med/X86/X86RegistrationCall.h"
#include "neverd/ir/med/X86/X86RegistrationEntry.h"
#include "neverd/ir/med/X86/X86RegistrationSEHRegisters.h"
#include "neverd/ir/med/X86/X86ReturnSlot.h"
#include "neverd/ir/med/X86/X86ScalarSigns.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/ELF/PowerPCABI.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/MachO/SourceRegisterCopy.h"
#include "neverd/loader/ObjC/ObjCClassGetterCalls.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <deque>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>

#define DEBUG_TYPE "neverd-low-to-med"

namespace neverd {

// SETcc on i386 is a masked full-register merge. It can be followed
// by a wide shift even though only the new low byte is consumed.
static bool preservedUpperWord(const MedOp &Op) {
  return Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
         Op.Output.Kind == MedVar::Temp && Op.Output.Size == 4 &&
         Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Size == 4 &&
         Op.Inputs[1].Size == 4 &&
         return_contract::isScalarLiteral(Op.Inputs[1]) &&
         (Op.Inputs[1].ConstVal == UINT32_C(0xffffff00) ||
          Op.Inputs[1].ConstVal == UINT32_C(0xffff0000)) &&
         !medReadsInputsWhole(Op);
}

static bool hasShiftedPartialWrite(const MedFunc &Func) {
  return llvm::any_of(Func.Blocks, [](const MedBlock &B) {
    return llvm::any_of(B.Ops, preservedUpperWord) &&
           llvm::any_of(B.Ops, [](const MedOp &Op) {
             return Op.Opcode == NdOp::INT_LEFT;
           });
  });
}

// A partial register write merges the new low bytes with the old high
// bytes. If the latter reach no observer, the synthetic slice is not an
// entry-register use. Establish this before calling-convention discovery.
static bool discardUnreadRegisterSlices(MedFunc &Func, const TargetRegInfo &TRI,
                                        BinaryFormat Format) {
  const auto Registers = TRI.integerArgumentLayout(Format).Registers;
  llvm::SmallVector<MedOp *, 8> Slices;
  size_t Count = 0;
  for (auto &Block : Func.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return false;
    Count += Block.Ops.size() + Block.Phis.size();
    for (auto &Op : Block.Ops) {
      if (TRI.TheArch == Arch::X86) {
        if (preservedUpperWord(Op))
          Slices.push_back(&Op);
        continue;
      }
      if (Op.Opcode != NdOp::SUBBYTES || Op.OriginSeq >= 0 ||
          Op.NumInputs != 2 || Op.Output.Kind != MedVar::Temp ||
          Op.Inputs[0].Kind != MedVar::Reg || !Op.Inputs[1].isConst() ||
          !Op.Inputs[1].ConstVal || Op.Inputs[0].Size > TRI.PointerSize ||
          !llvm::is_contained(Registers, Op.Inputs[0].RegOff) ||
          medReadsInputsWhole(Op))
        continue;
      Slices.push_back(&Op);
    }
  }
  if (Slices.empty())
    return false;
  MedByteDemand Demand(TRI, false);
  Demand.reserve(Count);
  for (const auto &Block : Func.Blocks) {
    // Implicit register consumers need every physical value still live
    // across the boundary. A partial write does not kill its wider view.
    llvm::SmallDenseSet<uint64_t, 16> Killed;
    const auto Observe = [&](const MedVar &Value) {
      if (Value.Kind != MedVar::Reg || !Value.Size)
        return;
      const auto [Reg, Width] = TRI.findWideReg(Value.RegOff, Value.Size);
      if (!Killed.contains(Reg))
        Demand.need(Value, medBytesOf(Value));
      if (Value.RegOff == Reg && Value.Size == Width)
        Killed.insert(Reg);
    };
    for (const auto &Op : llvm::reverse(Block.Ops)) {
      Demand.define(Op);
      Observe(Op.Output);
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC)
        Killed.clear();
    }
    for (const auto &Phi : Block.Phis) {
      Demand.define(Phi);
      Observe(Phi.Output);
    }
  }
  Demand.settle();
  bool Changed = false;
  for (MedOp *Slice : Slices) {
    const auto Zero = Slice->Opcode == NdOp::INT_AND
                          ? Demand.zeroBytes(Slice->Inputs[1])
                          : MedByteMask(0);
    if (Demand.bytesRead(Slice->Output) & ~Zero)
      continue;
    Slice->Opcode = NdOp::COPY;
    Slice->NumInputs = 1;
    Slice->Inputs[0] = MedVar::makeConst(0, Slice->Output.Size,
                                         ConstantAddressProvenance::Scalar);
    Changed = true;
  }
  return Changed;
}

//===----------------------------------------------------------------------===//
// Runtime routines one intrinsic models
//===----------------------------------------------------------------------===//

std::map<va_t, Intrinsic> runtimeRoutineCallsOf(const BinaryImage &Img,
                                                Arch TargetArch) {
  std::map<va_t, Intrinsic> Calls;
  for (const auto &[Addr, Name] : Img.getImportAddressNames())
    if (const std::optional<Intrinsic> Id =
            runtimeRoutineIntrinsic(TargetArch, Name))
      Calls.emplace(Addr, *Id);
  // A static image defines the routine itself, at any address: an object's
  // first function starts at 0.
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && !Sym.IsSection)
      if (const std::optional<Intrinsic> Id =
              runtimeRoutineIntrinsic(TargetArch, Sym.Name))
        Calls.emplace(Sym.Addr, *Id);
  return Calls;
}

void LowToMedConverter::liftRuntimeRoutineCalls(MedFunc &Func) {
  if (!Image)
    return;
  if (!SharedRuntimeRoutineCalls && !RuntimeRoutineCalls)
    RuntimeRoutineCalls = runtimeRoutineCallsOf(*Image, TargetArch);
  const std::map<va_t, Intrinsic> &Calls = SharedRuntimeRoutineCalls
                                               ? *SharedRuntimeRoutineCalls
                                               : *RuntimeRoutineCalls;
  if (Calls.empty())
    return;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops) {
      if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
          !Op.Inputs[0].isConst() || Op.Output.Kind != MedVar::Reg)
        continue;
      const auto It = Calls.find(Op.Inputs[0].ConstVal);
      if (It == Calls.end())
        continue;
      MedOp Read;
      Read.Opcode = NdOp::INTRINSIC;
      Read.Addr = Op.Addr;
      Read.OriginSeq = Op.OriginSeq;
      Read.Output = Op.Output;
      Read.addInput(MedVar::makeConst(static_cast<uint64_t>(It->second), 2));
      Op = std::move(Read);
    }
}

void LowToMedConverter::modelArmDivModCalls(MedFunc &Func) {
  if (!Image || TargetArch != Arch::ARM)
    return;
  if (!ArmDivModCalls) {
    ArmDivModCalls.emplace();
    const auto Record = [&](va_t Addr, llvm::StringRef Name) {
      if (Name == "__aeabi_idivmod" || Name == "__aeabi_uidivmod")
        ArmDivModCalls->try_emplace(Addr, false);
      else if (Name == "__aeabi_ldivmod" || Name == "__aeabi_uldivmod")
        ArmDivModCalls->try_emplace(Addr, true);
    };
    for (const auto &[Addr, Name] : Image->getImportAddressNames())
      Record(Addr, Name);
    for (const Symbol &Sym : Image->Symbols)
      if (Sym.IsFunc && !Sym.IsSection)
        Record(Sym.Addr, Sym.Name);
  }
  if (ArmDivModCalls->empty())
    return;
  const auto &TRI = getTargetRegInfo(TargetArch);
  const auto Word = static_cast<uint16_t>(TRI.PointerSize);
  const auto Register = [&](uint64_t Offset) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = TargetArch;
    V.RegOff = Offset;
    V.Size = Word;
    const auto Key = std::make_pair(Offset, Word);
    const auto Found = RegVarMap.find(Key);
    V.Id = Found != RegVarMap.end() ? Found->second
                                    : (RegVarMap[Key] = allocVarId());
    return V;
  };
  const auto Temp = [&]() {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = TargetArch;
    V.Id = allocVarId();
    V.Size = static_cast<uint16_t>(2 * Word);
    return V;
  };
  const auto Operation = [](NdOp Opcode, va_t Addr, const MedVar &Output,
                            std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Addr = Addr;
    Op.Output = Output;
    for (const MedVar &Input : Inputs)
      Op.addInput(Input);
    return Op;
  };
  // A double word's low word is in the first register of its pair on a
  // little-endian target, its high word there on a big-endian one.
  const bool LowFirst = TRI.integerReturnWordOffset(0) == 0;
  const auto Pair = [&](va_t Addr, const MedVar &Output, const MedVar &First,
                        const MedVar &Second) {
    return LowFirst ? Operation(NdOp::CONCAT, Addr, Output, {Second, First})
                    : Operation(NdOp::CONCAT, Addr, Output, {First, Second});
  };
  const auto Split = [&](va_t Addr, const MedVar &Result, const MedVar &First,
                         const MedVar &Second) {
    return std::array{
        Operation(
            NdOp::SUBBYTES, Addr, First,
            {Result, MedVar::makeConst(TRI.integerReturnWordOffset(0), Word)}),
        Operation(
            NdOp::SUBBYTES, Addr, Second,
            {Result, MedVar::makeConst(TRI.integerReturnWordOffset(1), Word)})};
  };
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      MedOp &Call = Block.Ops[I];
      if (Call.Opcode != NdOp::CALL || Call.NumInputs < 1 ||
          !Call.Inputs[0].isConst() || Call.Output.Kind != MedVar::Reg ||
          Call.Output.RegOff != TRI.IntReturnReg)
        continue;
      const auto Helper = ArmDivModCalls->find(Call.Inputs[0].ConstVal);
      if (Helper == ArmDivModCalls->end())
        continue;
      const va_t Addr = Call.Addr;
      const MedVar R0 = Register(TRI.IntParamRegs[0]),
                   R1 = Register(TRI.IntParamRegs[1]);
      if (!Helper->second) {
        // The ABI returns the quotient in R0 and the remainder in R1. Define
        // both before SSA so a join can take the remainder on just this edge.
        Call.Output = Temp();
        const auto Words = Split(Addr, Call.Output, R0, R1);
        Block.Ops.insert(Block.Ops.begin() + I + 1, Words.begin(), Words.end());
        I += Words.size();
        continue;
      }
      const MedVar R2 = Register(TRI.IntParamRegs[2]),
                   R3 = Register(TRI.IntParamRegs[3]);
      const MedVar Dividend = Temp(), Divisor = Temp(), Quotient = Temp(),
                   Product = Temp(), Remainder = Temp();
      const MedOp Before[] = {Pair(Addr, Dividend, R0, R1),
                              Pair(Addr, Divisor, R2, R3)};
      Call.Output = Quotient;
      const auto QuotientWords = Split(Addr, Quotient, R0, R1);
      const auto RemainderWords = Split(Addr, Remainder, R2, R3);
      const MedOp After[] = {
          QuotientWords[0],
          QuotientWords[1],
          Operation(NdOp::INT_MULT, Addr, Product, {Quotient, Divisor}),
          Operation(NdOp::INT_SUB, Addr, Remainder, {Dividend, Product}),
          RemainderWords[0],
          RemainderWords[1]};
      Block.Ops.insert(Block.Ops.begin() + I + 1, std::begin(After),
                       std::end(After));
      Block.Ops.insert(Block.Ops.begin() + I, std::begin(Before),
                       std::end(Before));
      I += std::size(Before) + std::size(After);
    }
}

//===----------------------------------------------------------------------===//
// Stack-probe (chkstk) call neutralization
//===----------------------------------------------------------------------===//

namespace {

/// The pointer slot the call at \p CI of \p Blk loads its destination
/// from, or the destination itself where the call names a constant.
std::optional<va_t> calledSlot(const MedBlock &Blk, size_t CI) {
  const MedOp &Op = Blk.Ops[CI];
  if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
      Op.NumInputs < 1)
    return std::nullopt;

  // Within-block backward def of a register/temp var, searching only the
  // ops BEFORE position \p Before.  Pre-SSA a register Id is shared by
  // every write (e.g. `adrp x16` then `ldr x16,[x16,#off]` both define
  // x16), so the search must start above each use site rather than always
  // above the call — otherwise resolving the load address's base would
  // re-find the load itself.  Returns {def, its index}.  A GOT-load target
  // chain lives entirely in its block, so the within-block scope is
  // sufficient and safe.
  auto findDefBefore = [&](const MedVar &V,
                           size_t Before) -> std::pair<const MedOp *, size_t> {
    if (!V.isConst())
      for (size_t J = Before; J-- > 0;) {
        const MedOp &O = Blk.Ops[J];
        if (O.Output.Size > 0 && O.Output.Kind == V.Kind && O.Output.Id == V.Id)
          return {&O, J};
      }
    return {nullptr, 0};
  };

  // Resolve a var to a constant address, threading copies/width casts and a
  // folded `GOT_base + slot_offset` add (mirrors the emitter's constAddr in
  // isStackProbeCall, but with the position-aware within-block def finder).
  std::function<bool(const MedVar &, uint64_t &, int, size_t)> constAddr =
      [&](const MedVar &V, uint64_t &Out, int Depth, size_t Before) -> bool {
    if (Depth >
        ::neverd::limits::ir::
            kLowToMedConverterNeutralizeStackProbeCallsConstAddrDepthLimit)
      return false;
    if (V.isConst()) {
      Out = V.ConstVal;
      return true;
    }
    auto [D, DIdx] = findDefBefore(V, Before);
    if (!D || D->NumInputs < 1)
      return false;
    switch (D->Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return constAddr(D->Inputs[0], Out, Depth + 1, DIdx);
    case NdOp::SUBBYTES:
      return D->NumInputs >= 2 && D->Inputs[1].isConst() &&
             D->Inputs[1].ConstVal == 0 &&
             constAddr(D->Inputs[0], Out, Depth + 1, DIdx);
    case NdOp::INT_ADD: {
      uint64_t A = 0, B = 0;
      if (D->NumInputs >= 2 && constAddr(D->Inputs[0], A, Depth + 1, DIdx) &&
          constAddr(D->Inputs[1], B, Depth + 1, DIdx)) {
        Out = A + B;
        return true;
      }
      return false;
    }
    default:
      return false;
    }
  };

  // The call target is `LOAD <slot>` (possibly threaded through copies); a
  // direct CALL to the routine's own address has no GOT indirection.
  uint64_t SlotAddr = 0;
  auto [D, DIdx] = findDefBefore(Op.Inputs[0], CI);
  for (int Guard = 0;
       D &&
       Guard <=
           ::neverd::limits::ir::
               kLowToMedLowToMedConverterNeutralizeStackProbeCallsGuardLimit;
       ++Guard) {
    if (D->Opcode == NdOp::COPY && D->NumInputs >= 1) {
      auto Next = findDefBefore(D->Inputs[0], DIdx);
      D = Next.first;
      DIdx = Next.second;
      continue;
    }
    if (D->Opcode == NdOp::LOAD && D->NumInputs >= 1 &&
        D->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        constAddr(D->Inputs[0], SlotAddr, 0, DIdx))
      return static_cast<va_t>(SlotAddr);
    break;
  }
  if (Op.Inputs[0].isConst())
    return static_cast<va_t>(Op.Inputs[0].ConstVal);
  return std::nullopt;
}

} // namespace

void LowToMedConverter::neutralizeStackProbeCalls(MedFunc &Func) {
  if (!StackProbeSlots || StackProbeSlots->empty())
    return;

  for (auto &Blk : Func.Blocks) {
    for (size_t CI = 0; CI < Blk.Ops.size(); ++CI) {
      MedOp &Op = Blk.Ops[CI];
      if (Op.Output.Size == 0)
        continue;
      const std::optional<va_t> Slot = calledSlot(Blk, CI);
      if (!Slot || !StackProbeSlots->count(*Slot))
        continue;

      // Neutralize: the probe preserves argument registers, so its modeled x0
      // definition is spurious.  Clearing the output stops buildSsa's liveness
      // from killing the live-in argument register; the emitter still elides
      // the call by its target (isStackProbeCall keys off the call target
      // operand).
      Op.Output = MedVar{};
      Op.Output.Id = -1;
      Op.Output.Size = 0;
      Op.PreservesCallerSaved = true;
    }
  }
}

void LowToMedConverter::refuseHybridVariadicCalls(const MedFunc &Func) {
  if (!Image || !Image->HybridMachine || Image->Arch != Arch::AArch64)
    return;
  // ARM64EC passes a variadic call's integer arguments in four registers
  // and the rest on the stack, x4 pointing at them and x5 giving their
  // bytes; the Windows ARM64 rules NeverD reads calls by pass eight.
  for (const auto &Blk : Func.Blocks)
    for (size_t CI = 0; CI < Blk.Ops.size(); ++CI) {
      const MedOp &Op = Blk.Ops[CI];
      if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
          Op.NumInputs < 1)
        continue;
      const HybridCodeRange *Range = nullptr;
      for (const HybridCodeRange &R : Image->HybridCodeRanges)
        if (Op.Addr >= R.Start && Op.Addr < R.End)
          Range = &R;
      if (!Range || Range->Kind != HybridCodeKind::Arm64EC)
        continue;
      std::string Callee;
      if (const std::optional<va_t> Slot = calledSlot(Blk, CI)) {
        if (const Import *Imp = Image->findImportAt(*Slot))
          Callee = Imp->Name;
        else if (Op.Inputs[0].isConst())
          Callee = Image->getFunctionNameAt(*Slot);
      }
      // The catalog the fast route reads callees by: a routine with a
      // count of fixed arguments before its variable ones.
      if (!Callee.empty() &&
          libc::varArgFixedCount(Callee, libc::libcVariantOf(*Image)) != 0)
        throw LowToMedConversionError(
            "the variadic call of " + Callee + " at 0x" +
            llvm::utohexstr(Op.Addr) +
            " passes its arguments as ARM64EC does: four registers, then "
            "the stack through x4, which NeverD does not read");
    }
}

void LowToMedConverter::removeHybridCallCheckerCalls(MedFunc &Func) {
  if (!Image || Image->HybridCallCheckers.empty() ||
      Image->Arch != Arch::AArch64)
    return;
  // ARM64EC code calls a checker the system fills with x11 naming the
  // destination: the checker gives back in x11 the address to call for it,
  // the destination or the thunk that calls it, and keeps the registers
  // that pass arguments. As a call it is nothing; the call of x11 after it
  // calls the destination.
  for (auto &Blk : Func.Blocks)
    for (size_t CI = 0; CI < Blk.Ops.size();) {
      const std::optional<va_t> Slot = calledSlot(Blk, CI);
      if (Slot && Image->hybridCallChecker(*Slot))
        Blk.Ops.erase(Blk.Ops.begin() + CI);
      else
        ++CI;
    }
}

namespace {
// Resolve the guards emitted by emitSgx before return discovery. Otherwise
// even a dead RDX arm is a read of a preceding call's second result. Use only
// the immediately preceding definition in this block: the ordinary post-SSA
// fold still handles more distant constants and dynamic leaves keep the tests.
void specializeSgxInputs(MedBlock &Block, const MedOp &Call, Intrinsic Id) {
  llvm::MutableArrayRef<MedOp> Ops(Block.Ops);
  size_t Start = Ops.size();
  while (Start && Ops[Start - 1].Addr == Call.Addr)
    --Start;
  if (!Start)
    return;
  auto Setup = Ops.take_front(Start);
  auto IsAx = [](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == x86reg::RAX && V.Size >= 4;
  };
  // MOV to EAX zero extends into RAX in long mode.
  const auto &Last = Setup.back();
  if (Last.Opcode == NdOp::INT_ZEXT && Last.NumInputs == 1 &&
      IsAx(Last.Output) && IsAx(Last.Inputs[0]))
    Setup = Setup.drop_back();
  if (Setup.empty())
    return;
  const auto &Def = Setup.back();
  if (Def.Opcode != NdOp::COPY || !IsAx(Def.Output) || Def.NumInputs != 1 ||
      !Def.Inputs[0].isConst())
    return;
  const uint32_t Leaf = Def.Inputs[0].ConstVal;
  if (Leaf >= X86SgxLeafMaskBits)
    return;
  const auto &Masks = Id == Intrinsic::X86Enclv ? X86EnclvInputLeafMasks
                                                : X86EnclsInputLeafMasks;
  for (auto &Guard : Ops.drop_front(Start)) {
    if (Guard.Opcode != NdOp::SELECT || Guard.Output.Kind != MedVar::Temp ||
        Guard.NumInputs != 3 || !Guard.Inputs[2].isConst() ||
        Guard.Inputs[2].ConstVal)
      continue;
    for (unsigned I = 0; I < Masks.size(); ++I)
      if (!(Masks[I] & (uint32_t{1} << Leaf)) &&
          Call.Inputs[2 + I].Kind == MedVar::Temp &&
          Call.Inputs[2 + I].Id == Guard.Output.Id)
        Guard.Inputs[1] = Guard.Inputs[2];
  }
}

// The argument plan alone doesn't say how much of AX the declaration
// returns. Keep a known int result the same width at both ends of a
// linked amd64 call, including a tail transfer to a method.
bool linkedEAXResult(Arch A, const X86LinuxCall &ABI) {
  return A == Arch::X64 && ABI.BindDefinition && ABI.Result == x86reg::RAX &&
         ABI.ResultBytes == 4 && !ABI.Preserved;
}

// A cold continuation can start with JNE on the same comparison that
// entered it via JBE. The unsigned bound does not imply equality. Recover
// ZF only from an adjacent CMP of the live accumulator, with no other
// edge to the conditional branch or the continuation.
void bindColdEntryComparison(MedFunc &Func, const BinaryImage &Image) {
  if (Func.Blocks.empty() || Func.SourceTypeHint ||
      Func.SourceParametersBound || Func.StackArgumentsOnly ||
      !Func.IntegerArgumentRegisters.empty())
    return;
  auto &First = Func.Blocks.front();
  if (First.StartAddr != Func.Entry || !First.Preds.empty() ||
      !First.ExceptionalPreds.empty() || First.Ops.size() < 2)
    return;
  auto &Branch = First.Ops.back();
  auto &Not = First.Ops[First.Ops.size() - 2];
  if (Branch.Addr != Func.Entry || Branch.Opcode != NdOp::COND_BR ||
      Branch.NumInputs != 2 || Not.Addr != Func.Entry ||
      Not.Opcode != NdOp::BOOL_NOT || Not.NumInputs != 1 ||
      Branch.Inputs[1] != Not.Output || Not.Inputs[0].Kind != MedVar::Flag ||
      Not.Inputs[0].RegOff != x86reg::ZF || Not.Inputs[0].SSAVer)
    return;
  const auto *Part = x86LinuxColdPart(Image, Func.Entry);
  if (!Part || Part->ParentSize > limits::ir::kSourceFrameAnalysisRemaining ||
      Part->Size > limits::ir::kSourceFrameAnalysisRemaining - Part->ParentSize)
    return;
  const auto Word = Image.getPointerSize();
  const MedVar *Accumulator = nullptr;
  for (const auto &Op : llvm::ArrayRef(First.Ops).drop_back(2)) {
    if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 || Op.Output.SSAVer)
      return;
    // MedSSA seeds DF with zero rather than a self-copy when a later
    // string instruction needs the direction flag.
    if (Op.Output.Kind == MedVar::Flag && Op.Output.RegOff == x86reg::DF &&
        Op.Inputs[0].isConst() && !Op.Inputs[0].ConstVal)
      continue;
    if (Op.Output != Op.Inputs[0])
      return;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == x86reg::RAX &&
        Op.Output.Size == Word)
      Accumulator = &Op.Output;
  }
  if (!Accumulator)
    return;

  Decoder Dec;
  if (!Dec.init(Image.Arch))
    return;
  std::optional<va_t> Edge;
  uint64_t Limit = 0;
  llvm::SmallDenseSet<va_t, 16> Targets;
  for (const va_t Start : {Part->Parent, Func.Entry}) {
    const auto Size = Start == Func.Entry ? Part->Size : Part->ParentSize;
    const auto *Bytes = Image.readVA(Start, Size);
    if (!Bytes || Image.hasBytePatchIn(Start, Size))
      return;
    std::optional<uint64_t> Compare;
    for (uint64_t At = 0; At < Size;) {
      const va_t PC = Start + At;
      DecodedInsn I;
      if (!Dec.decodeOne(Bytes + At, Size - At, PC, I))
        return;
      At += I.Size;
      const auto &X = I.Raw->detail->x86;
      const auto &A = X.operands[0], &B = X.operands[1];
      const bool Jump = cs_insn_group(Dec.getHandle(), I.Raw, CS_GRP_JUMP);
      if (Jump || I.Id == X86_INS_CALL) {
        if (X.op_count != 1 || A.type != X86_OP_IMM)
          return;
        const va_t Target = Word == 8 ? va_t(A.imm) : uint32_t(A.imm);
        if (Target == Func.Entry) {
          if (Edge || !Compare || I.Id != X86_INS_JBE || Start != Part->Parent)
            return;
          Edge = PC;
          Limit = *Compare;
        }
        Targets.insert(Target);
      }
      if (Start == Part->Parent && Start + At == Func.Entry &&
          I.Id != X86_INS_RET && I.Id != X86_INS_JMP)
        return;
      Compare.reset();
      if (I.Id == X86_INS_CMP && X.op_count == 2 && A.type == X86_OP_REG &&
          A.reg == (Word == 8 ? X86_REG_RAX : X86_REG_EAX) &&
          B.type == X86_OP_IMM)
        Compare = Word == 8 ? uint64_t(B.imm) : uint32_t(B.imm);
    }
  }
  if (!Edge || Targets.contains(*Edge))
    return;
  for (const auto &J : Image.X86LinuxSites->Jumps)
    if (J.Target == Func.Entry || J.Target == *Edge || J.Site == *Edge)
      return;
  Not.Opcode = NdOp::INT_NOTEQUAL;
  Not.Inputs[0] = *Accumulator;
  Not.addInput(
      MedVar::makeConst(Limit, Word, ConstantAddressProvenance::Scalar));

  // An independently selected continuation takes the compared word as
  // input. i386 regparm already starts with AX. In a 64-bit C prologue,
  // even materializing stacked parameters can reuse RAX before the first
  // inline asm. Bind the live word before argument and stack recovery.
  if (Image.Arch == Arch::X64) {
    const auto Layout =
        getTargetRegInfo(Image.Arch).integerArgumentLayout(BinaryFormat::ELF);
    Func.IntegerArgumentRegisters.push_back(x86reg::RAX);
    Func.IntegerArgumentRegisters.insert(Func.IntegerArgumentRegisters.end(),
                                         Layout.Registers.begin(),
                                         Layout.Registers.end());
  }
}

// A separately selected cold part can jump back into the parent's
// list loop without executing its initializer. Only transfer address
// identity to the comparison in the actual parent. Require a preserved
// register seeded with that object and a flat dereference of it before
// the first split. Never substitute the seed for the incoming register.
bool inheritedHead(const BinaryImage &Image,
                   const X86LinuxPatchSites::ColdPart &Part,
                   const MedVar &Cursor, va_t Address) {
  if (Part.ParentSize > limits::ir::kSourceFrameAnalysisRemaining ||
      Cursor.Kind != MedVar::Reg ||
      !getTargetRegInfo(Image.Arch)
           .isCallPreserved(Cursor.RegOff, 8, Image.abiFormat()))
    return false;
  const auto *Bytes = Image.readVA(Part.Parent, Part.ParentSize);
  Decoder Dec;
  if (!Bytes || !Dec.init(Image.Arch))
    return false;
  x86_reg Seed = X86_REG_INVALID;
  for (uint64_t At = 0; At < Part.ParentSize;) {
    DecodedInsn I;
    if (!Dec.decodeOne(Bytes + At, Part.ParentSize - At, Part.Parent + At, I))
      return false;
    At += I.Size;
    const auto &X = I.Raw->detail->x86;
    const auto &Dst = X.operands[0], &Src = X.operands[1];
    if (I.Id == X86_INS_ENDBR64 || I.Id == X86_INS_NOP ||
        I.Id == X86_INS_PUSH ||
        (I.Id == X86_INS_CALL && Dst.type == X86_OP_IMM))
      continue;
    if ((I.Id != X86_INS_MOV && I.Id != X86_INS_MOVABS && I.Id != X86_INS_XOR &&
         I.Id != X86_INS_SUB) ||
        X.op_count != 2)
      return false;
    const bool Move = I.Id == X86_INS_MOV || I.Id == X86_INS_MOVABS;
    if (Move && Seed != X86_REG_INVALID && Src.type == X86_OP_MEM &&
        Src.size == 8 && Src.mem.base == Seed &&
        Src.mem.segment == X86_REG_INVALID &&
        Src.mem.index == X86_REG_INVALID && !Src.mem.disp)
      return true;
    if (Dst.type == X86_OP_REG &&
        mapCapstoneReg(Dst.reg).Offset == Cursor.RegOff) {
      if (!Move || Dst.size != 8 || Src.type != X86_OP_IMM ||
          va_t(Src.imm) != Address)
        return false;
      Seed = Dst.reg;
    }
  }
  return false;
}

MedOp *localDefinition(MedBlock &B, const MedVar &V) {
  if (V.isConst())
    return nullptr;
  for (auto &Op : llvm::reverse(B.Ops))
    if (!Op.Dead && Op.Output.Size == V.Size && Op.Output == V)
      return &Op;
  return nullptr;
}

// A field loop may use LEA for buffer+i but ADD for object+i. The latter
// immediate is a number until the reverse, whole-object copy identifies
// both bases. Do not give a numeric offset or a different SSA index this
// provenance just because the immediate falls in an image segment.
void bindLinkedFieldCopies(MedFunc &Func, const BinaryImage &Image) {
  if (Func.SkippedSSA || !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      Image.functionHasBytePatch(Func.Entry))
    return;
  const auto Word = Image.getPointerSize();
  const auto Copy = [&](const MedBlock &B) -> const MedOp * {
    const MedOp *Found = nullptr;
    for (const auto &Op : B.Ops) {
      if (Op.Dead || Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
          !Op.Inputs[0].isConst() ||
          Op.Inputs[0].ConstVal != unsigned(Intrinsic::X86RepMovsState))
        continue;
      const auto C = x86RepControl(Intrinsic::X86RepMovsState, Image.Arch,
                                   Op.Inputs[5].ConstVal);
      if (Found || !C || C->Segment || C->AddressBytes != Word ||
          !Op.Inputs[4].isConst() ||
          ((Op.Inputs[4].ConstVal >> X86RepDirectionShift) & 1))
        return nullptr;
      Found = &Op;
    }
    return Found;
  };
  const auto Object = [&](va_t Base, uint64_t Size) {
    const auto *S = Image.findSymbolAt(Base);
    const auto *Section = Image.getSectionFor(Base);
    return Section && Section->isReadable() &&
           Size <= Section->Size - (Base - Section->VA) && S &&
           S->Size == Size && !S->IsFunc && !S->IsSection &&
           S->Origin == NameOrigin::Stated && !S->IsBoundaryGuess &&
           Image.isDataAddress(Base) && !isLinkedPerCpuOffset(Image, Base);
  };
  for (auto &Loop : Func.Blocks) {
    if (Loop.Succs.size() != 2 || !llvm::is_contained(Loop.Succs, Loop.Id))
      continue;
    const auto *Field = Copy(Loop);
    if (!Field || Field->Inputs[3].isConst())
      continue;
    auto &Exit =
        Func.Blocks[Loop.Succs.front() == Loop.Id ? Loop.Succs.back()
                                                  : Loop.Succs.front()];
    if (Exit.Preds.size() != 1)
      continue;
    const auto *Back = Copy(Exit);
    if (!Back || !Back->Inputs[1].isConst() || !Back->Inputs[2].isConst() ||
        !Back->Inputs[3].isConst())
      continue;
    auto *Src = localDefinition(Loop, Field->Inputs[1]);
    auto *Dst = localDefinition(Loop, Field->Inputs[2]);
    // i386 LEA goes through a zero-extended effective address and then
    // selects its low word. Only peel the exact, lossless round trip.
    if (Word == 4 && Dst && Dst->Opcode == NdOp::SUBBYTES &&
        Dst->Inputs[1].isConst() && !Dst->Inputs[1].ConstVal) {
      auto *Z = localDefinition(Loop, Dst->Inputs[0]);
      if (Z && Z->Opcode == NdOp::INT_ZEXT && Z->Inputs[0].Size == Word)
        Dst = localDefinition(Loop, Z->Inputs[0]);
    }
    if (!Src || !Dst || Src->Opcode != NdOp::INT_ADD ||
        Dst->Opcode != NdOp::INT_ADD || Src->Inputs[0].isConst() ||
        Src->Inputs[0].Id < 0 || Src->Inputs[0] != Dst->Inputs[0])
      continue;
    auto &Base = Src->Inputs[1];
    const auto &Buffer = Dst->Inputs[1];
    if (!Base.isConst() ||
        Base.Provenance != ConstantAddressProvenance::Scalar ||
        !Buffer.isConst() ||
        Buffer.Provenance != ConstantAddressProvenance::DataAddress ||
        Base.ConstVal == Buffer.ConstVal ||
        Back->Inputs[1].ConstVal != Buffer.ConstVal ||
        Back->Inputs[2].ConstVal != Base.ConstVal)
      continue;
    const auto Control = *x86RepControl(Intrinsic::X86RepMovsState, Image.Arch,
                                        Back->Inputs[5].ConstVal);
    const auto Count = Back->Inputs[3].ConstVal;
    if (!Count || Count > UINT64_MAX / Control.ElementBytes)
      continue;
    const auto Size = Count * Control.ElementBytes;
    if (Object(Base.ConstVal, Size) && Object(Buffer.ConstVal, Size))
      Base.Provenance = ConstantAddressProvenance::DataAddress;
  }
}

// list_for_each_entry can compare a container pointer against head -
// offsetof(member). That number is not an address of the preceding global.
// Prove both the initial link and the recurrence, then compare the link
// itself to the head at the native width, leaving all other uses alone.
void bindContainerHead(MedFunc &F, MedBlock &B, MedOp &Test,
                       const BinaryImage &Image, unsigned Word,
                       llvm::function_ref<int()> NewId) {
  if (B.Preds.size() != 2 || !B.ExceptionalPreds.empty() || B.Phis.empty())
    return;
  const auto &Cursor = Test.Inputs[0];
  const auto It = llvm::find_if(
      B.Phis, [&](const PhiNode &Phi) { return Phi.Output == Cursor; });
  if (It == B.Phis.end() || It->ExceptionalEntry || It->Output.Size != Word ||
      It->Args.size() != 2 || It->Args[0].first == It->Args[1].first)
    return;
  const auto Limit = Test.Inputs[1].ConstVal;
  const auto Mask = llvm::maskTrailingOnes<uint64_t>(8 * Word);
  va_t Head = InvalidVA;
  uint64_t Step = 0;
  bool Back = false;
  for (const auto &[Id, V] : It->Args) {
    if (!llvm::is_contained(B.Preds, Id) || size_t(Id) >= F.Blocks.size() ||
        F.Blocks[Id].Id != Id || V.Size != Word)
      return;
    auto &Pred = F.Blocks[Id];
    const auto Def = [&](const MedVar &Arg) {
      return localDefinition(Pred, Arg);
    };
    const MedOp *Adjust = Def(V);
    if (Adjust && Adjust->Opcode == NdOp::COPY &&
        Adjust->Inputs[0].Size == Word)
      Adjust = Def(Adjust->Inputs[0]);
    // i386 LEA selects the low word of a zero-extended effective address.
    if (Word == 4 && Adjust && Adjust->Opcode == NdOp::SUBBYTES &&
        Adjust->Inputs[1].isConst() && !Adjust->Inputs[1].ConstVal) {
      auto *Z = Def(Adjust->Inputs[0]);
      if (Z && Z->Opcode == NdOp::INT_ZEXT && Z->Inputs[0].Size == Word)
        Adjust = Def(Z->Inputs[0]);
    }
    if (!Adjust ||
        (Adjust->Opcode != NdOp::INT_SUB && Adjust->Opcode != NdOp::INT_ADD) ||
        Adjust->Inputs[0].Size != Word || !Adjust->Inputs[1].isConst() ||
        Adjust->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
      return;
    auto Delta = Adjust->Inputs[1].ConstVal;
    if (Adjust->Opcode == NdOp::INT_ADD)
      Delta = -Delta;
    Delta &= Mask;
    if (!Delta || (Step && Step != Delta))
      return;
    Step = Delta;
    const auto *Load = Def(Adjust->Inputs[0]);
    if (!Load || Load->Opcode != NdOp::LOAD || Load->NumInputs != 1 ||
        Load->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return;
    const auto &Address = Load->Inputs[0];
    if (Address.isConst()) {
      Head = Address.ConstVal;
      continue;
    }
    const auto *Field = Def(Address);
    // A RIP-relative memory operand can retain a separate address copy.
    if (Field && Field->Opcode == NdOp::COPY && Field->Inputs[0].isConst() &&
        Field->Inputs[0].Size == Word &&
        isExactAddressProvenance(Field->Inputs[0].Provenance)) {
      Head = Field->Inputs[0].ConstVal;
      continue;
    }
    if (Word == 4 && Field && Field->Opcode == NdOp::INT_ZEXT)
      Field = Def(Field->Inputs[0]);
    if (!Field || Field->Opcode != NdOp::INT_ADD ||
        Field->Inputs[0] != Cursor || Field->Inputs[0].Size != Word ||
        !Field->Inputs[1].isConst() ||
        Field->Inputs[1].Provenance != ConstantAddressProvenance::Scalar ||
        Field->Inputs[1].ConstVal != Step)
      return;
    Back = true;
  }
  if (!Back || Head == InvalidVA || Head < Step || Limit != Head - Step ||
      !isX86LinuxCircularListHead(Image, Head))
    return;
  MedOp Link;
  Link.Addr = Test.Addr;
  Link.Opcode = NdOp::INT_ADD;
  Link.Output.Kind = MedVar::Temp;
  Link.Output.TheArch = Image.Arch;
  Link.Output.Id = NewId();
  Link.Output.Size = Word;
  Link.addInput(Cursor);
  Link.addInput(
      MedVar::makeConst(Step, Word, ConstantAddressProvenance::Scalar));
  Test.Inputs[0] = Link.Output;
  Test.Inputs[1] =
      MedVar::makeConst(Head, Word, ConstantAddressProvenance::DataAddress);
  B.Ops.insert(B.Ops.begin() + (&Test - B.Ops.data()), std::move(Link));
}

// An inlined tick-device lookup compares the device pointer against the
// broadcast device. Only the equality edge calls the broadcast getter.
// A coincident integer in the same function is still an integer.
bool selectsBroadcastDevice(const BinaryImage &Image, const MedFunc &F,
                            const MedBlock &B, const MedOp &Test) {
  const auto Address = Test.Inputs[1].ConstVal;
  if (Image.Arch != Arch::X86 || !Image.LoadsAtLinkAddress ||
      Image.IsRelocatable || B.Succs.size() != 2 ||
      !Image.isDataAddress(Address))
    return false;
  const auto *S = Image.findSymbolAt(Address);
  if (!S || S->Name != "tick_bc_dev" || S->Origin != NameOrigin::Stated ||
      S->IsBoundaryGuess || S->IsFunc || S->IsSection || !S->Size)
    return false;
  const auto &Target = B.Ops.back().Inputs[0];
  if (!Target.isConst())
    return false;
  for (int Id : B.Succs) {
    if (size_t(Id) >= F.Blocks.size() || F.Blocks[Id].Id != Id)
      return false;
    const auto &Next = F.Blocks[Id];
    if ((Next.StartAddr == Target.ConstVal) != (Test.Opcode == NdOp::INT_EQUAL))
      continue;
    for (const auto &Op : Next.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::INDIR_CALL)
        return false;
      if (Op.Opcode == NdOp::CALL)
        return !Op.SourceCallHint && Op.NumInputs && Op.Inputs[0].isConst() &&
               Image.statedFunctionNameAt(Op.Inputs[0].ConstVal) ==
                   "tick_get_broadcast_device";
    }
  }
  return false;
}

// On i386 a nonzero per-CPU template is a linked address. In
// &per_cpu(object, cpu), only the template moves, not the word read from
// __per_cpu_offset[cpu]. Match the local SSA chain, not an immediate range.
void bindIndexedPerCpuBase(MedBlock &B, const BinaryImage &Image) {
  for (size_t I = 4; I < B.Ops.size(); ++I) {
    auto &Add = B.Ops[I];
    if (Add.Dead || Add.Opcode != NdOp::INT_ADD || Add.Output.Size != 4 ||
        Add.NumInputs != 2)
      continue;
    const unsigned Index = Add.Inputs[0].isConst() ? 0 : 1;
    auto &Base = Add.Inputs[Index];
    if (!Base.isConst() || Base.Size != 4 ||
        Base.Provenance != ConstantAddressProvenance::Scalar)
      continue;
    const auto &Load = B.Ops[I - 1], &Ext = B.Ops[I - 2], &Slot = B.Ops[I - 3];
    if (Load.Dead || Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
        Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Load.Output.Size != 4 || Load.Output != Add.Inputs[1 - Index] ||
        Ext.Dead || Ext.Opcode != NdOp::INT_ZEXT || Ext.NumInputs != 1 ||
        Ext.Output != Load.Inputs[0] || Slot.Dead ||
        Slot.Opcode != NdOp::INT_ADD || Slot.NumInputs != 2 ||
        Slot.Output.Size != 4 || Slot.Output != Ext.Inputs[0])
      continue;
    const auto &Scale = B.Ops[I - 4];
    if (Scale.Dead || Scale.Opcode != NdOp::INT_MULT || Scale.NumInputs != 2 ||
        Scale.Output != Slot.Inputs[0] || Scale.Output.Size != 4 ||
        !Scale.Inputs[1].isConst() || Scale.Inputs[1].ConstVal != 4)
      continue;
    const auto &Table = Slot.Inputs[1];
    if (!Table.isConst() || Table.Size != 4 ||
        Table.Provenance != ConstantAddressProvenance::DataAddress ||
        Slot.Inputs[0].isConst())
      continue;
    const auto *Area = Image.getSectionFor(Base.ConstVal);
    if (!Area || !Area->VA || Area->Name != ".data..percpu" ||
        !Area->isWritable() || Area->isExecutable())
      continue;
    const auto *Offsets = Image.findSymbolAt(Table.ConstVal);
    const auto *Object = Image.findSymbolAt(Base.ConstVal);
    auto Stated = [](const Symbol *S) {
      return S && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
             S->Size && S->Origin == NameOrigin::Stated;
    };
    if (Stated(Offsets) && Offsets->Name == "__per_cpu_offset" &&
        Offsets->Size >= 4 && Offsets->Size % 4 == 0 && Stated(Object) &&
        Object->Size <= Area->Size - (Base.ConstVal - Area->VA) &&
        Image.isDataAddress(Base.ConstVal))
      Base.Provenance = ConstantAddressProvenance::DataAddress;
  }
}

// In a loop over adjacent arrays, the index may advance before the
// last access. The encoded displacement is then table - stride, often
// inside a different symbol. Recover table + old_index only when the
// feedback and exit test prove a complete walk of the stated object.
void bindAdvancedTableIndex(MedBlock &B, const MedOp &Test,
                            const BinaryImage &Image, unsigned Word) {
  const auto &Target = B.Ops.back().Inputs[0];
  if (Test.Opcode != NdOp::INT_NOTEQUAL || !Target.isConst() ||
      Target.ConstVal != B.StartAddr || B.Preds.size() != 2 ||
      !B.ExceptionalPreds.empty() || !Image.LoadsAtLinkAddress ||
      Image.IsRelocatable)
    return;
  const auto &Next = Test.Inputs[0];
  const auto *Add = localDefinition(B, Next);
  if (!Add || Add->Opcode != NdOp::INT_ADD || !Add->Inputs[1].isConst() ||
      Add->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
    return;
  const auto &Index = Add->Inputs[0];
  const auto Step = Add->Inputs[1].ConstVal;
  const auto Limit = Test.Inputs[1].ConstVal;
  if (Index.Size != Word || !Step || Step >= Limit || Limit % Step)
    return;
  auto Phi = llvm::find_if(B.Phis,
                           [&](const PhiNode &P) { return P.Output == Index; });
  if (Phi == B.Phis.end() || Phi->ExceptionalEntry || Phi->Args.size() != 2)
    return;
  const auto Back = Phi->Args[0].first == B.Id ? 0 : 1;
  const auto &[From, Seed] = Phi->Args[1 - Back];
  if (Phi->Args[Back].first != B.Id || Phi->Args[Back].second != Next ||
      From == B.Id || !Seed.isConst() || Seed.ConstVal)
    return;

  for (size_t I = 1; I < B.Ops.size(); ++I) {
    const auto &Read = B.Ops[I];
    if (Read.Dead || Read.Opcode != NdOp::LOAD || Read.Output.Size > Step ||
        Read.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      continue;
    size_t J = I - 1;
    const MedVar *Address = &Read.Inputs[0];
    const auto &Ext = B.Ops[J];
    if (Word == 4 && J && Ext.Opcode == NdOp::INT_ZEXT &&
        Ext.Output == *Address && Ext.Addr == Read.Addr) {
      Address = &Ext.Inputs[0];
      --J;
    }
    auto &Sum = B.Ops[J];
    if (Sum.Dead || Sum.Addr != Read.Addr || Sum.Opcode != NdOp::INT_ADD ||
        Sum.Output.Size != Word || Sum.Output != *Address ||
        Sum.Inputs[0] != Next)
      continue;
    auto &Base = Sum.Inputs[1];
    if (!Base.isConst() || Base.Size != Word ||
        Base.Provenance != ConstantAddressProvenance::DataAddress ||
        Base.AddressOwnerVA != InvalidVA || Step > InvalidVA - Base.ConstVal)
      continue;
    const auto Start = Base.ConstVal + Step;
    if (!Image.isDataAddress(Start))
      continue;
    const auto *S = Image.findSymbolAt(Start);
    if (S && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
        S->Origin == NameOrigin::Stated && S->Size == Limit &&
        !isLinkedPerCpuOffset(Image, Start)) {
      Sum.Inputs[0] = Index;
      Base.ConstVal = Start;
    }
  }
}

void bindComparedHead(MedFunc &F, MedBlock &B, const BinaryImage &Image,
                      unsigned Word, llvm::function_ref<int()> NewId) {
  if (B.Ops.empty() || B.Ops.back().Opcode != NdOp::COND_BR ||
      B.Ops.back().NumInputs != 2)
    return;
  const auto Def = [&](const MedVar &V) { return localDefinition(B, V); };
  auto *Test = Def(B.Ops.back().Inputs[1]);
  if (!Test ||
      (Test->Opcode != NdOp::INT_EQUAL && Test->Opcode != NdOp::INT_NOTEQUAL) ||
      Test->NumInputs != 2 || Test->Inputs[0].Size != Word ||
      Test->Inputs[1].Size != Word || Test->Inputs[0].isConst())
    return;
  auto &Limit = Test->Inputs[1];
  if (Limit.isConst()) {
    if (Limit.Provenance != ConstantAddressProvenance::Scalar)
      return;
    if (selectsBroadcastDevice(Image, F, B, *Test)) {
      Limit.Provenance = ConstantAddressProvenance::DataAddress;
      return;
    }
    bindAdvancedTableIndex(B, *Test, Image, Word);
    if (!isX86LinuxCircularListHead(Image, Limit.ConstVal)) {
      bindContainerHead(F, B, *Test, Image, Word, NewId);
      return;
    }
    // list_empty compares the first link read from the head with the
    // head itself. A safe walker may instead prefetch through its cursor.
    // In both cases keep the mutable load and relocate only the sentinel.
    const auto &Cursor = Test->Inputs[0];
    bool Direct = true;
    for (const auto &Op : llvm::reverse(B.Ops)) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
          Op.Output.Size == Word &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const auto &Address = Op.Inputs[0];
        if (Address == Cursor ||
            (Direct && Op.Output == Cursor && Address.isConst() &&
             Address.ConstVal == Limit.ConstVal)) {
          Limit.Provenance = ConstantAddressProvenance::DataAddress;
          return;
        }
      }
      if (opcodeSupportsMemoryAddressSpace(Op.Opcode) ||
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC)
        Direct = false;
    }
    return;
  }
  if (Word != 8)
    return;

  // A compiler can form both (base + index) and (base + field + index)
  // independently and test whether the pointer read at the latter address
  // points to itself. The displacement of the LEA is already an address;
  // the ADD immediate is not. Prove the equality of the two addresses in
  // local SSA before extending the relocation to that single occurrence.
  auto *Read = Def(Test->Inputs[0]);
  auto *Head = Def(Test->Inputs[1]);
  if (Head && Head->Opcode == NdOp::LOAD)
    std::swap(Head, Read);
  if (!Read || Read->Opcode != NdOp::LOAD || Read->NumInputs != 1 ||
      Read->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return;
  const auto Add = [](const MedOp *Op) {
    return Op && Op->Opcode == NdOp::INT_ADD && Op->NumInputs == 2 &&
           !Op->Inputs[0].isConst() && Op->Inputs[0].Size == 8 &&
           Op->Inputs[1].isConst() && Op->Inputs[1].Size == 8;
  };
  if (!Add(Head) ||
      Head->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
    return;
  const auto *Field = Def(Read->Inputs[0]);
  if (!Add(Field) ||
      Field->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
    return;
  const auto *Base = Def(Field->Inputs[0]);
  if (!Add(Base) || Base->Inputs[0] != Head->Inputs[0] ||
      Base->Inputs[1].Provenance != ConstantAddressProvenance::DataAddress)
    return;
  const auto Start = Base->Inputs[1].ConstVal;
  auto &Address = Head->Inputs[1];
  if (Address.ConstVal <= Start ||
      Address.ConstVal - Start != Field->Inputs[1].ConstVal ||
      isLinkedPerCpuOffset(Image, Start))
    return;
  const auto *S = Image.findSymbolAt(Start);
  if (S && S->Origin == NameOrigin::Stated && !S->IsBoundaryGuess &&
      !S->IsFunc && !S->IsSection && S->Size >= 8 &&
      Address.ConstVal - Start <= S->Size - 8 &&
      Image.isDataAddress(Address.ConstVal))
    Address.Provenance = ConstantAddressProvenance::DataAddress;
}

// The x86 CMP immediate starts out as a number. For a two-way list
// walker, require both the same PHI seed and a flat word load through
// that very PHI before treating its equality test as a head address.
// No other occurrence of the number acquires this provenance.
void bindLinkedCursors(MedFunc &Func, const BinaryImage &Image,
                       llvm::function_ref<int()> NewId) {
  if (Image.functionHasBytePatch(Func.Entry))
    return;
  const auto Word = Image.getPointerSize();
  if (Word == 4) {
    for (auto &B : Func.Blocks) {
      if (Image.Arch == Arch::X86 && Image.LoadsAtLinkAddress &&
          !Image.IsRelocatable)
        bindIndexedPerCpuBase(B, Image);
      bindComparedHead(Func, B, Image, Word, NewId);
    }
    return;
  }
  using Key = std::pair<int, int>;
  struct Head {
    MedVar *Seed;
    const MedVar *Back;
    uint64_t Step = 0;
    uint64_t TableSize = 0;
    bool Loaded = false;
  };
  llvm::SmallDenseMap<Key, Head, 4> Candidates;
  for (auto &B : Func.Blocks) {
    bindComparedHead(Func, B, Image, Word, NewId);
    if (B.Preds.size() != 2)
      continue;
    for (auto &Phi : B.Phis) {
      if (Phi.Output.Size != 8 || Phi.ExceptionalEntry || Phi.Args.size() != 2)
        continue;
      auto &A = Phi.Args[0].second;
      auto &D = Phi.Args[1].second;
      if (A.isConst() == D.isConst())
        continue;
      auto &Seed = A.isConst() ? A : D;
      if (Seed.Size == 8 && Seed.ConstVal &&
          Seed.Provenance == ConstantAddressProvenance::Unknown)
        Candidates.try_emplace(Key{Phi.Output.Id, Phi.Output.SSAVer},
                               Head{&Seed, A.isConst() ? &D : &A});
    }
  }
  const auto *Part = x86LinuxColdPart(Image, Func.Entry);
  if (Candidates.empty() && !Part)
    return;
  const auto ObjectSize = [&](va_t Address, uint64_t Step) -> uint64_t {
    const auto *S = Image.findSymbolAt(Address);
    return S && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
                   S->Origin == NameOrigin::Stated && Step <= S->Size / 2 &&
                   !(S->Size % Step) && Image.isDataAddress(Address) &&
                   !isLinkedPerCpuOffset(Image, Address)
               ? S->Size
               : 0;
  };
  llvm::SmallVector<std::pair<Head *, MedVar *>, 2> Comparisons;
  // The table form loads through (cursor + stride) and feeds that
  // same address back to the PHI. The two ADDs need not share an SSA
  // result. Match the stride, not a single use of the literal.
  struct Advance {
    Head *H;
    uint64_t Offset;
  };
  llvm::SmallDenseMap<Key, Advance, 4> Addresses;
  llvm::SmallVector<Advance, 4> Reads;
  llvm::SmallVector<std::pair<Head *, MedVar *>, 2> Bounds;
  for (auto &B : Func.Blocks)
    for (auto [Index, Op] : llvm::enumerate(B.Ops)) {
      if (Op.Dead)
        continue;
      const bool Load = Op.Opcode == NdOp::LOAD;
      if (Op.Opcode == NdOp::INT_ADD && Op.Output.Size == 8 &&
          Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal) {
        const auto &Base = Op.Inputs[0];
        const auto It = Candidates.find({Base.Id, Base.SSAVer});
        if (It != Candidates.end()) {
          Head &H = It->second;
          const auto Step = Op.Inputs[1].ConstVal;
          if (Op.Output == *H.Back)
            H.Step = Step;
          Addresses.try_emplace(Key{Op.Output.Id, Op.Output.SSAVer},
                                Advance{&H, Step});
        }
        continue;
      }
      if (!Load && Op.Opcode != NdOp::INT_EQUAL &&
          Op.Opcode != NdOp::INT_NOTEQUAL) {
        // A SETcc may retain CMP as SUB followed by the same instruction's
        // zero test. A standalone arithmetic subtraction is not evidence.
        if (Op.Opcode != NdOp::INT_SUB || Op.Output.Kind != MedVar::Temp ||
            !Op.Inputs[1].isConst() || Index + 1 == B.Ops.size())
          continue;
        const auto &Test = B.Ops[Index + 1];
        if (Test.Dead || Test.Addr != Op.Addr ||
            (Test.Opcode != NdOp::INT_EQUAL &&
             Test.Opcode != NdOp::INT_NOTEQUAL) ||
            Test.Inputs[0] != Op.Output || !Test.Inputs[1].isConst() ||
            Test.Inputs[1].ConstVal)
          continue;
      }
      const unsigned Side = !Load && Op.Inputs[0].isConst();
      const auto &Cursor = Op.Inputs[Side];
      if (Cursor.isConst() || Cursor.Size != 8)
        continue;
      if (!Addresses.empty()) {
        auto J = Addresses.find({Cursor.Id, Cursor.SSAVer});
        if (J != Addresses.end()) {
          const auto [H, Step] = J->second;
          if (Load && Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
              Op.Output.Size <= Step)
            Reads.push_back(J->second);
          if (!Load && Cursor == *H->Back) {
            auto &Other = Op.Inputs[1 - Side];
            if (Other.isConst() && Other.Size == 8 &&
                Other.Provenance == ConstantAddressProvenance::Scalar)
              Bounds.emplace_back(H, &Other);
          }
        }
      }
      auto It = Candidates.find({Cursor.Id, Cursor.SSAVer});
      if (It == Candidates.end()) {
        if (Part && !Load && Op.Addr - Part->Parent < Part->ParentSize) {
          auto &Other = Op.Inputs[1 - Side];
          if (Other.isConst() && Other.Size == 8 &&
              Other.Provenance == ConstantAddressProvenance::Scalar &&
              ObjectSize(Other.ConstVal, 8) &&
              inheritedHead(Image, *Part, Cursor, Other.ConstVal))
            Other.Provenance = ConstantAddressProvenance::DataAddress;
        }
        continue;
      }
      auto &H = It->second;
      if (Load) {
        H.Loaded |= Op.Output.Size == 8 &&
                    Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
        continue;
      }
      auto &Other = Op.Inputs[1 - Side];
      if (Other.isConst() && Other.Size == 8 &&
          Other.Provenance == ConstantAddressProvenance::Scalar &&
          Other.ConstVal == H.Seed->ConstVal)
        Comparisons.emplace_back(&H, &Other);
    }
  for (const auto &[H, Other] : Comparisons)
    if (H->Loaded && ObjectSize(H->Seed->ConstVal, 8)) {
      H->Seed->Provenance = ConstantAddressProvenance::DataAddress;
      *Other = *H->Seed;
    }
  for (const auto &[H, Offset] : Reads)
    if (H->Step == Offset && !H->TableSize) {
      H->TableSize = ObjectSize(H->Seed->ConstVal, Offset);
      if (H->TableSize)
        H->Seed->Provenance = ConstantAddressProvenance::DataAddress;
    }
  // An equality test against a table element must move with its base.
  // Restrict it to the actual feedback value and an aligned element
  // strictly inside the same stated object, never an adjacent symbol.
  for (const auto &[H, Limit] : Bounds) {
    const auto Delta = Limit->ConstVal - H->Seed->ConstVal;
    if (Delta && Delta < H->TableSize && !(Delta % H->Step))
      Limit->Provenance = ConstantAddressProvenance::DataAddress;
  }
}

/// A LEA can initialize a loop cursor used through FS/GS. Unlike a direct
/// segmented operand, its displacement may already name a real ELF object.
/// Keep the original integer only for a per-CPU offset with no flat use.
void bindPerCpuOffsets(MedFunc &Func, const BinaryImage &Image) {
  if (Func.SkippedSSA || Image.functionHasBytePatch(Func.Entry))
    return;
  const auto *Area = Image.getSectionByName(".data..percpu");
  if (!Area || !Area->isWritable() || Area->isExecutable())
    return;
  struct Seed {
    const MedVar *Cursor;
    MedVar *Value;
  };
  llvm::SmallVector<Seed, 4> Seeds;
  const auto Check = [&](const MedVar &Cursor, MedVar &C) {
    if (C.isConst() && C.Provenance == ConstantAddressProvenance::DataAddress &&
        C.ConstVal >= Area->VA && C.ConstVal - Area->VA < Area->Size)
      Seeds.push_back({&Cursor, &C});
  };
  for (auto &B : Func.Blocks) {
    // Constant propagation can fold the entire LEA into an incoming arm.
    for (auto &Phi : B.Phis)
      for (auto &[Pred, Arg] : Phi.Args)
        Check(Phi.Output, Arg);
    for (auto &Op : B.Ops)
      if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 && !Op.Dead)
        Check(Op.Output, Op.Inputs[1]);
  }
  if (Seeds.empty())
    return;

  // Carry each of the two terminal use roles backwards at most once per
  // SSA value. A dead PHI at a loop exit alone is not a flat use.
  using Key = std::pair<int, int>;
  enum : unsigned { Offset = 1, Other = 2 };
  struct Node {
    const MedVar *Input = nullptr;
    const PhiNode *Phi = nullptr;
    unsigned Roles = 0;
  };
  llvm::DenseMap<Key, Node> Graph;
  llvm::SmallVector<Key, 32> Work;
  auto Id = [](const MedVar &V) { return Key{V.Id, V.SSAVer}; };
  auto Mark = [&](const MedVar &V, unsigned Role) {
    if (V.isConst() || V.Id < 0)
      return;
    auto &N = Graph[Id(V)];
    if (Role & ~N.Roles) {
      N.Roles |= Role;
      Work.push_back(Id(V));
    }
  };
  const auto Space = Image.Arch == Arch::X64 ? NdMemoryAddressSpace::X86GS
                                             : NdMemoryAddressSpace::X86FS;
  for (const auto &B : Func.Blocks) {
    for (const auto &Phi : B.Phis)
      Graph[Id(Phi.Output)].Phi = &Phi;
    for (const auto &Op : B.Ops) {
      if (Op.Dead || !Op.NumInputs)
        continue;
      if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
          (Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
           (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB ||
            (Op.Opcode == NdOp::SUBBYTES && !Op.Inputs[1].ConstVal)))) {
        Graph[Id(Op.Output)].Input = &Op.Inputs[0];
        continue;
      }
      const bool Segmented =
          Op.MemoryAddressSpace == Space &&
          (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Mark(Op.Inputs[I], Segmented && !I ? Offset : Other);
    }
  }
  while (!Work.empty()) {
    const Node N = Graph.lookup(Work.pop_back_val());
    if (N.Input)
      Mark(*N.Input, N.Roles);
    else if (N.Phi)
      for (const auto &[Pred, Arg] : N.Phi->Args)
        Mark(Arg, N.Roles);
  }
  for (auto [Cursor, Value] : Seeds)
    if (Graph.lookup(Id(*Cursor)).Roles == Offset) {
      Value->Provenance = ConstantAddressProvenance::Scalar;
      Value->AddressOwnerVA = InvalidVA;
    }
}

/// Linux x86 entry profiling can call a bare RET or a JMP to a RET. Prove
/// the effect from the mapped target, not its name: a patched hook or
/// even a RET with stack adjustment has a different contract. The call
/// itself, including its source identity, stays in both routes.
bool isReturningEntryProbe(const BinaryImage &Image, const LowOp &Low,
                           const MedOp &Med) {
  if (Low.Opcode != NdOp::CALL || Low.NumInputs != 1 ||
      !Low.Inputs[0].isConst() || Med.Opcode != NdOp::CALL ||
      Med.NumInputs != 1 || !Med.Inputs[0].isConst() ||
      Med.Inputs[0].ConstVal != Low.Inputs[0].Offset)
    return false;
  const va_t Target = Low.Inputs[0].Offset;
  return isX86LinuxPlainReturn(Image, Target);
}

/// A function whose first instruction is also a loop header enters a block
/// that has predecessors.  SSA can place no PHI for the machine-entry edge,
/// so the loop-carried value would be lost (`for (p = arg; ...; p = p->next)`
/// kept rereading `arg`).  Give the function an empty entry block that falls
/// into the header; every other block moves up one index, so the header
/// still directly follows the entry.
void splitEntryLoopHeader(MedFunc &Func) {
  if (Func.Blocks.empty())
    return;
  bool EntryHasPred = false;
  for (const MedBlock &Block : Func.Blocks) {
    for (int Succ : Block.Succs)
      EntryHasPred |= Succ == 0;
    for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
      EntryHasPred |= Edge.BlockId == 0;
  }
  if (!EntryHasPred)
    return;
  auto Shift = [](int &Id) {
    if (Id >= 0)
      ++Id;
  };
  for (MedBlock &Block : Func.Blocks) {
    Shift(Block.Id);
    for (int &Succ : Block.Succs)
      Shift(Succ);
    for (int &Pred : Block.Preds)
      Shift(Pred);
    for (ExceptionalEdge &Edge : Block.ExceptionalSuccs)
      Shift(Edge.BlockId);
    for (ExceptionalEdge &Edge : Block.ExceptionalPreds)
      Shift(Edge.BlockId);
  }
  Func.Blocks.front().Preds.push_back(0);
  Func.Blocks.front().Role = MedBlockRole::EntryLoopHeader;
  MedBlock Entry;
  Entry.Id = 0;
  Entry.Role = MedBlockRole::EntryPreheader;
  // The entry holds no instruction; an address would alias the header's
  // label and block lookups.
  Entry.StartAddr = InvalidVA;
  Entry.EndAddr = InvalidVA;
  Entry.Succs.push_back(1);
  Func.Blocks.insert(Func.Blocks.begin(), std::move(Entry));
  // A context begins at function entry, not on every visit to the machine
  // entry address. Move only its owned initializer; original instruction
  // effects stay in the loop header and run on every backedge.
  auto &Header = Func.Blocks[1].Ops;
  while (!Header.empty() && Header.front().Opcode == NdOp::INTRINSIC &&
         Header.front().NumInputs && Header.front().Inputs[0].isConst() &&
         Header.front().Inputs[0].ConstVal ==
             unsigned(Intrinsic::X87ContextBegin)) {
    Func.Blocks.front().Ops.push_back(std::move(Header.front()));
    // This is synthetic initialization, not an occurrence of the machine
    // loop header. Address-based HighIR loop recovery must not pull it back
    // into the repeated instruction region.
    Func.Blocks.front().Ops.back().Addr = InvalidVA;
    Header.erase(Header.begin());
  }
}

} // namespace

bool LowToMedConverter::bindFormattedCall(MedBlock &MB, MedOp &MOp,
                                          const LowOp &LOp) {
  if ((LOp.Opcode != NdOp::CALL && LOp.Opcode != NdOp::INDIR_CALL) ||
      MOp.NumInputs < 1)
    return false;
  const FormattedCall *Bound = nullptr;
  for (const auto *Calls : {OwnFormattedCalls, FormattedCalls})
    if (Calls && !Bound)
      if (const auto Call = Calls->find(LOp.Addr); Call != Calls->end())
        Bound = &Call->second;
  if (!Bound || Bound->Arguments.size() >
                    static_cast<size_t>(limits::kMaxBoundSourceCallArgs))
    return false;
  // Every argument the format names, in the source's order.  A floating one
  // is the low lane of its whole vector register, whose value every write
  // reaches.
  const uint16_t VectorBytes = getTargetRegInfo(TargetArch).FPABIRegWidth;
  MOp.NumInputs = 1;
  for (const FormattedCallArgument &Argument : Bound->Arguments) {
    if (Argument.Pointer)
      MOp.ExactPointerInputs |= uint64_t(1) << (MOp.NumInputs - 1);
    if (Argument.EntryStackOffset) {
      // A double in a stack word is that word's bits.
      if (Argument.Floating)
        MOp.ExactFloatInputs |= uint64_t(1) << (MOp.NumInputs - 1);
      MOp.addInput(loadCallStackArgument(MB, LOp, Argument.EntryStackOffset,
                                         Argument.Bytes, MOp.IsTailCall));
      continue;
    }
    if (!Argument.Floating) {
      MOp.addInput(
          ndVarToMedVar(NdVar::reg(Argument.Register, Argument.Bytes)));
      continue;
    }
    MedOp Lane;
    Lane.Opcode = NdOp::SUBBYTES;
    Lane.Addr = LOp.Addr;
    Lane.Output.Kind = MedVar::Temp;
    Lane.Output.Id = allocVarId();
    Lane.Output.Size = Argument.Bytes;
    Lane.Output.TheArch = TargetArch;
    Lane.addInput(ndVarToMedVar(NdVar::reg(Argument.Register, VectorBytes)));
    Lane.addInput(MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar));
    MOp.ExactFloatInputs |= uint64_t(1) << (MOp.NumInputs - 1);
    MOp.addInput(Lane.Output);
    MB.Ops.push_back(std::move(Lane));
  }
  MOp.ExactArguments = true;
  return true;
}

MedVar LowToMedConverter::loadCallStackArgument(MedBlock &Block,
                                                const LowOp &Call,
                                                int64_t EntryOffset,
                                                uint16_t Bytes, bool TailCall) {
  const auto &TRI = getTargetRegInfo(TargetArch);
  const auto Temporary = [&](uint16_t Size) {
    MedVar Value;
    Value.Kind = MedVar::Temp;
    Value.Id = allocVarId();
    Value.Size = Size;
    Value.TheArch = TargetArch;
    return Value;
  };
  // CALL's lift is SP-neutral. Only x86 pushes a physical return address;
  // a tail jump already sees the destination's entry stack position.
  const int64_t Bias =
      (TargetArch == Arch::X64 || TargetArch == Arch::X86) && !TailCall
          ? TRI.PointerSize
          : 0;
  MedOp Address;
  Address.Opcode = NdOp::INT_ADD;
  Address.Addr = Call.Addr;
  const uint16_t SPBytes = TRI.addressRegisterBytes();
  Address.Output = Temporary(SPBytes);
  Address.addInput(ndVarToMedVar(NdVar::reg(TRI.StackPointer, SPBytes)));
  Address.addInput(MedVar::makeConst(EntryOffset - Bias, SPBytes,
                                     ConstantAddressProvenance::Scalar));
  MedOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Addr = Call.Addr;
  Load.Output = Temporary(Bytes);
  Load.addInput(Address.Output);
  const auto Value = Load.Output;
  Block.Ops.push_back(std::move(Address));
  Block.Ops.push_back(std::move(Load));
  return Value;
}

unsigned LowToMedConverter::variadicImportFixedCount(va_t Key) const {
  if (!Image || !Key)
    return 0;
  const std::string Import = importCalleeName(*Image, Key);
  if (Import.empty())
    return 0;
  // A Mach-O bind names the symbol; a PE import entry is the C name.
  const std::string Name =
      cNameOfStatedName(Import, Image->Format, Image->Arch).str();
  if (libc::libcPrototype(Name, Image->abiFormat()) ||
      !libc::isKnownFunction(Name))
    return 0;
  return libc::varArgFixedCount(Name, libc::libcVariantOf(*Image));
}

void LowToMedConverter::bindScalarCall(MedBlock &Block, MedOp &MOp,
                                       const LowOp &LOp,
                                       const FloatingCallArguments &Signature,
                                       bool TailCall) {
  const auto &TRI = getTargetRegInfo(TargetArch);
  // TOP normalization owns the physical x87 result slot. A declaration
  // cannot overwrite an unproved or context-based call with guessed ST0.
  MOp.ScalarCallSignature = std::make_shared<FloatingCallArguments>(Signature);
  MOp.CalleeRegisterArgs = -1;
  MOp.CalleeStackArgs = -1;
  MOp.CalleeVectorArgs = -1;
  auto Temporary = [&](uint16_t Bytes) {
    MedVar Value;
    Value.Kind = MedVar::Temp;
    Value.Id = allocVarId();
    Value.Size = Bytes;
    Value.TheArch = TargetArch;
    return Value;
  };
  for (const auto &Parameter : Signature.Scalars) {
    if (isMIPS(TargetArch) &&
        Parameter.Kind == SourceABICarrierKind::FloatingRegister &&
        Parameter.Bytes < TRI.FPABIRegWidth) {
      // A float observes only the low word of an FR=1 FPR. Materialize
      // that view before SSA/DCE so an undefined upper word does not
      // become an input of an otherwise complete fixed call.
      MedOp Slice;
      Slice.Opcode = NdOp::SUBBYTES;
      Slice.Output = Temporary(Parameter.Bytes);
      Slice.Addr = LOp.Addr;
      Slice.OriginSeq = LOp.Seq;
      Slice.addInput(
          ndVarToMedVar(NdVar::reg(Parameter.Register, TRI.FPABIRegWidth)));
      Slice.addInput(MedVar::makeConst(0, TRI.PointerSize));
      MOp.addInput(Slice.Output);
      Block.Ops.push_back(std::move(Slice));
      continue;
    }
    if (isMIPSO32(TargetArch) &&
        Parameter.Kind == SourceABICarrierKind::IntegerRegister &&
        Parameter.Bytes == 8) {
      const auto Layout = TRI.integerArgumentLayout(TargetFormat);
      const int First = Layout.registerIndex(Parameter.Register);
      MedOp Join;
      Join.Opcode = NdOp::CONCAT;
      Join.Output = Temporary(8);
      Join.Addr = LOp.Addr;
      Join.OriginSeq = LOp.Seq;
      const bool Little = archLittleEndian(TargetArch);
      Join.addInput(
          ndVarToMedVar(NdVar::reg(Layout.Registers[First + Little], 4)));
      Join.addInput(
          ndVarToMedVar(NdVar::reg(Layout.Registers[First + !Little], 4)));
      MOp.addInput(Join.Output);
      Block.Ops.push_back(std::move(Join));
      continue;
    }
    if (Parameter.Kind != SourceABICarrierKind::Stack) {
      // An ARM float is its S register, a view of half a D register.
      MOp.addInput(ndVarToMedVar(NdVar::reg(
          Parameter.Register,
          Parameter.Kind == SourceABICarrierKind::FloatingRegister &&
                  TargetArch != Arch::ARM
              ? TRI.FPABIRegWidth
          : TargetArch == Arch::AArch64 ? std::max<uint16_t>(4, Parameter.Bytes)
                                        : Parameter.Bytes)));
      continue;
    }
    MOp.addInput(loadCallStackArgument(Block, LOp, Parameter.StackOffset,
                                       Parameter.Bytes, TailCall));
  }
  MOp.CalleeFloatReturnBytes = 0;
  if (Signature.ReturnElements) {
    MOp.Output = Temporary(Signature.ReturnBytes);
  } else if (Signature.ReturnKind == NdTypeKind::Float) {
    MOp.CalleeFloatReturnBytes = Signature.ReturnBytes;
    MOp.Output =
        TargetArch == Arch::X86 ? ndVarToMedVar(LOp.Output)
        : TargetArch == Arch::ARM
            ? ndVarToMedVar(NdVar::reg(TRI.FPReturnReg, Signature.ReturnBytes))
            : ndVarToMedVar(NdVar::reg(TRI.FPReturnReg, TRI.FPABIRegWidth));
  } else if (Signature.ReturnKind == NdTypeKind::Void) {
    MOp.Output = {};
    MOp.Output.Id = -1;
  } else if (integerResultInTemporary(TargetArch, Signature)) {
    MOp.Output = Temporary(Signature.ReturnBytes);
  } else {
    MOp.Output =
        ndVarToMedVar(NdVar::reg(TRI.IntReturnReg, Signature.ReturnBytes));
  }
}

// A direct helper consuming a complete first EDX:EAX argument can prove
// the width of an immediately forwarded callback result. Keep the callback
// indirect. Only cross the stack setup in this block, never a partial write
// to either word, another call, or an opaque operation.
static std::optional<va_t> forwardedI386Pair(const MedBlock &Block) {
  for (const auto &Op : llvm::reverse(Block.Ops)) {
    if (Op.Opcode == NdOp::INDIR_CALL && !Op.IsTailCall && !Op.SourceCallHint &&
        !Op.ScalarCallSignature && !Op.IntegerCallSignature &&
        !Op.X87ArgumentInput && Op.Output.Kind == MedVar::Reg &&
        Op.Output.RegOff == x86reg::RAX && Op.Output.Size == 4)
      return Op.Addr;
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
        Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].RegOff == x86reg::RSP)
      continue;
    if (Op.Opcode != NdOp::INT_SUB || Op.Output.Kind != MedVar::Reg ||
        Op.Output.RegOff != x86reg::RSP || Op.NumInputs != 2 ||
        Op.Inputs[0].Kind != MedVar::Reg ||
        Op.Inputs[0].RegOff != x86reg::RSP || !Op.Inputs[1].isConst() ||
        Op.Inputs[1].ConstVal != 4)
      break;
  }
  return std::nullopt;
}

// Only a stated inner label whose entire transfer is jmp *%ebx, *%esi
// or *%edi. Not a memory operand, indirect call or ordinary regparm prefix.
static std::optional<uint64_t> i386LinuxJumpRegister(const BinaryImage &Image,
                                                     va_t Target) {
  const auto *Code = Image.readVA(Target, 2);
  if (!Code || Code[0] != 0xff ||
      (Code[1] != 0xe3 && Code[1] != 0xe6 && Code[1] != 0xe7))
    return std::nullopt;
  const auto *S = Image.findSymbolAt(Target);
  if (!S || S->IsFunc || S->IsSection || S->IsBoundaryGuess ||
      S->Origin != NameOrigin::Stated || (S->Size && S->Size != 2) ||
      !Image.isCodeRange(Target, 2) || Image.hasBytePatchIn(Target, 2))
    return std::nullopt;
  return Code[1] == 0xe3   ? x86reg::RBX
         : Code[1] == 0xe6 ? x86reg::RSI
                           : x86reg::RDI;
}

void LowToMedConverter::bindIntegerCall(
    MedBlock &Block, MedOp &MOp, const LowOp &LOp,
    const FixedIntegerCallArguments &Signature, bool TailCall) {
  if (Signature.PointerResultRegister)
    MOp.Output = ndVarToMedVar(
        m68k::pointerResult(TargetArch, TargetFormat,
                            *Signature.PointerResultRegister, LOp.Output));
  MOp.IntegerCallSignature =
      std::make_shared<FixedIntegerCallArguments>(Signature);
  MOp.CalleeRegisterArgs = 0;
  MOp.CalleeVectorArgs = 0;
  MOp.CalleeStackArgs = 0;
  for (const auto &Parameter : Signature.Parameters) {
    if (Parameter.Kind == SourceABICarrierKind::Stack) {
      MOp.CalleeStackArgs = Signature.Parameters.size();
      MOp.addInput(loadCallStackArgument(Block, LOp, Parameter.StackOffset,
                                         Parameter.Bytes, TailCall));
    } else if (TargetArch == Arch::ARM && Parameter.Bytes == 8) {
      // An AAPCS doubleword in an even-odd pair, the low word in the first
      // register (fixedIntegerCallArguments): one operand of both.
      MedOp Join;
      Join.Opcode = NdOp::CONCAT;
      Join.Output.Kind = MedVar::Temp;
      Join.Output.Id = allocVarId();
      Join.Output.Size = 8;
      Join.Output.TheArch = TargetArch;
      Join.Addr = LOp.Addr;
      Join.OriginSeq = LOp.Seq;
      Join.addInput(ndVarToMedVar(NdVar::reg(Parameter.Register + 4, 4)));
      Join.addInput(ndVarToMedVar(NdVar::reg(Parameter.Register, 4)));
      MOp.addInput(Join.Output);
      Block.Ops.push_back(std::move(Join));
      MOp.CalleeRegisterArgs += 2;
    } else {
      MOp.addInput(ndVarToMedVar(NdVar::reg(
          Parameter.Register, TargetArch == Arch::AArch64
                                  ? std::max<uint16_t>(4, Parameter.Bytes)
                                  : Parameter.Bytes)));
      ++MOp.CalleeRegisterArgs;
    }
  }
}

void LowToMedConverter::bindVariadicCall(MedOp &MOp,
                                         llvm::ArrayRef<uint16_t> Named) {
  const CallArgumentConvention *Convention =
      callArgumentConvention(TargetArch, TargetFormat);
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  const llvm::ArrayRef<uint64_t> Registers = TRI.integerParamRegs(TargetFormat);
  const size_t Slots =
      Convention && Convention->RegparmOnlyForInternalCalls
          ? 0
          : std::min<size_t>(Registers.size(), kTrackedArgSlots);
  size_t Count = std::min(Named.size(), Slots);
  for (size_t I = Count; I < Slots; ++I)
    if (DispatchCallSetup[I])
      Count = I + 1;
  for (size_t I = 0; I < Count; ++I)
    MOp.addInput(ndVarToMedVar(NdVar::reg(
        Registers[I], I < Named.size() ? Named[I] : TRI.PointerSize)));
  MOp.CalleeVariadicFrom = static_cast<int8_t>(Named.size());
  MOp.CalleeRegisterArgs = static_cast<int8_t>(Count);
  // The fixed stack prefix is a minimum, including untouched tail-call
  // inputs; the rest is recovered from setup without an upper bound.
  MOp.CalleeStackArgs =
      Named.size() > Slots ? static_cast<int8_t>(Named.size()) : 0;
}

/// Whether a call with \p Setup passes the floating result of the call before
/// it as its first argument by leaving that alone, below a later argument it
/// sets.  In a \p Positional convention an integer one shows that as well.
static bool passesResult(const CallArgumentSetup &Setup, bool Positional) {
  constexpr uint8_t First = 1;
  return Setup.FirstVectorMayBeResult && !Setup.Vectors[0] &&
         (Setup.VectorsForCall ||
          (Positional && !(Setup.Held & First) && (Setup.SetForCall & ~First)));
}

/// How many bytes of the vector register of position \p I a call with \p Setup
/// passes, 0 where the position's integer register, which the caller sets if
/// \p IntegerSet, holds its argument or neither does.  An integer register set
/// in passing holds none where the vector register was set for the call alone.
/// Where both served something else too, the integer one is the argument: a
/// pointer is often read through before the call takes it
/// (`total += p->x; hook(p)`), and XMM0 is where a compiler computes any
/// number.  A call through a pointer to a variadic routine sets both alike,
/// and that reads the integer one.
static uint8_t numberInSlot(const CallArgumentSetup &Setup, size_t I,
                            bool IntegerSet) {
  const uint8_t ForNumbers = Setup.VectorsForCall & ~Setup.SetForCall;
  return I >= Setup.Vectors.size() || (IntegerSet && !((ForNumbers >> I) & 1))
             ? 0
             : Setup.Vectors[I];
}

void LowToMedConverter::applyCallRegisterEffect(MedBlock &Block, MedOp &MOp,
                                                const LowOp &LOp,
                                                bool TailCall) {
  if ((LOp.Opcode != NdOp::CALL && LOp.Opcode != NdOp::INDIR_CALL) ||
      LOp.NumInputs == 0)
    return;
  if (MOp.NumInputs == 1 &&
      (CallSiteIntegerArguments || CallSiteFloatingArguments ||
       CallSiteVariadicArguments)) {
    const SourceCallOccurrenceKey Site{
        LOp.Addr, LOp.Seq, LOp.Opcode,
        LOp.Inputs[0].isConst() ? std::optional<va_t>(LOp.Inputs[0].Offset)
                                : std::nullopt};
    const bool Explicit =
        SourceCallSiteHints && SourceCallSiteHints->contains(Site);
    if (!Explicit && CallSiteIntegerArguments)
      if (const auto I = CallSiteIntegerArguments->find(Site);
          I != CallSiteIntegerArguments->end()) {
        bindIntegerCall(Block, MOp, LOp, I->second, TailCall);
        return;
      }
    if (!Explicit && CallSiteFloatingArguments)
      if (const auto I = CallSiteFloatingArguments->find(Site);
          I != CallSiteFloatingArguments->end()) {
        bindScalarCall(Block, MOp, LOp, I->second, TailCall);
        return;
      }
    if (!Explicit && CallSiteVariadicArguments)
      if (const auto I = CallSiteVariadicArguments->find(Site);
          I != CallSiteVariadicArguments->end()) {
        bindVariadicCall(MOp, I->second);
        return;
      }
  }
  // The callee's address, or the import slot a register the call goes
  // through was loaded from (RegisterCallSlot).  A call through a
  // function-pointer variable reads the arguments of the routine the
  // variable starts at (CallArgumentsFrom); nothing else follows from it.
  // A constant target is the callee even at address 0, where a relocatable
  // object's first section, and so its first function, starts.
  const bool ConstantTarget = LOp.Inputs[0].isConst();
  const va_t Key = ConstantTarget ? LOp.Inputs[0].Offset : RegisterCallSlot;
  const bool Keyed = ConstantTarget || RegisterCallSlot;
  const va_t ArgumentsKey = CallArgumentsFrom ? CallArgumentsFrom : Key;
  if (!CallArgumentsFrom && !Keyed)
    return;
  // The summaries below are read under these two keys alone.
  if (CallSummaryKeysRead) {
    CallSummaryKeysRead->insert(ArgumentsKey);
    if (Keyed)
      CallSummaryKeysRead->insert(Key);
  }
  // A call to Go 1.26's runtime.panicBounds passes the index and the bound
  // its PCDATA_PanicBounds entry names, in that order (goBoundsFailureAt).
  if (Image && ConstantTarget && MOp.NumInputs == 1)
    if (const std::optional<GoBoundsFailure> Failure =
            goBoundsFailureAt(*Image, LOp.Addr, Key)) {
      const auto ValueOf = [&](const GoBoundsOperand &Operand) {
        return Operand.Register ? ndVarToMedVar(NdVar::reg(Operand.Value, 8))
                                : MedVar::makeConst(Operand.Value, 8);
      };
      if (TargetArch == Arch::AArch64) {
        // An arm64 call takes the registers set before it, so the index and
        // the bound move into the routine's two parameters, X0 and X1,
        // through temporaries: either may sit in the other's register.  The
        // call never returns, so nothing after it reads the two.
        MedVar Values[2];
        const GoBoundsOperand Operands[2] = {Failure->Index, Failure->Bound};
        for (unsigned I = 0; I < 2; ++I) {
          MedOp Copy;
          Copy.Opcode = NdOp::COPY;
          Copy.Addr = LOp.Addr;
          Copy.Output.Kind = MedVar::Temp;
          Copy.Output.Id = allocVarId();
          Copy.Output.Size = 8;
          Copy.Output.TheArch = TargetArch;
          Copy.addInput(ValueOf(Operands[I]));
          Values[I] = Copy.Output;
          Block.Ops.push_back(std::move(Copy));
        }
        for (unsigned I = 0; I < 2; ++I) {
          MedOp Move;
          Move.Opcode = NdOp::COPY;
          Move.Addr = LOp.Addr;
          Move.Output = ndVarToMedVar(NdVar::reg(a64reg::X0 + 8 * I, 8));
          Move.addInput(Values[I]);
          Block.Ops.push_back(std::move(Move));
        }
        return;
      }
      for (const GoBoundsOperand &Operand : {Failure->Index, Failure->Bound})
        MOp.addInput(ValueOf(Operand));
      MOp.CalleeRegisterArgs = 2;
      return;
    }
  // Publish the register arguments the callee reads as uses, so SSA sees a
  // pass-through argument and the call site knows its arity.  The calling
  // convention says whether and how (MedCallConvention.h); Mach-O
  // source-call binding owns the single-input calls of the others.  An
  // indirect call through a constant slot reaches the import the loader
  // binds there, which only its summary describes.
  const CallArgumentConvention *Convention =
      callArgumentConvention(TargetArch, TargetFormat);
  if (LOp.Opcode == NdOp::INDIR_CALL &&
      (!Convention || !Convention->ImportArgumentsFromPrototype))
    return;
  // A call through a dispatcher's own slot stays the indirect call it is;
  // the dispatcher contract below describes a call to its entry.
  if (LOp.Opcode == NdOp::INDIR_CALL && CallDispatchThunks &&
      CallDispatchThunks->count(Key))
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  // A convention without register summaries still knows how many stack
  // arguments a prototyped import reads (CallEntryStackArgs).  Where only
  // internal calls take register arguments (i386), one a typed prototype
  // counts slot by slot reads exactly those slots and no register: a
  // fastcall or thiscall prototype gives no count.
  if (Convention && Convention->StackArgumentSummary &&
      !Convention->RegisterArgumentsFromCalleeSummary && CallEntryStackArgs)
    if (auto S = CallEntryStackArgs->find(ArgumentsKey);
        S != CallEntryStackArgs->end()) {
      if (!MayCallAnotherRoutine)
        MOp.CalleeStackArgs = static_cast<int8_t>(std::min(
            S->second, static_cast<int>(std::numeric_limits<int8_t>::max())));
      if (Convention->RegparmOnlyForInternalCalls && CallEntryStackSlots &&
          CallEntryStackSlots->count(ArgumentsKey))
        MOp.CalleeRegisterArgs = 0;
    }
  // A Go callee takes its integer arguments in Go's registers, in Go's order:
  // compiled Go code, and Go assembly whose summary reads them so.
  const GPRReadWidths *CalleeReads = nullptr;
  if (CallEntryReadGPRs && ArgumentsKey == Key)
    if (const auto R = CallEntryReadGPRs->find(Key);
        R != CallEntryReadGPRs->end())
      CalleeReads = &R->second;
  const bool GoCallee = Image && ConstantTarget &&
                        (usesGoRegisterArguments(*Image, Key) ||
                         (CalleeReads && goAssemblyTakesRegisterArguments(
                                             *Image, Key, *CalleeReads)));
  const llvm::ArrayRef<uint64_t> ArgRegs =
      GoCallee ? goIntegerArgumentRegisters(TargetArch)
               : TRI.integerParamRegs(TargetFormat);
  const auto FPParamRegs = TRI.floatingParamRegs(TargetFormat);
  const int8_t Slots =
      static_cast<int8_t>(std::min<size_t>(ArgRegs.size(), kTrackedArgSlots));
  if (Convention && Convention->ImportArgumentsFromPrototype &&
      CallEntryIntegerArguments && MOp.NumInputs == 1)
    if (const auto I = CallEntryIntegerArguments->find(ArgumentsKey);
        I != CallEntryIntegerArguments->end()) {
      bindIntegerCall(Block, MOp, LOp, I->second, TailCall);
    }
  if (Convention && Convention->ImportArgumentsFromPrototype &&
      CallEntryVariadicArguments && MOp.NumInputs == 1)
    if (const auto V = CallEntryVariadicArguments->find(ArgumentsKey);
        V != CallEntryVariadicArguments->end())
      bindVariadicCall(MOp, V->second);
  if (((Convention && Convention->ImportArgumentsFromPrototype) ||
       TargetArch == Arch::PPC32 || TargetArch == Arch::PPC32LE) &&
      CallEntryFloatingArguments && MOp.NumInputs == 1)
    if (const auto F = CallEntryFloatingArguments->find(ArgumentsKey);
        F != CallEntryFloatingArguments->end() &&
        (TargetArch != Arch::X86 || F->second.ReturnKind != NdTypeKind::Float ||
         (LOp.Output.isReg() && TRI.isX87StackReg(LOp.Output.Offset) &&
          LOp.Output.Size == x86reg::FPURegSize))) {
      const auto &Signature = F->second;
      if (TargetArch == Arch::X86 || isMIPS(TargetArch) ||
          !Signature.Scalars.empty() || Signature.ReturnElements) {
        bindScalarCall(Block, MOp, LOp, Signature, TailCall);
      } else if (Signature.ParameterBytes.size() <= FPParamRegs.size() &&
                 Signature.ParameterBytes.size() <=
                     sizeof(MOp.CalleeVectorArgWidths) * 2 &&
                 (Signature.ReturnBytes == sizeof(float) ||
                  Signature.ReturnBytes == sizeof(double))) {
        MOp.CalleeRegisterArgs = 0;
        MOp.CalleeStackArgs = 0;
        MOp.CalleeVectorArgs = Signature.ParameterBytes.size();
        for (size_t I = 0; I < Signature.ParameterBytes.size(); ++I) {
          MOp.addInput(
              ndVarToMedVar(NdVar::reg(FPParamRegs[I], TRI.FPABIRegWidth)));
          MOp.CalleeVectorArgWidths |=
              (Signature.ParameterBytes[I] / sizeof(float)) << (4 * I);
        }
        MOp.CalleeFloatReturnBytes = Signature.ReturnBytes;
        MOp.Output =
            ndVarToMedVar(NdVar::reg(TRI.FPReturnReg, TRI.FPABIRegWidth));
      }
    }
  // Where the setup of each call gives it its arguments (Windows on ARM64),
  // an import its prototype counts (CallEntryArgumentCounts) takes that many
  // integer arguments, the registers' first: its calls pass those and no
  // other register.  The setup supplies the values.  Its stack arguments
  // are counted as positions, the registers' included, or 0 for none.
  if (!MOp.ScalarCallSignature && !MOp.IntegerCallSignature && Convention &&
      Convention->ArgumentsFromCallSetup &&
      Convention->ImportArgumentsFromPrototype &&
      !Convention->RegparmOnlyForInternalCalls && CallEntryArgumentCounts)
    if (auto C = CallEntryArgumentCounts->find(ArgumentsKey);
        C != CallEntryArgumentCounts->end()) {
      MOp.CalleeRegisterArgs =
          static_cast<int8_t>(std::min<int>(C->second, Slots));
      MOp.CalleeStackArgs =
          C->second > static_cast<int>(ArgRegs.size())
              ? static_cast<int8_t>(std::min(
                    C->second,
                    static_cast<int>(std::numeric_limits<int8_t>::max())))
              : 0;
    }
  // A Go function that takes its record's words on the stack takes no
  // register beside them (goRecordsStackArguments), whatever its summary
  // reads of one.  Bound as an operand, the read made the caller's own
  // incoming register a parameter, and a stack-ABI function of it one that
  // takes the platform's registers.  A stub that does take registers was
  // bound above from its own list (goRegisterStubArguments).
  const bool GoStackCallee = Image && ConstantTarget && !GoCallee &&
                             goRecordsStackArguments(*Image, Key);
  // The bytes of an argument register that a callee nothing describes may
  // read: a compiler sets every byte of an argument on every path, and where
  // a path only writes DL for a BOOLEAN, the rest of RDX is what the last
  // call left there.
  const auto SetupBytes = [&](int8_t I) -> uint16_t {
    const uint8_t Bytes = DispatchCallSetup[I];
    return Bytes == 1 || Bytes == 2 ? Bytes : TRI.PointerSize;
  };
  // A positional convention passes a floating argument in its slot's vector
  // register: the whole register, whose value every write reaches, and the
  // bytes the callee reads of it.
  const auto AddVectorSlot = [&](int8_t I, uint8_t Bytes) {
    MOp.addInput(ndVarToMedVar(NdVar::reg(FPParamRegs[I], 16)));
    MOp.CalleeVectorSlots |= static_cast<uint8_t>(1u << I);
    MOp.CalleeVectorArgWidths |= static_cast<uint32_t>(Bytes <= 4   ? 1
                                                       : Bytes <= 8 ? 2
                                                                    : 4)
                                 << (4 * I);
  };
  // An indirect-call dispatcher calls the function in its target register.
  // Its arguments are the registers this function set for it, below the last
  // of which those passed through from this function's entry count too.
  if (!MOp.IntegerCallSignature && Convention &&
      Convention->DispatcherTargetRegister && CallDispatchThunks &&
      MOp.NumInputs == 1 && LOp.Inputs[0].isConst() &&
      CallDispatchThunks->count(Key)) {
    int8_t Count = 0;
    for (int8_t I = 0; I < Slots; ++I)
      if (DispatchCallSetup[I] || VariableCallSetup.Vectors[I])
        Count = I + 1;
    MOp.Opcode = NdOp::INDIR_CALL;
    MOp.Inputs[0] = ndVarToMedVar(
        NdVar::reg(*Convention->DispatcherTargetRegister, TRI.PointerSize));
    for (int8_t I = 0; I < Count; ++I)
      if (const uint8_t Number = VariableCallSetup.Vectors[I])
        AddVectorSlot(I, Number);
      else
        MOp.addInput(ndVarToMedVar(NdVar::reg(ArgRegs[I], SetupBytes(I))));
    MOp.CalleeRegisterArgs = Count;
    MOp.CalleeVectorArgs = 0;
  } else if (!MOp.IntegerCallSignature && Convention &&
             Convention->RegisterArgumentsFromCalleeSummary &&
             CallEntryReadGPRs && MOp.NumInputs == 1 && !GoStackCallee)
    if (auto R = CallEntryReadGPRs->find(ArgumentsKey);
        R != CallEntryReadGPRs->end() &&
        !hasVariadicRegisterSaveArea(*Convention, CallVariadicFrom,
                                     ArgumentsKey) &&
        !summaryListsNoParameters(*Convention, R->second, GoCallee)) {
      const bool VectorSlots = Convention->VectorArgumentsFromCalleeSummary &&
                               Convention->PositionalArgumentSlots;
      // The routine a function-pointer variable starts at tells what a call
      // through it passes at least. The program may store another there that
      // reads more, as a hook's first routine often ignores its arguments:
      // what the caller sets for the call it passes too.
      const auto CallerSets = [&](int8_t I) -> uint8_t {
        return MayCallAnotherRoutine &&
                       static_cast<size_t>(I) < kTrackedArgSlots &&
                       !(LOp.Inputs[0].isReg() &&
                         LOp.Inputs[0].Offset == ArgRegs[I])
                   ? DispatchCallSetup[I]
                   : 0;
      };
      if (MayCallAnotherRoutine && passesResult(VariableCallSetup, VectorSlots))
        VariableCallSetup.Vectors[0] = TRI.FPABIRegWidth;
      const auto CallerSetsVector = [&](size_t K) -> uint8_t {
        return MayCallAnotherRoutine && K < VariableCallSetup.Vectors.size()
                   ? VariableCallSetup.Vectors[K]
                   : 0;
      };
      auto SlotVectorWidth = [&](int8_t I) -> uint8_t {
        if (!VectorSlots || static_cast<size_t>(I) >= FPParamRegs.size() ||
            static_cast<unsigned>(I) >= kX64VectorArgumentFamilies ||
            R->second[ArgRegs[I] / 8])
          return 0;
        const uint8_t Set =
            MayCallAnotherRoutine
                ? numberInSlot(VariableCallSetup, I, CallerSets(I) != 0)
                : 0;
        return std::max(R->second[kX64VectorFamilyBase + I], Set);
      };
      // The summary reads every register the callee takes arguments in:
      // Go's nine, one more than the slots tracked for a dispatcher or a
      // variadic call, which count a platform's.
      const auto SummarySlots = static_cast<int8_t>(ArgRegs.size());
      const auto ReadsSlot = [&](int8_t I) {
        return R->second[ArgRegs[I] / 8] ||
               (VectorSlots && static_cast<size_t>(I) < FPParamRegs.size() &&
                static_cast<unsigned>(I) < kX64VectorArgumentFamilies &&
                R->second[kX64VectorFamilyBase + I]);
      };
      int8_t Count = 0;
      for (int8_t I = 0; I < SummarySlots; ++I)
        if (ReadsSlot(I))
          Count = I + 1;
      // A register set for the call alone proves the positions below it.  One
      // that served something else first, as RCX held the table of the switch
      // whose case makes the call, may be passed too but proves none of them:
      // it counts only right behind the others.
      for (int8_t I = Count; I < SummarySlots; ++I) {
        const bool Vector = SlotVectorWidth(I) != 0;
        if (!Vector && (I >= Slots || !CallerSets(I)))
          continue;
        const uint8_t ForCall = Vector ? VariableCallSetup.VectorsForCall
                                       : VariableCallSetup.SetForCall;
        if (I == Count || ((ForCall >> I) & 1))
          Count = I + 1;
      }
      // Stack arguments in a positional ABI retain every preceding register
      // position, even when the callee ignores its trailing registers. Bind
      // those holes as unread below, before SSA can attach stale values.
      if (Convention->PositionalArgumentSlots && CallEntryStackArgs)
        if (auto S = CallEntryStackArgs->find(ArgumentsKey);
            S != CallEntryStackArgs->end() && S->second > Slots)
          Count = Slots;
      // Pass exactly the bytes the callee reads (DL for a KIRQL), so the
      // bytes it ignores do not become an unknown incoming value.  An unread
      // slot below the last read one is still an argument position; the
      // callee cannot observe it, so it carries zero rather than whatever
      // the caller left in the register.  A call through a variable passes
      // the register its caller set for the slot on every path to it
      // (`quote(text, type, &ch)` to a first routine that ignores `type`),
      // and where another routine may read the slot, what the caller was
      // entered with too, unless an earlier call left something else there.
      for (int8_t I = 0; I < Count; ++I) {
        if (const uint8_t Vector = SlotVectorWidth(I)) {
          AddVectorSlot(I, Vector);
          continue;
        }
        uint8_t Width = R->second[ArgRegs[I] / 8];
        if (Width == 0) {
          const bool Tracked = static_cast<size_t>(I) < kTrackedArgSlots;
          const bool CallerSet =
              CallArgumentsFrom && Tracked && DispatchCallSetup[I];
          const bool Handed = MayCallAnotherRoutine && Tracked &&
                              ((VariableCallSetup.Held >> I) & 1);
          MOp.addInput(
              CallerSet ? ndVarToMedVar(NdVar::reg(ArgRegs[I], SetupBytes(I)))
              : Handed  ? ndVarToMedVar(NdVar::reg(ArgRegs[I], TRI.PointerSize))
                        : MedVar::makeConst(0, TRI.PointerSize));
          continue;
        }
        // Another routine reads as much of it as the caller computes.
        if (CallerSets(I))
          Width = std::max<uint8_t>(
              Width, std::min<uint16_t>(SetupBytes(I),
                                        VariableCallSetup.HeldBytes[I]));
        const uint16_t Size = Width <= 1   ? 1
                              : Width <= 2 ? 2
                              : Width <= 4 ? 4
                                           : 8;
        MOp.addInput(ndVarToMedVar(NdVar::reg(ArgRegs[I], Size)));
      }
      // A variadic callee also reads the variadic arguments the caller
      // passes: the argument registers set on every path to the call.  An
      // unread fixed slot below them carries zero as above.
      std::optional<int> VariadicFrom;
      if (CallVariadicFrom && Convention->VariadicFromSummary)
        if (auto V = CallVariadicFrom->find(ArgumentsKey);
            V != CallVariadicFrom->end())
          VariadicFrom = V->second;
      // So does a variadic C library import, after the fixed parameters its
      // summary reads, where they follow them in the argument registers.
      if (!VariadicFrom && Convention->VariadicImportArgumentsInRegisters)
        if (const unsigned Fixed = variadicImportFixedCount(ArgumentsKey))
          VariadicFrom = static_cast<int>(Fixed);
      if (VariadicFrom) {
        int8_t Passed = Count;
        for (int8_t I = static_cast<int8_t>(*VariadicFrom); I < Slots; ++I)
          if (DispatchCallSetup[I])
            Passed = I + 1;
        for (int8_t I = Count; I < Passed; ++I)
          MOp.addInput(I < *VariadicFrom ? MedVar::makeConst(0, TRI.PointerSize)
                                         : ndVarToMedVar(NdVar::reg(
                                               ArgRegs[I], TRI.PointerSize)));
        Count = Passed;
      }
      MOp.CalleeRegisterArgs = Count;
      // A positional summary can also prove that no vector register is
      // read. Publish that absence explicitly: later ABI recovery may no
      // longer have the callee body and must not infer an extra argument
      // from an unrelated XMM write or call-clobbered PHI. A read of a vector
      // register a call may pass keeps the existing positional contract
      // instead; one the convention preserves (Win64's XMM6 and up) only
      // saves it.
      const unsigned PassedVectorFamilies =
          Convention->VolatileVectorFamilies
              ? std::min(Convention->VolatileVectorFamilies,
                         kX64VectorArgumentFamilies)
              : kX64VectorArgumentFamilies;
      if (VectorSlots && !MOp.CalleeVectorSlots &&
          std::none_of(R->second.begin() + kX64VectorFamilyBase,
                       R->second.begin() + kX64VectorFamilyBase +
                           PassedVectorFamilies,
                       [](uint8_t Width) { return Width != 0; }))
        MOp.CalleeVectorArgs = 0;
      // The floating arguments follow, each in the next vector register the
      // callee reads: the whole register, whose value every write reaches,
      // and the bytes the callee reads of it.
      if (Convention->VectorArgumentsFromCalleeSummary && !VectorSlots) {
        if (VariadicFrom && Convention->VariadicVectorCountRegister)
          MOp.CalleeVariadicRegisterFrom = static_cast<int8_t>(*VariadicFrom);
        int8_t Vectors = 0;
        uint32_t Widths = 0;
        // They fill the registers in order, so another routine reads what
        // the caller sets behind the last one, and below any it sets.
        size_t Set = 0;
        while (!VariadicFrom && CallerSetsVector(Set))
          ++Set;
        for (size_t K = 0;
             K < FPParamRegs.size() && K < kX64VectorArgumentFamilies; ++K)
          if (const uint8_t Width =
                  VariadicFrom && MOp.VariadicVectorCount >= 0
                      ? (K < static_cast<size_t>(MOp.VariadicVectorCount) ? 16
                                                                          : 0)
                      : std::max(R->second[kX64VectorFamilyBase + K],
                                 K < Set ? CallerSetsVector(K) : uint8_t(0))) {
            const uint32_t Units = Width <= 4 ? 1 : Width <= 8 ? 2 : 4;
            MOp.addInput(ndVarToMedVar(NdVar::reg(FPParamRegs[K], 16)));
            Widths |= Units << (4 * Vectors);
            ++Vectors;
          }
        MOp.CalleeVectorArgs = Vectors;
        MOp.CalleeVectorArgWidths = Widths;
      }
      // Behind a full bank another routine may read stack arguments too.
      if (CallEntryStackArgs && Convention->StackArgumentSummary &&
          !(MayCallAnotherRoutine && Count == Slots))
        if (auto S = CallEntryStackArgs->find(ArgumentsKey);
            S != CallEntryStackArgs->end())
          MOp.CalleeStackArgs = static_cast<int8_t>(std::min(
              S->second, static_cast<int>(std::numeric_limits<int8_t>::max())));
    }
  if (!CallMayWriteGPRs || !Keyed)
    return;
  auto It = CallMayWriteGPRs->find(Key);
  if (It == CallMayWriteGPRs->end())
    return;
  MOp.CallPreservedGPRs = ~It->second;
  // A callee that writes neither the integer nor the floating-point return
  // register returns nothing: the register still holds the caller's value.
  // One that writes only the floating-point register keeps its output until
  // the recovery of float and record results has read it; an x86-64 caller's
  // reads of RAX after such a call are settled later
  // (keepCallersValueInReturnRegister).
  if (MOp.Output.Kind == MedVar::Reg && !(It->second & kFPReturnWriteBit))
    if (auto Family = gprFamilyOf(TargetArch, MOp.Output.RegOff);
        Family && (MOp.CallPreservedGPRs >> *Family) & 1) {
      MOp.Output = MedVar{};
      MOp.Output.Id = -1;
      MOp.Output.Size = 0;
    }
}

static MedFunc checkedMedFunction(llvm::Expected<MedFunc> Result) {
  if (!Result)
    throw LowToMedConversionError(llvm::toString(Result.takeError()));
  return std::move(*Result);
}

llvm::Expected<MedFunc>
LowToMedConverter::tryConvert(const LowFunc &Low, Arch TheArch,
                              BinaryFormat Fmt,
                              const FixedIntegerCallArguments *BoundEntry) {
  try {
    return convertWithUnwindFallback(Low, TheArch, Fmt, BoundEntry,
                                     /*ForCallSignature=*/false);
  } catch (const LowToMedConversionError &Error) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(), "%s",
                                   Error.what());
  }
}

MedFunc LowToMedConverter::convert(const LowFunc &SourceLow, Arch TheArch,
                                   BinaryFormat Fmt) {
  return convert(SourceLow, TheArch, Fmt, nullptr);
}

MedFunc
LowToMedConverter::convert(const LowFunc &SourceLow, Arch TheArch,
                           BinaryFormat Fmt,
                           const FixedIntegerCallArguments *BoundEntry) {
  return checkedMedFunction(
      convertWithUnwindFallback(SourceLow, TheArch, Fmt, BoundEntry,
                                /*ForCallSignature=*/false));
}

MedFunc LowToMedConverter::convertCallSignature(const LowFunc &Low,
                                                Arch TheArch,
                                                BinaryFormat Fmt) {
  return checkedMedFunction(
      convertWithUnwindFallback(Low, TheArch, Fmt, nullptr,
                                /*ForCallSignature=*/true));
}

llvm::Expected<MedFunc> LowToMedConverter::convertWithUnwindFallback(
    const LowFunc &SourceLow, Arch TheArch, BinaryFormat Fmt,
    const FixedIntegerCallArguments *BoundEntry, bool ForCallSignature) {
  SEHLocalUnwindExitsEnabled = true;
  ModeledSEHLocalUnwindExits = false;
  try {
    auto Result =
        convertFunction(SourceLow, TheArch, Fmt, BoundEntry, ForCallSignature);
    if (Result || !ModeledSEHLocalUnwindExits)
      return Result;
    llvm::consumeError(Result.takeError());
  } catch (const LowToMedConversionError &) {
    if (!ModeledSEHLocalUnwindExits)
      throw;
  }
  SEHLocalUnwindExitsEnabled = false;
  return convertFunction(SourceLow, TheArch, Fmt, BoundEntry, ForCallSignature);
}

llvm::Expected<MedFunc> LowToMedConverter::convertFunction(
    const LowFunc &SourceLow, Arch TheArch, BinaryFormat Fmt,
    const FixedIntegerCallArguments *BoundEntry, bool ForCallSignature) {
  TargetArch = TheArch;
  TargetFormat = Fmt;
  auto Physical = Image && TheArch == Arch::X86 && Fmt == BinaryFormat::COFF
                      ? x86_registration::projectCxxPrologue(*Image, SourceLow)
                      : std::nullopt;
  if (Physical)
    x86_registration::projectCxxEpilogues(*Image, SourceLow, *Physical);
  const auto PhysicalFrame =
      Physical ? x86_registration::analyzePhysicalCxxFrame(*Image, SourceLow,
                                                           *Physical)
               : nullptr;
  auto SEHPhysical =
      !Physical && Image && TheArch == Arch::X86 && Fmt == BinaryFormat::COFF
          ? x86_registration::projectSEH4PhysicalFrame(*Image, SourceLow)
          : std::nullopt;
  if (SEHPhysical)
    Physical = std::move(SEHPhysical->Function);
  llvm::SmallVector<std::pair<ImportedCallSlotFacts::Operation, va_t>, 0>
      MIPSImports;
  if (Image && isMIPS(TheArch) && Image->Arch == TheArch &&
      Fmt == BinaryFormat::ELF) {
    // The source ABI needs the imported signature before SSA, while
    // the argument registers and the stack still have physical names.
    // Project the address proved from entry t9, keeping the load and
    // the indirect transfer intact.
    const bool TypedImports =
        (isMIPSO32(TheArch) || isMIPSN32(TheArch) || isMIPSN64(TheArch)) &&
        CallEntryFloatingArguments && !CallEntryFloatingArguments->empty() &&
        !Image->IsRelocatable && !Image->functionHasBytePatch(SourceLow.Entry);
    const auto TypedSlot = [&](va_t Slot) {
      return TypedImports && CallEntryFloatingArguments->contains(Slot) &&
             !Image->hasBytePatchIn(Slot, Image->getPointerSize()) &&
             !importCalleeName(*Image, Slot).empty();
    };
    const auto CallSlot = [&](va_t Slot) {
      return (StaticAllocatorSlots && (StaticAllocatorSlots->contains(Slot) ||
                                       StaticReleaseSlots->contains(Slot))) ||
             TypedSlot(Slot);
    };
    Physical = projectMIPSPICGlobalPointer(
        SourceLow, *Image,
        StaticAllocatorSlots || TypedImports
            ? llvm::function_ref<bool(va_t)>(CallSlot)
            : nullptr,
        [&](va_t Slot) -> const FloatingCallArguments * {
          if (!TypedSlot(Slot) ||
              (UserPrototypeCallees && UserPrototypeCallees->contains(Slot)) ||
              importOwnRoutine(*Image, CallArgumentSources, Slot))
            return nullptr;
          return &CallEntryFloatingArguments->find(Slot)->second;
        },
        [&](int Block, size_t Index, va_t Slot) {
          if (TypedSlot(Slot) &&
              !importOwnRoutine(*Image, CallArgumentSources, Slot))
            MIPSImports.emplace_back(
                ImportedCallSlotFacts::Operation{Block, Index}, Slot);
        });
  }
  if (Image && TheArch == Arch::ARM && Fmt == BinaryFormat::COFF &&
      SourceReturnProjectionEnabled && !BoundEntry)
    Physical = seh_local_unwind::projectArm32StackCookie(*Image, SourceLow);
  if (Image && TheArch == Arch::AArch64 && Fmt == BinaryFormat::COFF &&
      SourceReturnProjectionEnabled && !BoundEntry) {
    Physical = seh_local_unwind::projectArm64StackCookie(*Image, SourceLow);
    if (!Physical)
      Physical = projectWindowsArm64Lse(*Image, SourceLow);
  }
  if (Image && TheArch == Arch::SPU && Fmt == BinaryFormat::ELF &&
      SourceReturnProjectionEnabled && !BoundEntry)
    Physical = spu::projectInsertions(*Image, SourceLow);
  const LowFunc &Low = Physical ? *Physical : SourceLow;
  // The unwind protocol counts the original BL and its implicit allocation.
  // Reusing the expanded SP arithmetic would count the cookie slot twice.
  const LowFunc &UnwindEvidence =
      (TheArch == Arch::AArch64 || TheArch == Arch::ARM) && Physical ? SourceLow
                                                                     : Low;
  if (isPowerPC(TheArch))
    requirePPCConditionalReturnLinks(Low);
  const bool MIPS16Literals =
      SourceCallRuntimeHintsEnabled && Image && isMIPSO32(TheArch) &&
      Image->MIPS && Image->MIPS->HasMIPS16 &&
      Image->instructionModeAt(Low.Entry) == InstructionMode::MIPS16;
  std::optional<std::map<SourceCallOccurrenceKey, va_t>> ScalarCallTargets;
  std::vector<uint64_t> SavedMIPSFPRs;
  if (isMIPS(TheArch))
    requireMIPSSourceVectors(
        Low, TheArch, Image, CallEntryFloatingArguments,
        SourceCallHintsEnabled ? SourceCallSiteHints : nullptr,
        &ScalarCallTargets,
        SourceCallHintsEnabled ? SourceCalleeTypeHints : nullptr,
        &SavedMIPSFPRs);
  const bool QualifyMIPSReturns =
      isMIPS(TheArch) &&
      (Image
           ? (hasCompressedMIPSCode(Image->Mode) ||
              (Image->MIPS && (Image->MIPS->HasDSP || Image->MIPS->HasMSA ||
                               Image->MIPS->ISARevision == 6 ||
                               Image->MIPS->hasScalarFPABI(TheArch))))
           : llvm::any_of(Low.Blocks, [](const auto &Block) {
               // Standalone IR cannot drop a changed return link merely
               // because the original image's ASE record is unavailable.
               // This also covers RDDSP ra,0, which is a plain zero copy.
               if (llvm::any_of(Block.Ops, [](const LowOp &Op) {
                     return (Op.Output.isReg() &&
                             Op.Output.Offset == mipsreg::RA) ||
                            (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                             Op.Inputs[0].isConst() &&
                             mips::isDSPControlIntrinsic(
                                 static_cast<Intrinsic>(Op.Inputs[0].Offset)));
                   }))
                 return true;
               return llvm::any_of(
                   Block.InstructionBoundaries, [](const auto &Boundary) {
                     return isMIPSCompressedMode(Boundary.Mode) ||
                            Boundary.Mode == InstructionMode::MIPSClassic;
                   });
             }));
  bool MIPSReturnsQualified = !QualifyMIPSReturns;
  bool MayTransferQ = false, HasPhysicalSVE = false, HasMatrixTransfer = false;
  bool CopiesAArch64ContextSP = false, HasAArch64SystemRegister = false;
  bool HasSegmentAccess = false;
  unsigned RepeatedCopies = 0;
  bool HasAArch64ExceptionReturn = false;
  bool TransfersAArch64PlatformRegister = false;
  bool HasMIPSScalarValues = false;
  bool HasMIPSTrap = false;
  bool HasMIPSAccumulatorTransport = false;
  for (const LowBlock &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops) {
      if (isLowRawAnalysisOperation(Op) ||
          (Op.Opcode == NdOp::INTRINSIC &&
           isArchitecturalValueId(Op.Inputs[0].Offset)))
        throw LowToMedConversionError(
            "raw environment requirement has no ordinary source contract");
      // Validate before legacy address-space checks or best-effort SSA can
      // normalize away a malformed original-memory contract.
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst() &&
          isAArch64AddressMemoryIntrinsic(
              static_cast<Intrinsic>(Op.Inputs[0].Offset))) {
        if (TheArch != Arch::AArch64 ||
            !lowAArch64AddressMemoryShapeIsValid(Op))
          throw LowToMedConversionError(kAddressMemoryMalformed);
        MayTransferQ |= isAArch64AddressVectorIntrinsic(
            static_cast<Intrinsic>(Op.Inputs[0].Offset));
      }
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst() &&
          isAArch64WritebackMemoryIntrinsic(
              static_cast<Intrinsic>(Op.Inputs[0].Offset))) {
        if (TheArch != Arch::AArch64 ||
            !lowAArch64WritebackMemoryShapeIsValid(Op) ||
            (isAArch64WritebackAuxiliaryLoad(
                 static_cast<Intrinsic>(Op.Inputs[0].Offset)) &&
             !lowAArch64WritebackOutputs(Op,
                                         llvm::ArrayRef(Block.Ops).drop_front(
                                             &Op - Block.Ops.data() + 1))))
          throw LowToMedConversionError(kWritebackMalformed);
        MayTransferQ = true; // The original word owns the access width.
      }
      // A Q load may first target a temporary before reaching its register.
      // Record the access while the converter already visits every memory op.
      if (TheArch == Arch::AArch64) {
        MayTransferQ |= (Op.Opcode == NdOp::LOAD &&
                         Op.Output.Size == aarch64_sve::kNeonStorageBytes) ||
                        (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
                         Op.Inputs[1].Size == aarch64_sve::kNeonStorageBytes);
        TransfersAArch64PlatformRegister |=
            Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
            Op.Inputs[1] == NdVar::reg(a64reg::X18, 8);
      }
      // A PFALSE or a V self-move can publish state without any subsequent
      // SSA read. The original instruction decides whether the COPY does so.
      if (TheArch == Arch::AArch64 && Op.Opcode == NdOp::COPY &&
          Op.NumInputs == 1 && Op.Output.isReg()) {
        const auto &Dst = Op.Output;
        const auto &Src = Op.Inputs[0];
        if (Src.isReg() && Dst.Size == 8 && Src.Size == 8)
          CopiesAArch64ContextSP |=
              (Dst.Offset == a64reg::SP && Src.Offset <= a64reg::X28) ||
              (Src.Offset == a64reg::SP && Dst.Offset <= a64reg::X28);
        if (Dst.Offset == a64reg::X18 && Dst.Size == 8 && Src.isTemp() &&
            &Op != Block.Ops.data()) {
          const auto &Before = *(&Op - 1);
          TransfersAArch64PlatformRegister |=
              Before.Opcode == NdOp::LOAD && Before.Output == Src;
        }
        HasPhysicalSVE |=
            (Dst.Size == a64reg::PSize && Dst.Offset >= a64reg::P0 &&
             Dst.Offset <= a64reg::P(15) && Src.isConst() && !Src.Offset) ||
            (Dst.Size == aarch64_sve::kNeonStorageBytes &&
             Dst.Offset >= a64reg::V0 && Dst.Offset <= a64reg::V(31) &&
             Src == Dst);
      }
      HasSegmentAccess |=
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
      if (!isKnownMemoryAddressSpace(Op.MemoryAddressSpace))
        llvm::report_fatal_error(
            "LowIR contains an unknown memory address space");
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
          !getTargetRegInfo(TheArch).HasSegmentAddressSpaces)
        llvm::report_fatal_error(
            "FS/GS memory address spaces require an x86 target");
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
          !opcodeSupportsMemoryAddressSpace(Op.Opcode))
        llvm::report_fatal_error(
            "memory address space is attached to a non-memory operation");
      if (Op.Opcode == NdOp::INTRINSIC) {
        const bool HasExplicitAddressSpace =
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
        if (Op.NumInputs == 0 || !Op.Inputs[0].isConst())
          llvm::report_fatal_error("intrinsic has no constant intrinsic ID");
        const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
        HasAArch64SystemRegister |=
            TheArch == Arch::AArch64 &&
            (Id == Intrinsic::Mrs || Id == Intrinsic::Msr);
        if (m68k::isIntegerTrap(Id) && !m68k::validTrap(Op, TheArch))
          throw LowToMedConversionError(m68k::MalformedTrap);
        if (mips::isScalarIntrinsic(Id) &&
            !mipsScalarLowShapeIsValid(Op, TheArch))
          throw LowToMedConversionError(mips::kMalformedScalar);
        HasMIPSScalarValues |= mips::isScalarIntrinsic(Id);
        HasMIPSTrap |= Id == Intrinsic::MIPSTrapIf;
        HasMIPSAccumulatorTransport |=
            Id == Intrinsic::MIPSAccumulatorAfterWrite;
        HasMatrixTransfer |= Id == Intrinsic::A64_SmeStateTransfer;
        if (Id == Intrinsic::A64_SveRegisterTransfer ||
            Id == Intrinsic::A64_SmeStateTransfer ||
            Id == Intrinsic::A64_SvePtrue)
          HasPhysicalSVE = true;
        if (Id == Intrinsic::A64_SveScalarCount ||
            Id == Intrinsic::A64_SveVectorCount) {
          const auto Count = Op.NumInputs >= 2 && Op.Inputs[1].isConst()
                                 ? aarch64_sve::decodeCount(Op.Inputs[1].Offset)
                                 : std::nullopt;
          if (TheArch != Arch::AArch64 || !Count ||
              !Count->hasShape(Id == Intrinsic::A64_SveVectorCount,
                               Op.NumInputs - 1, Op.Output.Size,
                               Op.Inputs[1].Size,
                               Op.NumInputs == 3 ? Op.Inputs[2].Size : 0))
            throw LowToMedConversionError(aarch64_sve::kMalformedCount);
          HasPhysicalSVE |= Count->Vector;
        }
        if ((Id == Intrinsic::Eret && TheArch != Arch::AArch64) ||
            !aarch64ExceptionReturnShapeIsValid(Id, Op.NumInputs,
                                                Op.Output.Size))
          throw LowToMedConversionError(kAArch64ExceptionReturnMalformed);
        HasAArch64ExceptionReturn |= Id == Intrinsic::Eret;
        if (const char *Reason = x86NonlocalControlTransferReason(Id))
          throw LowToMedConversionError(Reason);
        if (isX86BoundedLeafPending(Id))
          throw LowToMedConversionError(X86BoundedLeafUnproven);
        if (isX86BoundedLeafIntrinsic(Id)) {
          if (!x86BoundedLeafShapeIsValid(Id,
                                          x86BoundedLeafLowShape(Op, TheArch)))
            throw LowToMedConversionError(X86BoundedLeafUnproven);
          continue;
        }
        if (Id == Intrinsic::A64_PACMPending)
          throw LowToMedConversionError(kAArch64PAuthMalformedOperation);
        if (Id == Intrinsic::X86FourSourceMemory) {
          if (!x86FourSourceShapeIsValid(x86FourSourceLowShape(Op, TheArch)))
            throw LowToMedConversionError(X86FourSourceMalformed);
          continue;
        }
        if (isX86CompactMemory(Id)) {
          if (!x86CompactShapeIsValid(Id, x86CompactLowShape(Op, TheArch)))
            throw LowToMedConversionError(X86CompactMalformed);
          continue;
        }
        if (isX86AtomicIntrinsic(Id)) {
          if (!intrinsicApxAtomicShapeIsValid(Id,
                                              apxAtomicLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "APX atomic intrinsic has an invalid operand/output contract");
          continue;
        }
        if (isX86DescriptorStateIntrinsic(Id)) {
          if (Op.Inputs[0].Size != 2 ||
              Op.Inputs[0].Offset != static_cast<uint64_t>(Id) ||
              !x86DescriptorStateShapeIsValid(
                  Id, TheArch, Op.NumInputs, Op.Output.Size,
                  Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
                  Op.MemoryAddressSpace, Op.MemoryOrdering))
            llvm::report_fatal_error("invalid descriptor state LowIR shape");
          continue;
        }
        if (Id == Intrinsic::X86AMXState) {
          if (!x86AmxShapeIsValid(x86AmxLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "invalid AMX architectural bank operation");
          continue;
        }
        if (isX86RepStateIntrinsic(Id)) {
          RepeatedCopies += Id == Intrinsic::X86RepMovsState;
          if (!x86RepShapeIsValid(Id, x86RepLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "invalid x86 REP completion LowIR contract");
          continue;
        }
        if (isX86SgxIntrinsic(Id)) {
          if (!x86SgxShapeIsValid(Id, x86SgxLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "x86 SGX intrinsic has an invalid completion contract");
          continue;
        }
        if (isX86SystemStateIntrinsic(Id)) {
          if (!x86SystemStateShapeIsValid(Id,
                                          x86SystemStateLowShape(Op, TheArch)))
            llvm::report_fatal_error("x86 system state intrinsic has an "
                                     "invalid operand/output contract");
          continue;
        }
        if (Id == Intrinsic::X86HleState) {
          if (!x86HleShapeIsValid(x86HleLowShape(Op, TheArch)))
            llvm::report_fatal_error("invalid x86 HLE state contract");
          continue;
        }
        if (isX86VirtualizationIntrinsic(Id)) {
          if (!x86VirtualizationShapeIsValid(
                  Id, x86VirtualizationLowShape(Op, TheArch)))
            llvm::report_fatal_error("x86 virtualization intrinsic has an "
                                     "invalid operand/output contract");
          continue;
        }
        if (Id == Intrinsic::X86Invalidate) {
          if (!intrinsicX86InvalidateShapeIsValid(
                  Id, x86InvalidateLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "x86 invalidation intrinsic has an invalid operand/output "
                "contract");
          continue;
        }
        if (Id == Intrinsic::X86MsrAccess) {
          if (!intrinsicX86MsrAccessShapeIsValid(
                  Id, x86MsrAccessLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "x86 MSR access intrinsic has an invalid operand/output "
                "contract");
          continue;
        }
        if (Id == Intrinsic::X86RequireDivPrecondition) {
          if (!intrinsicX86DivPreconditionShapeIsValid(
                  Id, x86DivPreconditionLowShape(Op, TheArch)))
            llvm::report_fatal_error(
                "x86 divide precondition has an invalid operand/output "
                "contract");
          continue;
        }
        if (isPdepPextIntrinsic(Id)) {
          if (!intrinsicPdepPextShapeIsValid(Id, pdepPextLowShape(Op)))
            llvm::report_fatal_error(
                "PDEP/PEXT intrinsic has an invalid operand/output contract");
          continue;
        }
        if (Id == Intrinsic::X86FPClass) {
          if (HasExplicitAddressSpace)
            llvm::report_fatal_error(
                "intrinsic does not support a memory address space");
          if (Op.NumInputs != 5 || !Op.Inputs[1].isConst() ||
              !Op.Inputs[4].isConst() ||
              (Op.Inputs[1].Offset & ~UINT64_C(0x03)) != 0 ||
              !intrinsicX86FPClassShapeIsValid(
                  Op.NumInputs, Op.Output.Size,
                  static_cast<uint8_t>(Op.Inputs[1].Offset), Op.Inputs[1].Size,
                  Op.Inputs[2].Size, Op.Inputs[3].Size, Op.Inputs[4].Size))
            llvm::report_fatal_error(
                "x86 FPClass intrinsic has an invalid operand/output shape");
          continue;
        }
        if (isX86VP4DPIntrinsic(Id)) {
          if (!intrinsicX86VP4DPShapeIsValid(
                  Id, Op.NumInputs, Op.Output.Size,
                  Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
                  Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
                  Op.NumInputs > 3 ? Op.Inputs[3].Size : 0,
                  Op.NumInputs > 4 ? Op.Inputs[4].Size : 0,
                  Op.NumInputs > 5 ? Op.Inputs[5].Size : 0) ||
              !Op.Inputs[3].isConst() ||
              (!Op.Inputs[4].isReg() && !Op.Inputs[4].isConst()) ||
              !Op.Inputs[5].isConst() || Op.Inputs[3].Offset > 28 ||
              (Op.Inputs[3].Offset & 3) != 0 || Op.Inputs[5].Offset > 1)
            llvm::report_fatal_error(
                "x86 VP4DP intrinsic has an invalid operand/output shape");
          continue;
        }
        const bool IsDefaultString =
            !HasExplicitAddressSpace && isX86StringIntrinsic(Id);
        if (IsDefaultString && !intrinsicStringShapeIsValid(
                                   Id, Op.NumInputs, Op.Output.Size,
                                   Op.NumInputs > 1 ? Op.Inputs[1].Size : 0))
          llvm::report_fatal_error(
              "x86 string intrinsic has an invalid operand/output shape");
        const bool IsMemoryIntrinsic = intrinsicSupportsMemoryAddressSpace(Id);
        if (HasExplicitAddressSpace && !IsMemoryIntrinsic)
          llvm::report_fatal_error(
              "intrinsic does not support a memory address space");
        const bool IsDefaultRegisterForm =
            !HasExplicitAddressSpace &&
            intrinsicDefaultRegisterShapeIsValid(
                Id, Op.NumInputs, Op.Output.Size,
                Op.NumInputs > 1 ? Op.Inputs[1].Size : 0);
        if (IsMemoryIntrinsic && !IsDefaultString && !IsDefaultRegisterForm &&
            !intrinsicMemoryAddressSpaceShapeIsValid(
                Id, Op.NumInputs, Op.Output.Size,
                Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
                Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
                Op.NumInputs > 3 ? Op.Inputs[3].Size : 0))
          llvm::report_fatal_error(
              "memory intrinsic has an invalid operand/output shape");
      }
    }
  NextVarId = 0;
  // Record the original binding while a captured register target still
  // names its slot. Keep the indirect call and its actual return value.
  llvm::SmallVector<MIPSImportedPointer, 2> ImportedPointers;
  llvm::SmallVector<MIPSImportedBuffer, 2> ImportedBuffers;
  NextCallSiteId = 1;
  StackSlots.clear();
  RegVarMap.clear();
  TempVarMap.clear();

  // A callee-cleanup call changes the frame cursor as well as stack
  // SSA. Compute both from the same import observation, including calls
  // through an ABI-preserved register, without reloading the import slot.
  ImportedCallSlotFacts CachedImports;
  if (Image && Image->Arch == TheArch && Image->abiFormat() == Fmt) {
    const auto Fixed = [&](va_t Address) {
      return (CallEntryIntegerArguments &&
              CallEntryIntegerArguments->count(Address)) ||
             (CallEntryArgumentCounts &&
              CallEntryArgumentCounts->count(Address) &&
              (!CallEntryVariadicArguments ||
               !CallEntryVariadicArguments->count(Address))) ||
             (CallEntryStackSlots && CallEntryStackSlots->count(Address)) ||
             (CalleePopMap && CalleePopMap->count(Address));
    };
    const bool HasFixed =
        (CallEntryIntegerArguments && !CallEntryIntegerArguments->empty()) ||
        (CallEntryArgumentCounts && !CallEntryArgumentCounts->empty()) ||
        (CallEntryStackSlots && !CallEntryStackSlots->empty()) ||
        (CalleePopMap && !CalleePopMap->empty());
    const std::map<va_t, FloatingCallArguments> NoFloating;
    using Check = llvm::function_ref<bool(va_t)>;
    CachedImports = importedCallSlotFacts(
        Low, *Image,
        CallEntryFloatingArguments ? *CallEntryFloatingArguments : NoFloating,
        CallArgumentSources, HasFixed ? Check(Fixed) : Check(),
        [&](va_t Slot) -> unsigned {
          if ((UserPrototypeCallees && UserPrototypeCallees->count(Slot)) ||
              (CallEntryFloatingArguments &&
               CallEntryFloatingArguments->count(Slot)) ||
              (CallEntryVariadicArguments &&
               CallEntryVariadicArguments->count(Slot)))
            return 0;
          const auto &TRI = getTargetRegInfo(TheArch);
          const auto Layout = TRI.sourceIntegerArgumentLayout(Fmt);
          const unsigned Word = TRI.PointerSize;
          // Use the bound integer ABI, including an import counted by
          // the platform tables when no SDK is installed. Its words fix
          // the argument carriers, not the length of the transfer.
          unsigned N = 0;
          if (Layout.Registers.empty()) {
            if (!CalleePopMap)
              return 0;
            const auto It = CalleePopMap->find(Slot);
            if (It == CalleePopMap->end() || It->second <= 0 ||
                It->second % Word)
              return 0;
            N = It->second / Word;
          } else {
            if (CallEntryArgumentCounts)
              if (auto It = CallEntryArgumentCounts->find(Slot);
                  It != CallEntryArgumentCounts->end()) {
                if (It->second <= 0)
                  return 0;
                N = It->second;
              }
            if (CallEntryIntegerArguments)
              if (auto It = CallEntryIntegerArguments->find(Slot);
                  It != CallEntryIntegerArguments->end()) {
                const auto &Params = It->second.Parameters;
                if ((N && Params.size() != N) ||
                    Params.size() > Layout.Registers.size())
                  return 0;
                N = Params.size();
                for (unsigned I = 0; I < N; ++I)
                  if (Params[I].Kind != SourceABICarrierKind::IntegerRegister ||
                      Params[I].Register != Layout.Registers[I] ||
                      Params[I].Bytes != Word)
                    return 0;
              }
            if (N > Layout.Registers.size())
              return 0;
          }
          return importBytePointerCount(*Image, Slot, N) ? N * Word : 0;
        });
    CachedImports.Calls.insert(MIPSImports.begin(), MIPSImports.end());
  }
  const auto PopAt = [&](va_t Target) -> uint32_t {
    if (CalleePopMap)
      if (auto It = CalleePopMap->find(Target); It != CalleePopMap->end())
        return It->second;
    return 0;
  };
  std::map<const LowOp *, uint32_t> CallPops;
  if ((CalleePopMap && !CalleePopMap->empty()) ||
      (TheArch == Arch::X86 && Low.RegistrationStates))
    for (const auto &Block : Low.Blocks)
      for (const auto &[Index, Op] : llvm::enumerate(Block.Ops)) {
        if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
            !Op.NumInputs)
          continue;
        if (TheArch == Arch::X86 && Low.RegistrationStates)
          if (auto Pop = registrationCallStackPop(Low, Block, Op)) {
            CallPops.emplace(&Op, *Pop);
            continue;
          }
        if (Op.Inputs[0].isConst()) {
          if (auto Pop = PopAt(Op.Inputs[0].Offset))
            CallPops.emplace(&Op, Pop);
        } else if (auto It = CachedImports.Calls.find({Block.Id, Index});
                   It != CachedImports.Calls.end()) {
          if (auto Pop = PopAt(It->second))
            CallPops.emplace(&Op, Pop);
        }
      }
  analyzeStack(Low, CallPops);

  // ARM ELF literal relocations proved at their ADD outputs
  // (LowToMedARM.cpp).
  using OccurrenceKey = std::pair<va_t, int>;
  const RelativeLiteralOutputs RelativeLiterals =
      armRelativeLiteralOutputs(Low, TheArch, Fmt);
  const std::map<OccurrenceKey, uint64_t> PoolNumbers =
      armPoolNumbers(Low, TheArch);
  const auto ZeroExtendedAddresses =
      x86ZeroExtendedAddressOutputs(Low, TheArch);

  if (!LinuxCalls && Image && Fmt == BinaryFormat::ELF &&
      (TheArch == Arch::X86 || TheArch == Arch::X64))
    LinuxCalls = x86LinuxCalls(*Image);
  MedFunc Func;
  Func.AnalysisOnly = SourceLow.AnalysisOnly || Low.AnalysisOnly ||
                      std::any_of(Low.JumpTables.begin(), Low.JumpTables.end(),
                                  [](const auto &T) { return T.AnalysisOnly; });
  Func.Entry = Low.Entry;
  Func.Name = Low.Name;
  Func.JumpTables = Low.JumpTables;
  Func.JumpTables.insert(Func.JumpTables.end(), Low.ValueDispatches.begin(),
                         Low.ValueDispatches.end());
  Func.ModuleAnalysisRoots = Low.ModuleAnalysisRoots;
  Func.CxxContinuationEntries = Low.CxxContinuationEntries;
  Func.UnsafeIndirectBranchAddresses = Low.UnsafeIndirectBranchAddresses;
  Func.CompleteLiftCoverage = Low.hasCompleteLiftCoverage();
  Func.TruncatedPathAddresses.insert(Low.TruncatedPathAddresses.begin(),
                                     Low.TruncatedPathAddresses.end());
  Func.ExceptionMetadata = Low.ExceptionMetadata;
  if (TheArch == Arch::AArch64 && Physical && Image && Low.ExceptionMetadata &&
      Low.ExceptionMetadata->Cxx && Low.ExceptionMetadata->GSCookie)
    Func.ArmCxxLocalBytes =
        seh_local_unwind::arm64CxxGuardFrame(*Image, SourceLow).value_or(0);
  Func.SEHTerminationFrameBytes = collectLowSEHTerminationFrames(Low, TheArch);
  Func.SEHHomedArguments = collectLowSEHHomedArguments(Low, TheArch);
  Func.EntryMachineFrameBytes = x64EntryMachineFrameBytes(Low, TheArch);
  Func.RegistrationStates = Low.RegistrationStates;
  Func.RegistrationPhysicalFrame = PhysicalFrame;
  if (SEHPhysical)
    Func.RegistrationSEH4PhysicalFrame = std::move(SEHPhysical->Frame);
  Func.CalleePopBytes = Low.CalleePopBytes;
  Func.ConsumesX87Argument = Low.ConsumesX87Argument;
  Func.ReturnsNoX87Value = Low.ReturnsNoX87Value;
  Func.ForwardsArguments =
      CallArgumentForwarders && CallArgumentForwarders->count(Low.Entry);
  bool HasCall = false, HasReturn = false, AllX87Returns = true;
  for (const LowBlock &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops) {
      HasCall |= Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
      if (Op.Opcode == NdOp::RETURN) {
        HasReturn = true;
        AllX87Returns &=
            Op.NumInputs == 1 && Op.Inputs[0].isReg() &&
            Op.Inputs[0].Size == 10 &&
            getTargetRegInfo(TheArch).isX87StackReg(Op.Inputs[0].Offset);
      }
    }
  Func.ExplicitX87ReturnValue = HasReturn && AllX87Returns;
  if (KnownRegistrationFrameFacts &&
      KnownRegistrationFrameFacts->Entry == Low.Entry) {
    Func.RegistrationCallerCleanupABIComplete =
        KnownRegistrationFrameFacts->CallerCleanupABIComplete;
    Func.RegistrationCxxEntryPopBytes =
        KnownRegistrationFrameFacts->CxxEntryPopBytes;
    Func.RegistrationSEHEntryPopBytes =
        KnownRegistrationFrameFacts->SEHEntryPopBytes;
  } else {
    if (Low.RegistrationStates && Image)
      Func.RegistrationCallerCleanupABIComplete =
          hasCallerCleanupRegistrationABI(SourceLow, *Image);
    if (Low.ExceptionMetadata && Low.ExceptionMetadata->Cxx && Image)
      Func.RegistrationCxxEntryPopBytes =
          getCheckedX86RegistrationCxxParentABI(SourceLow, *Image);
    else if (Low.RegistrationStates && Low.CalleePopBytes && Image)
      Func.RegistrationSEHEntryPopBytes =
          getCheckedX86RegistrationSEHParentABI(SourceLow, *Image);
  }
  if (SourceCallHintsEnabled && Image && Fmt == BinaryFormat::MachO &&
      TheArch == Arch::AArch64 && Image->Arch == TheArch) {
    Func.RegisterCopyProjections = sourceRegisterCopies(*Image, Low);
    Func.ClassGetterCallFacts = sourceClassGetterCalls(*Image, Low);
  }

  // The bytes of argument registers written on every path from entry, per
  // block, for dispatcher and variadic calls of conventions that pass them
  // (MedCallConvention.h).  A call clobbers them.
  struct CallSetupState {
    CallSetupBytes Bytes{};
    // Bit I: above them the Ith may hold what an earlier call left.
    uint8_t Leftover = 0;
    // Bit I: some path writes the Ith.
    uint8_t Written = 0;

    static CallSetupState behindCall() { return {{}, uint8_t(~0u)}; }
    /// Whether the Ith holds what the function was entered with.
    bool untouched(size_t I) const { return !((Leftover | Written) >> I & 1); }
    /// Whether it does on some paths, where the function sets it on others.
    bool partlySet(size_t I) const {
      return !Bytes[I] && !(Leftover >> I & 1) && (Written >> I & 1);
    }
    bool operator==(const CallSetupState &) const = default;
  };
  static_assert(kTrackedArgSlots <= 8);
  std::vector<CallSetupState> CallSetupIn;
  const CallArgumentConvention *Convention =
      callArgumentConvention(TheArch, Fmt);
  const TargetRegInfo &ConventionRegs = getTargetRegInfo(TheArch);
  std::optional<uint64_t> PointerResult;
  if (TheArch == Arch::M68K && Fmt == BinaryFormat::ELF) {
    if (BoundEntry)
      PointerResult = BoundEntry->PointerResultRegister;
    else if (CallEntryIntegerArguments)
      if (const auto It = CallEntryIntegerArguments->find(Low.Entry);
          It != CallEntryIntegerArguments->end())
        PointerResult = It->second.PointerResultRegister;
  }
  const llvm::ArrayRef<uint64_t> ArgRegs = ConventionRegs.integerParamRegs(Fmt);
  const size_t ArgSlots = std::min<size_t>(ArgRegs.size(), kTrackedArgSlots);
  CallSetupState AllArgs;
  std::fill_n(AllArgs.Bytes.begin(), ArgSlots,
              static_cast<uint8_t>(ConventionRegs.FullRegWidth));
  const bool TrackDispatchArgs =
      HasCall && Convention &&
      ((Convention->DispatcherTargetRegister && CallDispatchThunks &&
        !CallDispatchThunks->empty()) ||
       (Convention->VariadicFromSummary && CallVariadicFrom &&
        !CallVariadicFrom->empty()) ||
       (Convention->VariadicImportArgumentsInRegisters && Image) ||
       (CallEntryVariadicArguments && !CallEntryVariadicArguments->empty()) ||
       (CallSiteVariadicArguments && !CallSiteVariadicArguments->empty()) ||
       // A call through a function-pointer variable passes what its caller
       // set in a slot the variable's first routine ignores (bindCall).
       (CallArgumentSources && !CallArgumentSources->empty()));
  // The low bytes a masked merge writes, by block and operation.
  std::vector<std::map<size_t, uint8_t>> MergeWrites;
  const auto StepCallSetup = [&](CallSetupState &Setup, const LowOp &Op,
                                 size_t InBlock, size_t Index) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      Setup = CallSetupState::behindCall();
      return;
    }
    const NdVar &V = Op.Output;
    if (!V.isReg())
      return;
    for (size_t I = 0; I < ArgSlots; ++I)
      if (V.Offset >= ArgRegs[I] &&
          V.Offset < ArgRegs[I] + ConventionRegs.FullRegWidth) {
        Setup.Written |= static_cast<uint8_t>(1u << I);
        // `sete dl` keeps the rest of RDX: the call passes that of the
        // function's own parameter, but not what a call left there.
        uint64_t Written = V.Size;
        if (const auto Merge = MergeWrites[InBlock].find(Index);
            Merge == MergeWrites[InBlock].end()) {
          if (V.Size >= ConventionRegs.FullRegWidth ||
              ConventionRegs.writeZeroExtends(V.Offset, V.Size))
            Setup.Leftover &= static_cast<uint8_t>(~(1u << I));
        } else if ((Setup.Leftover >> I) & 1) {
          Written = Merge->second;
        }
        Setup.Bytes[I] = static_cast<uint8_t>(std::max<uint64_t>(
            Setup.Bytes[I], std::min<uint64_t>(V.Offset - ArgRegs[I] + Written,
                                               ConventionRegs.FullRegWidth)));
        return;
      }
  };
  if (TrackDispatchArgs) {
    MergeWrites.resize(Low.Blocks.size());
    for (size_t B = 0; B < Low.Blocks.size(); ++B) {
      std::set<size_t> MergeReads;
      findMaskedMerges(Low.Blocks[B], MergeWrites[B], MergeReads);
    }
    CallSetupIn.assign(Low.Blocks.size(), AllArgs);
    CallSetupIn.front() = {};
  }
  if (TrackDispatchArgs &&
      (Low.Blocks.size() > 1 || !Low.Blocks.front().Preds.empty())) {
    llvm::DenseMap<int, size_t> IndexOf;
    IndexOf.reserve(Low.Blocks.size());
    for (const auto &[B, Block] : llvm::enumerate(Low.Blocks))
      IndexOf[Block.Id] = B;
    // Follow the edges used for the meet, including a back edge to the
    // entry. A block need only run again when its input changes.
    struct Readers {
      llvm::SmallVector<size_t, 2> Blocks;
      bool Queued = true;
    };
    std::vector<Readers> Next(Low.Blocks.size());
    std::deque<size_t> Work;
    for (size_t B = 0; B < Low.Blocks.size(); ++B) {
      bool AnyPred = false;
      for (int P : Low.Blocks[B].Preds)
        if (auto It = IndexOf.find(P); It != IndexOf.end()) {
          Next[It->second].Blocks.push_back(B);
          AnyPred = true;
        }
      if (B != 0 && !AnyPred)
        CallSetupIn[B] = CallSetupState::behindCall();
      Work.push_back(B);
    }
    while (!Work.empty()) {
      const size_t B = Work.front();
      Work.pop_front();
      Next[B].Queued = false;
      if (Next[B].Blocks.empty())
        continue;
      CallSetupState Out = CallSetupIn[B];
      for (const auto &[O, Op] : llvm::enumerate(Low.Blocks[B].Ops))
        StepCallSetup(Out, Op, B, O);
      // The guaranteed bytes can only shrink and the possibilities only
      // grow. Meeting a later output subsumes this block's earlier one.
      for (size_t S : Next[B].Blocks) {
        CallSetupState &In = CallSetupIn[S];
        const CallSetupState Before = In;
        for (size_t I = 0; I < ArgSlots; ++I)
          In.Bytes[I] = std::min(In.Bytes[I], Out.Bytes[I]);
        In.Leftover |= Out.Leftover;
        In.Written |= Out.Written;
        if (In != Before && !Next[S].Queued) {
          Work.push_back(S);
          Next[S].Queued = true;
        }
      }
    }
  }
  // What is set for a call through a variable that may change, or through a
  // dispatcher, for the few functions that make one.
  std::optional<CallArgumentSetups> ArgumentSetups;
  const auto Setups = [&]() -> CallArgumentSetups & {
    if (!ArgumentSetups)
      ArgumentSetups.emplace(
          Low.Blocks, ConventionRegs, Fmt, [&](const LowOp &Call) {
            if (!CallMayWriteGPRs || !Call.Inputs[0].isConst())
              return false;
            const auto Writes = CallMayWriteGPRs->find(Call.Inputs[0].Offset);
            return Writes != CallMayWriteGPRs->end() &&
                   !(Writes->second & kNumberResultBit);
          });
    return *ArgumentSetups;
  };
  // Whether the function writes a vector register that can hold an argument.
  std::optional<bool> WritesNumbers;
  const auto MayPassNumbers = [&] {
    if (!WritesNumbers) {
      const auto Numbers = ConventionRegs.floatingParamRegs(Fmt);
      WritesNumbers = llvm::any_of(Low.Blocks, [&](const LowBlock &Block) {
        return llvm::any_of(Block.Ops, [&](const LowOp &Op) {
          return Op.Output.isReg() &&
                 llvm::is_contained(Numbers, Op.Output.Offset);
        });
      });
    }
    return *WritesNumbers;
  };
  // Counts in DispatchCallSetup the registers of a call that some paths set
  // and others leave as the function was entered with them, where Setup tells
  // that they are set for the call alone or still hold that parameter, changed:
  // `if (tagged && !(p &= ~3)) return; hook(p)` tests p before it passes it.
  const auto CountPartlySet = [&](const CallArgumentSetup &Setup,
                                  const CallSetupState &State) {
    for (size_t I = 0; I < ArgSlots; ++I)
      if (State.partlySet(I) && (((Setup.SetForCall | Setup.Entered) >> I) & 1))
        DispatchCallSetup[I] =
            static_cast<uint8_t>(ConventionRegs.FullRegWidth);
  };
  // Leaves in DispatchCallSetup and in the Vectors of VariableCallSetup the
  // arguments of the dispatcher call at op Index of Block, whose registers hold
  // what State says.  A register set for the call alone is one, and so are the
  // positions below it.  One that served something else first, as the R9 a
  // caller loads its port number through, is one only where each position below
  // holds something: what this function set there, or a parameter of its own it
  // left in place.  Those reach up to the last register it reads.
  const auto KeepDispatcherArguments = [&](const LowBlock &Block, size_t Index,
                                           const CallSetupState &State) {
    VariableCallSetup = {};
    const bool Positional = Convention->PositionalArgumentSlots;
    const auto End = DispatchCallSetup.begin() + ArgSlots;
    const auto Gap = std::find(DispatchCallSetup.begin(), End, 0);
    const auto Slots = llvm::seq<size_t>(0, ArgSlots);
    if (std::all_of(Gap, End, [](uint8_t Bytes) { return Bytes == 0; }) &&
        llvm::none_of(Slots, [&](size_t I) { return State.partlySet(I); }) &&
        !(Positional && MayPassNumbers()))
      return;
    size_t Parameters = ArgSlots;
    if (CallEntryReadGPRs)
      if (const auto Reads = CallEntryReadGPRs->find(Low.Entry);
          Reads != CallEntryReadGPRs->end())
        while (Parameters && !Reads->second[ArgRegs[Parameters - 1] / 8])
          --Parameters;
    CallArgumentSetup Setup = Setups().at(Block, Index);
    CountPartlySet(Setup, State);
    if (passesResult(Setup, Positional))
      Setup.Vectors[0] = ConventionRegs.FPABIRegWidth;
    std::array<uint8_t, CallArgumentSetup::kRegisters> Numbers{};
    size_t Count = 0;
    bool Filled = true;
    for (size_t I = 0; I < ArgSlots; ++I) {
      if (Positional)
        Numbers[I] = numberInSlot(Setup, I, DispatchCallSetup[I] != 0);
      const uint8_t ForCall =
          Numbers[I] ? Setup.VectorsForCall : Setup.SetForCall;
      if (!Numbers[I] && !DispatchCallSetup[I]) {
        Filled &= I < Parameters && ((Setup.Held >> I) & 1);
      } else if (Filled || ((ForCall >> I) & 1)) {
        Count = I + 1;
        Filled = true;
      }
    }
    // Setting none, it may hand on the registers it was entered with below the
    // first it wrote, and nothing says how many: the call stops at them.
    if (!Count) {
      size_t First = 0;
      while (First < ArgSlots && State.untouched(First))
        ++First;
      if (First == ArgSlots || DispatchCallSetup[First])
        return;
    }
    std::fill(DispatchCallSetup.begin() + Count, DispatchCallSetup.end(), 0);
    std::copy_n(Numbers.begin(), Count, VariableCallSetup.Vectors.begin());
  };
  // A Win64 wrapper can take a stack argument and forward a whole suffix
  // of its register parameters to a local variadic prologue. The entry
  // summary includes those reads (settleX64HomeSpills). A tail transfer
  // can additionally replace low bytes of a word supplied by the caller.
  std::optional<X64VariadicTail> VariadicTail;
  if (TheArch == Arch::X64 && Fmt == BinaryFormat::COFF && CallVariadicFrom)
    if (const auto It = CallVariadicFrom->find(Low.Entry);
        It != CallVariadicFrom->end() && It->second > 0)
      VariadicTail =
          x64VariadicTail(CallRegisterBodyView(Low), Low.Entry, It->second);
  const bool TraceVariadicInputs =
      TheArch == Arch::X64 && Fmt == BinaryFormat::COFF && CallVariadicFrom &&
      !CallVariadicFrom->empty() && Low.Blocks.size() > 1 &&
      lowBlocksShowEveryEntry(CallRegisterBodyView(Low)) &&
      llvm::none_of(Low.Blocks, [](const LowBlock &B) {
        return !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty();
      });
  const auto KeepVariadicArguments = [&](va_t Target, bool Tail,
                                         const CallSetupState &State) {
    const bool Passes = Tail && VariadicTail && VariadicTail->Target == Target;
    if (Low.Blocks.size() != 1 && (Tail ? !Passes : !TraceVariadicInputs))
      return;
    const auto From = CallVariadicFrom->find(Target);
    if (From == CallVariadicFrom->end() || From->second <= 0 ||
        static_cast<size_t>(From->second) >= ArgSlots)
      return;
    if (Tail) {
      // A forwarding jump has the same open suffix as the prologue
      // receiving it. Its callers determine how many words are available.
      const auto Own = CallVariadicFrom->find(Low.Entry);
      if (Own == CallVariadicFrom->end() || Own->second != From->second)
        return;
    } else {
      if (!CallEntryStackArgs || !CallEntryReadGPRs)
        return;
      const auto Stack = CallEntryStackArgs->find(Low.Entry);
      const auto Reads = CallEntryReadGPRs->find(Low.Entry);
      if (Stack == CallEntryStackArgs->end() ||
          Stack->second <= static_cast<int>(ArgSlots) ||
          Reads == CallEntryReadGPRs->end())
        return;
      for (size_t I = From->second; I < ArgSlots; ++I)
        if (Reads->second[ArgRegs[I] / 8] != ConventionRegs.FullRegWidth)
          return;
    }
    for (size_t I = From->second; I < ArgSlots; ++I)
      if (!State.untouched(I) &&
          !(Passes && ((VariadicTail->Partial >> (ArgRegs[I] / 8)) & 1)))
        return;
    std::fill(DispatchCallSetup.begin() + From->second,
              DispatchCallSetup.begin() + ArgSlots,
              ConventionRegs.FullRegWidth);
  };
  size_t LowBlockIndex = 0;
  size_t CallTargetWork = limits::ir::kSourceFrameAnalysisRemaining;
  size_t CallbackWork = limits::ir::kConstantRegisterCallOperations;
  X86LinuxCalls::UnchangedGPRs CallbackTransit;
  bool HasMixedEfiCall = false;

  std::map<ImportedCallSlotFacts::Operation, MedVar> ImportSnapshots;
  for (const auto &[Load, Definition] : CachedImports.Reloads) {
    const ImportedCallSlotFacts::Operation Producer{Definition.BlockId,
                                                    Definition.OperationIndex};
    if (ImportSnapshots.count(Producer))
      continue;
    MedVar Snapshot;
    Snapshot.Kind = MedVar::Temp;
    Snapshot.Id = allocVarId();
    Snapshot.Size = Definition.Output.Size;
    Snapshot.TheArch = TheArch;
    ImportSnapshots.emplace(Producer, Snapshot);
  }

  // The SMC Calling Convention's argument registers some operation of the
  // routine writes, besides its SMC and HVC #0 calls and the results each
  // binds at its own address.
  std::optional<std::set<uint64_t>> WrittenSmcccArguments;
  std::optional<std::map<const LowOp *, uint64_t>> SmcccSelectors;
  const auto writtenSmcccArguments = [&]() -> const std::set<uint64_t> & {
    if (WrittenSmcccArguments)
      return *WrittenSmcccArguments;
    WrittenSmcccArguments.emplace();
    std::set<va_t> Calls;
    std::set<uint64_t> Arguments;
    for (const auto &Block : Low.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
            Op.Inputs[0].isConst() && Op.Inputs[1].isConst())
          for (const uint64_t Register : smcccArgumentRegisters(
                   TheArch, static_cast<Intrinsic>(Op.Inputs[0].Offset),
                   Op.Inputs[1].Offset)) {
            Calls.insert(Op.Addr);
            Arguments.insert(Register);
          }
    for (const auto &Block : Low.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Output.isReg() && !Calls.count(Op.Addr))
          for (const uint64_t Register : Arguments)
            if (Op.Output.Offset >= Register && Op.Output.Offset < Register + 8)
              WrittenSmcccArguments->insert(Register);
    return *WrittenSmcccArguments;
  };

  // The register a Go write barrier returns its buffer space in, where this
  // function is one that returns some (goWriteBarrierResult).  Its return
  // hands that register back, where every later stage reads the platform's
  // result register: a copy before each RETURN gives it the value.  A
  // barrier that jumps to another returns that one's space as it comes.
  std::optional<uint64_t> GoBarrierResult;
  if (Image)
    if (const GoWriteBarrier *Barrier = goWriteBarrierAt(*Image, Low.Entry))
      GoBarrierResult = goWriteBarrierResult(TheArch, Barrier->Kind);

  // System V's AL at each call, across the function's blocks.
  std::optional<LowByteConstantsAtCalls> VariadicVectorCounts;
  if (Convention && Convention->VariadicVectorCountRegister)
    VariadicVectorCounts.emplace(
        Low.Blocks, *Convention->VariadicVectorCountRegister,
        !Low.Blocks.empty() && Low.Blocks.front().StartAddr == Low.Entry &&
            lowBlocksShowEveryEntry(CallRegisterBodyView(Low)));

  // The shadow transfers are proved from the instruction boundaries,
  // not from a runtime call signature. LLVMC projects source returns too,
  // even though it disables discovery of runtime call hints.
  const auto ShadowStack =
      Image && TheArch == Arch::AArch64 && SourceReturnProjectionEnabled
          ? detail::shadowCallStackAccesses(*Image, Low)
          : detail::ShadowCallStackAccesses();
  detail::I386LinuxStackCall IRQ;
  llvm::ArrayRef<LowOp> IRQ64;
  if (LinuxCalls && Image && SourceReturnProjectionEnabled &&
      (TheArch == Arch::X86 ||
       (TheArch == Arch::X64 && Func.Name == "common_interrupt" &&
        LinuxCalls->Direct.contains(Func.Entry))) &&
      !BoundEntry && !Func.SourceTypeHint &&
      (!SourceEntryTypeHints || !SourceEntryTypeHints->contains(Func.Entry)) &&
      (!UserPrototypeCallees || !UserPrototypeCallees->contains(Func.Entry))) {
    auto HasSiteHint = [&](const LowOp &Op) {
      if (!SourceCallSiteHints)
        return false;
      const auto Key = sourceCallOccurrenceKey(Op);
      return Key && SourceCallSiteHints->contains(*Key);
    };
    if (TheArch == Arch::X86) {
      IRQ = detail::i386LinuxStackCall(Low, *LinuxCalls);
      if (IRQ.Call && HasSiteHint(*IRQ.Call))
        IRQ = {};
    } else {
      IRQ64 = detail::x64LinuxIRQStack(
          Low, [&](const LowOp &Op, llvm::StringRef Name) {
            if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
                !Op.Inputs[0].isConst() || HasSiteHint(Op))
              return false;
            const auto Target = Op.Inputs[0].Offset;
            const auto *S = Image->findSymbolAt(Target);
            return S && S->Origin == NameOrigin::Stated &&
                   !S->IsBoundaryGuess && S->IsFunc && S->Name == Name &&
                   S->Size && Image->isCodeRange(Target, S->Size) &&
                   !Image->functionHasBytePatch(Target) &&
                   (!UserPrototypeCallees ||
                    !UserPrototypeCallees->contains(Target)) &&
                   (!SourceEntryTypeHints ||
                    !SourceEntryTypeHints->contains(Target));
          });
    }
  }
  llvm::SmallVector<va_t, 2> LinuxWideSites;
  std::optional<std::map<const LowOp *, uint64_t>> XenSelectors;
  auto ShadowAccess = ShadowStack.begin();
  Func.Blocks.reserve(Low.Blocks.size());
  for (const auto &LB : Low.Blocks) {
    CallSetupState CallSetup =
        TrackDispatchArgs ? CallSetupIn[LowBlockIndex] : CallSetupState{};
    ++LowBlockIndex;
    MedBlock MB;
    MB.Id = LB.Id;
    MB.StartAddr = LB.StartAddr;
    MB.EndAddr = LB.EndAddr;
    MB.Succs = LB.Succs;
    MB.Preds = LB.Preds;
    MB.ExceptionalSuccs = LB.ExceptionalSuccs;
    MB.ExceptionalPreds = LB.ExceptionalPreds;

    // Most operations have one MedIR instruction. Expansion can still
    // grow the block, so no reference may survive an insertion.
    MB.Ops.reserve(LB.Ops.size());
    PreSSAMedCallTargets CallTargets(TheArch, Image);
    std::optional<m68k::LoopTargets> LoopTargets;
    size_t BoundaryIndex = 0;
    for (size_t LowOpIndex = 0; LowOpIndex < LB.Ops.size(); ++LowOpIndex) {
      if (&LB.Ops[LowOpIndex] == IRQ64.data()) {
        MedOp Native;
        Native.Opcode = NdOp::INTRINSIC;
        Native.Addr = IRQ64.front().Addr;
        Native.addInput(MedVar::makeConst(
            static_cast<unsigned>(Intrinsic::X86LinuxStackCall), 2));
        for (auto Reg : {x86reg::R11, x86reg::RBX, x86reg::RBP})
          Native.addInput(ndVarToMedVar(NdVar::reg(Reg, 8)));
        LowOpIndex += IRQ64.size() - 1;
        MB.Ops.push_back(std::move(Native));
        continue;
      }
      if (IRQ.Call && (&LB.Ops[LowOpIndex] == IRQ.Read ||
                       &LB.Ops[LowOpIndex] == IRQ.Exchange)) {
        const bool Read = &LB.Ops[LowOpIndex] == IRQ.Read;
        MedOp Native;
        Native.Opcode = NdOp::INTRINSIC;
        Native.Addr = Read ? IRQ.Read->Addr : IRQ.Call->Addr;
        const auto Id = Read ? Intrinsic::X86LinuxStackPointer
                             : Intrinsic::X86LinuxStackCall;
        Native.addInput(MedVar::makeConst(static_cast<unsigned>(Id), 2));
        if (Read) {
          Native.Output = ndVarToMedVar(IRQ.Read->Output);
        } else {
          // The physical CALL still pushes its continuation on the new
          // stack. Keep the dispatch and all live regparm inputs in a
          // single native statement; ESP is restored before the next op.
          for (auto Reg : {x86reg::RDI, x86reg::RBX, x86reg::RAX, x86reg::RDX})
            Native.addInput(ndVarToMedVar(NdVar::reg(Reg, 4)));
          if (IRQ.Read)
            Native.addInput(ndVarToMedVar(NdVar::reg(x86reg::RCX, 4)));
          LowOpIndex += IRQ.Restore - IRQ.Exchange;
        }
        MB.Ops.push_back(std::move(Native));
        continue;
      }
      if (ShadowAccess != ShadowStack.end() &&
          ShadowAccess->First == &LB.Ops[LowOpIndex]) {
        MedOp Transfer;
        Transfer.Opcode = NdOp::INTRINSIC;
        Transfer.Addr = ShadowAccess->First->Addr;
        Transfer.addInput(
            MedVar::makeConst(static_cast<unsigned>(ShadowAccess->Id), 2));
        const auto Link = ndVarToMedVar(NdVar::reg(a64reg::X30, 8));
        if (ShadowAccess->Id == Intrinsic::A64_ShadowCallStackPush)
          Transfer.addInput(Link);
        else
          Transfer.Output = Link;
        MB.Ops.push_back(std::move(Transfer));
        LowOpIndex += ShadowAccess->Count - 1;
        ++ShadowAccess;
        continue;
      }
      std::optional<LowOp> ResolvedCall;
      std::optional<MedCallTarget> CachedTarget;
      if (const auto &Call = LB.Ops[LowOpIndex];
          QualifyMIPSReturns && Call.Opcode == NdOp::CALL && Call.NumInputs &&
          Call.Inputs[0].isConst())
        if (!Image || !qualifiedMIPSCallTarget(*Image, LB, LowOpIndex,
                                               Call.Inputs[0].Offset))
          throw LowToMedConversionError(
              "MIPS direct call target has conflicting or unknown instruction "
              "mode");
      // Preserve the physical CALL edge in LowIR. The thunk consumes
      // its dispatch register, not an ordinary C argument. Put that
      // read before SSA and use the same slot and argument proofs as a
      // native indirect call. SP inside the stub is not the caller's SP.
      const auto &Physical = LB.Ops[LowOpIndex];
      if (TheArch == Arch::M68K && Image && Image->IsRelocatable)
        if (const auto *Address = m68k::checkedAddress(LB, LowOpIndex)) {
          const auto Target =
              CallTargets.resolve(MB, ndVarToMedVar(*Address), &CallTargetWork);
          if (Target &&
              ((!Target->ThroughSlot && Target->addressesImage(true) &&
                !(Target->Address & 1)) ||
               m68k::immutableImportSlot(*Image, *Target)))
            continue;
        }
      if (LinuxCalls && SourceReturnProjectionEnabled && Image &&
          Physical.Opcode == NdOp::CALL && Physical.NumInputs == 1 &&
          Physical.Inputs[0].isConst()) {
        const auto Address = Physical.Inputs[0].Offset;
        if (const auto Reg = x86LinuxRetpolineRegister(*Image, Address);
            Reg && *Reg != x86reg::RSP &&
            (!UserPrototypeCallees || !UserPrototypeCallees->count(Address))) {
          const auto Site = sourceCallOccurrenceKey(Physical);
          if (!Site || !SourceCallSiteHints ||
              !SourceCallSiteHints->count(*Site)) {
            ResolvedCall = Physical;
            ResolvedCall->Opcode = NdOp::INDIR_CALL;
            ResolvedCall->Inputs[0] =
                NdVar::reg(*Reg, ConventionRegs.PointerSize);
          }
        }
      }
      if (const LowOp &Call = ResolvedCall ? *ResolvedCall : Physical;
          Image && !isPowerPC64ELFv1(TheArch) &&
          Call.Opcode == NdOp::INDIR_CALL && Call.NumInputs == 1 &&
          !Call.Inputs[0].isConst()) {
        CachedTarget = CallTargets.resolve(MB, ndVarToMedVar(Call.Inputs[0]),
                                           &CallTargetWork);
        const auto OriginalSite = sourceCallOccurrenceKey(Call);
        if (!CachedTarget && OriginalSite && !Image->IsRelocatable) {
          if (!ScalarCallTargets)
            ScalarCallTargets = constantRegisterCallTargets(Low);
          if (const auto Target = ScalarCallTargets->find(*OriginalSite);
              Target != ScalarCallTargets->end())
            CachedTarget = MedCallTarget{Target->second, false};
        }
        const bool AnalystSite = OriginalSite && SourceCallSiteHints &&
                                 SourceCallSiteHints->count(*OriginalSite);
        if (!CachedTarget && !AnalystSite && OriginalSite &&
            TheArch == Arch::M68K && SourceCalleeFunctions &&
            Call.Inputs[0].isReg()) {
          if (!LoopTargets)
            LoopTargets = m68k::loopRegisterTargets(
                *Image, Low, LB, *SourceCalleeFunctions, CallTargetWork);
          if (const auto It = LoopTargets->find(Call.Inputs[0].Offset);
              It != LoopTargets->end())
            CachedTarget = MedCallTarget{It->second, false};
        }
        if (CachedTarget && !CachedTarget->ThroughSlot && !AnalystSite) {
          const auto Target = qualifiedMIPSCallTarget(*Image, LB, LowOpIndex,
                                                      CachedTarget->Address);
          if (!Target)
            throw LowToMedConversionError(
                "MIPS recovered call target has conflicting or unknown "
                "instruction mode");
          CachedTarget->Address = *Target;
        }
        // A relocatable object's call takes the routine's contract too,
        // where the pointer is an address of the object's own
        // (MedCallTarget::addressesImage): left indirect, each backend would
        // have to bind an unknown callee's arguments to that routine late.
        if (CachedTarget && !CachedTarget->ThroughSlot && !AnalystSite &&
            CachedTarget->addressesImage(Image->IsRelocatable) &&
            Image->hasExecutableCodeOwnerAt(CachedTarget->Address)) {
          ResolvedCall = Call;
          ResolvedCall->Opcode = NdOp::CALL;
          ResolvedCall->Inputs[0] =
              NdVar::cst(CachedTarget->Address, Call.Inputs[0].Size);
        } else if (TheArch == Arch::M68K && CachedTarget && !AnalystSite &&
                   m68k::immutableImportSlot(*Image, *CachedTarget)) {
          // Constant INDIR_CALL operands name import storage. Retain its
          // binding without exposing the object's synthetic address.
          ResolvedCall = Call;
          ResolvedCall->Inputs[0] =
              NdVar::dataAddress(CachedTarget->Address, Call.Inputs[0].Size);
        }
      }
      // A MIPS target also requires the call instruction's mode contract.
      // The normalized slot address alone cannot authorize a mode change.
      if (const LowOp &Call = LB.Ops[LowOpIndex];
          Image && isMIPS(TheArch) && Call.Opcode == NdOp::INDIR_CALL &&
          Call.NumInputs >= 1 && Call.Inputs[0].isConst())
        if (auto It = Image->ConstantCodeSlots.find(Call.Inputs[0].Offset);
            It != Image->ConstantCodeSlots.end()) {
          const auto Target =
              qualifiedMIPSCallTarget(*Image, LB, LowOpIndex, It->second);
          if (!Target)
            throw LowToMedConversionError(
                "MIPS code slot target has conflicting or unknown instruction "
                "mode");
          ResolvedCall = Call;
          ResolvedCall->Opcode = NdOp::CALL;
          ResolvedCall->Inputs[0] = NdVar::cst(*Target, Call.Inputs[0].Size);
        }
      const LowOp &LOp = ResolvedCall ? *ResolvedCall : LB.Ops[LowOpIndex];
      while (BoundaryIndex < LB.InstructionBoundaries.size()) {
        const LowInstructionBoundary &Boundary =
            LB.InstructionBoundaries[BoundaryIndex];
        if (Boundary.FirstOp > LowOpIndex ||
            LowOpIndex - Boundary.FirstOp < Boundary.OpCount)
          break;
        ++BoundaryIndex;
      }
      // A stack probe touches the frame's pages and changes nothing the
      // program observes (StackProbeRoutines.inc): it lowers to nothing.
      const bool TailCall =
          BoundaryIndex < LB.InstructionBoundaries.size() &&
          LB.InstructionBoundaries[BoundaryIndex].FirstOp <= LowOpIndex &&
          LB.InstructionBoundaries[BoundaryIndex].Control ==
              LowInstructionControl::TailCall;
      if (Image && LOp.Opcode == NdOp::CALL && LOp.NumInputs > 0 &&
          LOp.Inputs[0].isConst() && !TailCall &&
          libc::stackProbeEffect(*Image, LOp.Inputs[0].Offset, StackProbes) ==
              libc::StackProbeEffect::Probe)
        continue;
      // A check through the loader's check slot normally leaves the
      // following call's arguments in place. On ARM32 the target is in R0
      // and R0-R3 may be clobbered. Where the guarded call sets them up
      // independently, bind the check before SSA so both calls see the
      // same target and the check address does not become an argument.
      bool ARMGuardCheck = false;
      if (Image && LOp.Opcode == NdOp::INDIR_CALL && LOp.NumInputs >= 1 &&
          !TailCall) {
        const std::optional<va_t> Slot =
            LOp.Inputs[0].isConst() ? std::optional<va_t>(LOp.Inputs[0].Offset)
            : CachedTarget && CachedTarget->ThroughSlot
                ? std::optional<va_t>(CachedTarget->Address)
                : std::nullopt;
        if (Slot && Image->hasRuntimeCallablePointerSlotAt(
                        *Slot, RuntimeCallablePointerSlotKind::GuardCFCheck)) {
          if (TheArch != Arch::ARM || Fmt != BinaryFormat::COFF ||
              !arm_guard::hasCheckedCall(LB, LowOpIndex))
            continue;
          ARMGuardCheck = true;
        } else if (Slot &&
                   Image->hasRuntimeCallablePointerSlotAt(
                       *Slot, RuntimeCallablePointerSlotKind::GuardXFGCheck))
          continue;
      }

      MedOp MOp;
      if (const auto Site = sourceCallOccurrenceKey(LOp); Site) {
        const auto Found = Func.RegisterCopyProjections.find(*Site);
        if (Found != Func.RegisterCopyProjections.end()) {
          // All normalized sources refer to leaf entry, including when a
          // sequence temporarily uses another destination as scratch.
          auto SnapshotValue = [&](const SourceRegisterValue &Source) {
            if (const auto *Address =
                    std::get_if<SourceConstantStringAddress>(&Source))
              return MedVar::makeConst(Address->Address, 8,
                                       ConstantAddressProvenance::DataAddress,
                                       Address->Address);
            MedOp Read;
            Read.Opcode = NdOp::COPY;
            Read.Addr = LOp.Addr;
            Read.Output.Kind = MedVar::Temp;
            Read.Output.Id = allocVarId();
            Read.Output.Size = 8;
            Read.Output.TheArch = TheArch;
            Read.addInput(ndVarToMedVar(
                NdVar::reg(std::get<SourceEntryRegister>(Source).Offset, 8)));
            const auto Value = Read.Output;
            MB.Ops.push_back(std::move(Read));
            return Value;
          };
          std::vector<std::pair<uint64_t, MedVar>> Snapshots;
          for (const auto &[Destination, Source] : Found->second.Registers)
            Snapshots.emplace_back(Destination, SnapshotValue(Source));
          if (const auto &Store = Found->second.StackStore) {
            const auto Value = SnapshotValue(Store->Value);
            MedOp Write;
            Write.Opcode = NdOp::STORE;
            Write.Addr = LOp.Addr;
            Write.addInput(ndVarToMedVar(
                NdVar::reg(getTargetRegInfo(TheArch).StackPointer, 8)));
            Write.addInput(Value);
            MB.Ops.push_back(std::move(Write));
          }
          for (const auto &[Destination, Value] : Snapshots) {
            MedOp Write;
            Write.Opcode = NdOp::COPY;
            Write.Addr = LOp.Addr;
            Write.Output = ndVarToMedVar(NdVar::reg(Destination, 8));
            Write.addInput(Value);
            MB.Ops.push_back(std::move(Write));
          }
          continue;
        }
      }
      if (GoBarrierResult && LOp.Opcode == NdOp::RETURN && !TailCall) {
        MedOp Result;
        Result.Opcode = NdOp::COPY;
        Result.Addr = LOp.Addr;
        Result.Output = ndVarToMedVar(
            NdVar::reg(getTargetRegInfo(TheArch).IntReturnReg, 8));
        Result.addInput(ndVarToMedVar(NdVar::reg(*GoBarrierResult, 8)));
        MB.Ops.push_back(std::move(Result));
      }
      MOp.Opcode = LOp.Opcode;
      MOp.MemoryOrdering = LOp.MemoryOrdering;
      MOp.MemoryAddressSpace = LOp.MemoryAddressSpace;
      MOp.Addr = LOp.Addr;
      MOp.OriginSeq = LOp.Seq;
      MOp.IsTailCall = TailCall && (MOp.Opcode == NdOp::CALL ||
                                    MOp.Opcode == NdOp::INDIR_CALL ||
                                    MOp.Opcode == NdOp::RETURN);
      // The verified LowIR boundary owns the image-specific proof. Only
      // its terminal operation inherits it, not any materialized inputs.
      if (MOp.Opcode == NdOp::INTRINSIC &&
          BoundaryIndex < LB.InstructionBoundaries.size()) {
        const auto &Boundary = LB.InstructionBoundaries[BoundaryIndex];
        if (Boundary.Control == LowInstructionControl::Terminator &&
            Boundary.FirstOp <= LowOpIndex &&
            LowOpIndex - Boundary.FirstOp + 1 == Boundary.OpCount)
          MOp.DoesNotReturn = isUnconditionalNoReturn(Boundary);
      }
      if (MOp.Opcode == NdOp::CALL || MOp.Opcode == NdOp::INDIR_CALL) {
        MOp.CallSiteId = NextCallSiteId++;
        if (TheArch == Arch::X86 && Low.AnalysisOnly &&
            Low.RegistrationStates && Low.RegistrationStates->Display) {
          const auto &Display = *Low.RegistrationStates->Display;
          if (const auto It = Display.FinallyClobbers.find({LOp.Addr, LOp.Seq});
              It != Display.FinallyClobbers.end()) {
            if (LOp.Opcode != NdOp::CALL || LOp.NumInputs != 1 ||
                !LOp.Inputs[0].isConst() ||
                LOp.Inputs[0].Offset != It->second.Target ||
                !Display.NoValueCalls.count(LOp.Addr))
              throw LowToMedConversionError(
                  "mismatched i386 finally call register effects");
            MOp.FinallyClobberedGPRs = It->second.Families;
          }
        }
        if (Image)
          MOp.RegisterContract = callRegisterContractOf(
              *Image, Low.Entry,
              MOp.Opcode == NdOp::CALL && LOp.NumInputs &&
                      LOp.Inputs[0].isConst()
                  ? LOp.Inputs[0].Offset
                  : InvalidVA);
        // Assembly's call through a pointer that is no func value reaches the
        // platform's code, which keeps the registers the platform's
        // convention keeps: arm64's `runtime.nanotime1` holds its stack
        // pointer in R20 across the vDSO routine it calls.  The summaries
        // before this conversion still take the call for Go's, which keeps
        // less.
        if (Image && MOp.Opcode == NdOp::INDIR_CALL && !TailCall &&
            MOp.RegisterContract == CallRegisterContract::GoCode &&
            goAssemblyCallsPlatformCode(
                *Image, Low.Entry, Low.Blocks,
                static_cast<size_t>(&LB - Low.Blocks.data()), LowOpIndex))
          MOp.RegisterContract = CallRegisterContract::Platform;
        if (BoundaryIndex < LB.InstructionBoundaries.size()) {
          const LowInstructionBoundary &Boundary =
              LB.InstructionBoundaries[BoundaryIndex];
          if (Boundary.FirstOp <= LowOpIndex &&
              LowOpIndex - Boundary.FirstOp < Boundary.OpCount)
            MOp.DoesNotReturn = hasLowInstructionControlFlag(
                Boundary.ControlFlags, LowInstructionControlFlag::NoReturn);
          if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF)
            MOp.DoesNotReturn |= x86_registration::hasNoReturnCallEffect(
                Low, LB, LowOpIndex, Boundary);
        }
      }

      if (LOp.Output.Size > 0)
        MOp.Output = ndVarToMedVar(LOp.Output);

      // A register/temp XOR with itself is a machine zero idiom, including
      // 128/256/512-bit vector containers. Eliminate the read before liveness
      // and SSA: folding only in HighIR leaves a false incoming FP parameter.
      const bool SelfXor = isLowSelfXor(LOp);
      // `or r, -1` and `and r, 0` do not depend on the register's old value.
      // Folding them here keeps that value from becoming a read before SSA:
      // otherwise a path where it is undefined merges `0 /* unknown */` into
      // it.
      std::optional<uint64_t> Scalar = lowAbsorbingConstant(LOp);
      if (MIPS16Literals && LOp.Opcode == NdOp::LOAD && LOp.NumInputs == 1 &&
          LOp.Output.Size == 4 && LOp.Inputs[0].isConst() &&
          isDataAddressProvenance(LOp.Inputs[0].Provenance) &&
          LOp.MemoryOrdering == NdMemoryOrdering::None &&
          LOp.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        Scalar = readMIPS16LiteralWord(*Image, LOp.Inputs[0].Offset);
      if (SelfXor) {
        MOp.Opcode = NdOp::COPY;
        MOp.addInput(MedVar::makeConst(0, LOp.Output.Size,
                                       ConstantAddressProvenance::Scalar));
      } else if (Scalar) {
        MOp.Opcode = NdOp::COPY;
        MOp.addInput(MedVar::makeConst(*Scalar, LOp.Output.Size,
                                       ConstantAddressProvenance::Scalar));
      } else {
        for (uint8_t I = 0; I < LOp.NumInputs; ++I)
          MOp.addInput(ndVarToMedVar(LOp.Inputs[I]));
      }
      if (PointerResult && MOp.Opcode == NdOp::RETURN) {
        if (LOp.NumInputs != 1)
          throw LowToMedConversionError("missing M68K pointer return operand");
        MOp.Inputs[0] = ndVarToMedVar(
            m68k::pointerResult(TheArch, Fmt, *PointerResult, LOp.Inputs[0]));
      }
      // A stored scalar can coincide with a per-CPU symbol. This also
      // applies to a PUSH of a flag below the usual global threshold:
      // another use can materialize the template at offset zero.
      if (MOp.Opcode == NdOp::STORE && LinuxCalls && Image &&
          SourceReturnProjectionEnabled) {
        auto &Value = MOp.Inputs[1];
        if (Value.isConst() &&
            Value.Provenance == ConstantAddressProvenance::Unknown &&
            isLinkedPerCpuOffset(*Image, Value.ConstVal))
          Value.Provenance = ConstantAddressProvenance::Scalar;
      }
      if (&Physical == IRQ.SaveSP) {
        MedOp Read;
        Read.Addr = LOp.Addr;
        Read.Opcode = NdOp::INTRINSIC;
        Read.addInput(MedVar::makeConst(
            static_cast<unsigned>(Intrinsic::X86LinuxStackPointer), 2));
        Read.Output.Kind = MedVar::Temp;
        Read.Output.Id = allocVarId();
        Read.Output.Size = 4;
        Read.Output.TheArch = TheArch;
        MOp.Inputs[1] = Read.Output;
        MB.Ops.push_back(std::move(Read));
      }
      // A supervisor call under a known operating system's ABI reads its
      // number and argument registers and writes its result register.
      if (Image && LOp.Opcode == NdOp::INTRINSIC && LOp.NumInputs == 2 &&
          LOp.Inputs[0].isConst() && LOp.Inputs[1].isConst())
        if (const SyscallConvention *Syscall = syscallConvention(
                *Image, TheArch, static_cast<Intrinsic>(LOp.Inputs[0].Offset),
                LOp.Inputs[1].Offset)) {
          MedVar Id = MOp.Inputs[0];
          Id.ConstVal = static_cast<uint64_t>(Syscall->Modeled);
          const uint16_t Size = Syscall->RegisterSize;
          // A syscall the block numbers just before the call, and whose
          // arity is verified, reads only its own argument registers.
          std::optional<unsigned> Read;
          if (const auto Number = blockRegisterConstant(
                  LB.Ops, LowOpIndex, Syscall->NumberRegister, Size))
            Read = linuxSyscallArgumentCount(TheArch, *Number);
          MOp.NumInputs = 0;
          MOp.addInput(Id);
          MOp.addInput(
              ndVarToMedVar(NdVar::reg(Syscall->NumberRegister, Size)));
          for (uint8_t I = 0; I < Syscall->ArgumentCount; ++I)
            MOp.addInput(Read && I >= *Read
                             ? MedVar::makeConst(
                                   0, Size, ConstantAddressProvenance::Scalar)
                             : ndVarToMedVar(NdVar::reg(
                                   Syscall->ArgumentRegisters[I], Size)));
          MOp.Output = ndVarToMedVar(NdVar::reg(Syscall->ResultRegister, Size));
        }
      // A Linux x86-64 syscall the block numbers just before the call, and
      // whose arity is verified, reads only its own argument registers, as a
      // modeled supervisor call above does: an operand it does not read
      // passes zero (x64SyscallOperandRead), and so does the pair the lift
      // packed into a temporary for it alone, or the half of that pair it
      // does not read (x64SyscallPairHighRead): munmap reads RSI but not RDX.
      // A routine that makes it then reads no other register at its entry:
      // Go's `runtime.exit` reads DI alone, which it loads from its stack
      // argument.
      if (Image && TheArch == Arch::X64 && LOp.Opcode == NdOp::INTRINSIC &&
          LOp.NumInputs == 6 && LOp.Inputs[0].isConst() &&
          static_cast<Intrinsic>(LOp.Inputs[0].Offset) ==
              Intrinsic::X64Syscall &&
          MOp.NumInputs == LOp.NumInputs && runsUnderLinux(*Image))
        if (const auto Number =
                blockRegisterConstant(LB.Ops, LowOpIndex, x86reg::RAX, 8))
          if (const auto Count = linuxX64SyscallArgumentCount(*Number))
            for (size_t Operand = 1; Operand + 1 < MOp.NumInputs; ++Operand) {
              if (x64SyscallOperandRead(Operand, *Count)) {
                const MedVar &Pair = MOp.Inputs[Operand + 1];
                if (x64SyscallPairHighRead(Operand, *Count) ||
                    Pair.Kind != MedVar::Temp)
                  continue;
                const auto ReadsPair = [&](const MedOp &Op) {
                  for (unsigned I = 0; I < Op.NumInputs; ++I)
                    if (Op.Inputs[I].Kind == MedVar::Temp &&
                        Op.Inputs[I].Id == Pair.Id)
                      return true;
                  return false;
                };
                if (std::any_of(MB.Ops.begin(), MB.Ops.end(), ReadsPair))
                  continue;
                for (auto Def = MB.Ops.rbegin(); Def != MB.Ops.rend(); ++Def)
                  if (Def->Output.Kind == MedVar::Temp &&
                      Def->Output.Id == Pair.Id) {
                    if (Def->Opcode == NdOp::CONCAT && Def->NumInputs == 2)
                      Def->Inputs[0] =
                          MedVar::makeConst(0, Def->Inputs[0].Size,
                                            ConstantAddressProvenance::Scalar);
                    break;
                  }
                continue;
              }
              const MedVar Unread = MOp.Inputs[Operand + 1];
              MOp.Inputs[Operand + 1] = MedVar::makeConst(
                  0, Unread.Size, ConstantAddressProvenance::Scalar);
              if (Unread.Kind != MedVar::Temp)
                continue;
              const auto ReadsUnread = [&](const MedOp &Op) {
                for (unsigned I = 0; I < Op.NumInputs; ++I)
                  if (Op.Inputs[I].Kind == MedVar::Temp &&
                      Op.Inputs[I].Id == Unread.Id)
                    return true;
                return false;
              };
              if (std::any_of(MB.Ops.begin(), MB.Ops.end(), ReadsUnread))
                continue;
              for (auto Def = MB.Ops.rbegin(); Def != MB.Ops.rend(); ++Def)
                if (Def->Output.Kind == MedVar::Temp &&
                    Def->Output.Id == Unread.Id) {
                  if (Def->Opcode == NdOp::CONCAT)
                    for (unsigned I = 0; I < Def->NumInputs; ++I)
                      Def->Inputs[I] =
                          MedVar::makeConst(0, Def->Inputs[I].Size,
                                            ConstantAddressProvenance::Scalar);
                  break;
                }
            }
      // A known SMCCC service reads its declared input prefix. The lift's
      // four result bindings are independent of that prefix.
      if (LOp.Opcode == NdOp::INTRINSIC && LOp.NumInputs == 2 &&
          LOp.Inputs[0].isConst() && LOp.Inputs[1].isConst()) {
        const auto Id = static_cast<Intrinsic>(LOp.Inputs[0].Offset);
        const llvm::ArrayRef<uint64_t> Registers =
            smcccArgumentRegisters(TheArch, Id, LOp.Inputs[1].Offset);
        uint16_t Size = TheArch == Arch::AArch64 ? 8 : 4;
        unsigned Inputs = 0;
        if (TheArch == Arch::AArch64 && !Registers.empty()) {
          if (!SmcccSelectors)
            SmcccSelectors = lowIntrinsicRegisterConstants(
                Low, NdVar::reg(a64reg::X0, 8),
                [](const LowOp &Op) {
                  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
                         Op.Inputs[0].isConst() &&
                         (Op.Inputs[0].Offset == unsigned(Intrinsic::Smc) ||
                          Op.Inputs[0].Offset == unsigned(Intrinsic::Hvc)) &&
                         Op.Inputs[1].isConst() && !Op.Inputs[1].Offset;
                },
                [&](const LowBlock &Detour) {
                  // arm_smccc_1_1 can patch in a call which sets only the
                  // selector's SVE hint. Keep the runtime result in x0.
                  if (!Image || !Image->AArch64LinuxKernel ||
                      Detour.Ops.size() != 2)
                    return false;
                  const auto &Link = Detour.Ops.front();
                  const auto &Call = Detour.Ops.back();
                  if (Link.Opcode != NdOp::COPY || !Link.Output.isReg() ||
                      Link.Output.Offset != a64reg::X30 ||
                      Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
                      !Call.Inputs[0].isConst())
                    return false;
                  const va_t Target = Call.Inputs[0].Offset;
                  const auto &ABIs = Image->AArch64LinuxKernel->RoutineABIs;
                  const auto ABI = ABIs.find(Target);
                  return ABI != ABIs.end() &&
                         ABI->second == AArch64LinuxRoutineABI::SmcccSVECheck &&
                         !Image->functionHasBytePatch(Target);
                });
          if (const auto Selector = SmcccSelectors->find(&LOp);
              Selector != SmcccSelectors->end()) {
            Inputs = aarch64Smccc32BitInputCount(
                static_cast<uint32_t>(Selector->second));
            if (Inputs)
              Size = 4;
            else if (Id == Intrinsic::Hvc && SourceCallHintsEnabled && Image &&
                     Image->AArch64LinuxKernel &&
                     !Image->functionHasBytePatch(Low.Entry))
              Inputs = Image->AArch64LinuxKernel->kvmHostCallInputCount(
                  *Image, Selector->second);
          }
        }
        if (Inputs) {
          for (const auto Register : Registers.take_front(Inputs))
            MOp.addInput(ndVarToMedVar(NdVar::reg(Register, Size)));
        } else {
          // Legacy raw-call fallback for a locally assigned selector.
          const bool SetsIdentifier =
              TheArch == Arch::AArch64 && !Registers.empty() &&
              blockRegisterConstant(LB.Ops, LowOpIndex, Registers.front(),
                                    Size);
          for (const auto [Index, Register] : llvm::enumerate(Registers))
            MOp.addInput(SetsIdentifier && Index != 0 &&
                                 !writtenSmcccArguments().count(Register)
                             ? MedVar::makeConst(
                                   0, Size, ConstantAddressProvenance::Scalar)
                             : ndVarToMedVar(NdVar::reg(Register, Size)));
        }
      }
      DispatchCallSetup = CallSetup.Bytes;
      if (Convention && Convention->VariadicFromSummary &&
          Convention->PositionalArgumentSlots && CallVariadicFrom &&
          LOp.Opcode == NdOp::CALL && LOp.NumInputs && LOp.Inputs[0].isConst())
        KeepVariadicArguments(LOp.Inputs[0].Offset, MOp.IsTailCall, CallSetup);
      if (Convention && Convention->DispatcherTargetRegister &&
          CallDispatchThunks && LOp.Opcode == NdOp::CALL &&
          LOp.NumInputs >= 1 && LOp.Inputs[0].isConst() &&
          CallDispatchThunks->count(LOp.Inputs[0].Offset))
        KeepDispatcherArguments(LB, LowOpIndex, CallSetup);
      // A register an indirect call goes through, loaded from an import's
      // slot, names that import as the slot would (`mov rax, [rip+slot];
      // test rax, rax; je; jmp rax` in register_tm_clones).
      RegisterCallSlot = 0;
      if (CachedTarget && CachedTarget->ThroughSlot && Image &&
          !importCalleeName(*Image, CachedTarget->Address).empty() &&
          !importOwnRoutine(*Image, CallArgumentSources, CachedTarget->Address))
        RegisterCallSlot = CachedTarget->Address;
      if (const auto Cached = CachedImports.Calls.find({LB.Id, LowOpIndex});
          Cached != CachedImports.Calls.end() && LOp.Opcode == NdOp::INDIR_CALL)
        RegisterCallSlot = Cached->second;
      if (LOp.Opcode == NdOp::INDIR_CALL && LOp.NumInputs >= 1 &&
          LOp.Inputs[0].isReg() && Image && !RegisterCallSlot)
        if (const std::optional<va_t> Slot =
                loadedCallSlot(Low, LB, LowOpIndex, LOp.Inputs[0]);
            Slot && !importCalleeName(*Image, *Slot).empty() &&
            !importOwnRoutine(*Image, CallArgumentSources, *Slot))
          RegisterCallSlot = *Slot;
      // An import's slot names the import; any other function-pointer
      // variable gives the call only the arguments of what it starts at, as
      // the slot of an import the loader starts at this image's own routine
      // does, and the stub that jumps through it.
      CallArgumentsFrom = 0;
      MayCallAnotherRoutine = false;
      if (LOp.Opcode == NdOp::INDIR_CALL && LOp.NumInputs >= 1 &&
          !RegisterCallSlot && Image && CallArgumentSources &&
          !CallArgumentSources->empty() &&
          !(LOp.Inputs[0].isConst() &&
            !importCalleeName(*Image, LOp.Inputs[0].Offset).empty() &&
            !importOwnRoutine(*Image, CallArgumentSources,
                              LOp.Inputs[0].Offset)))
        if (const auto Variable = pointerVariableCallee(
                CallArgumentSources, Low.Blocks, LB, LowOpIndex, LOp,
                &Image->BoundObjectCells)) {
          CallArgumentsFrom = Variable->second;
          MayCallAnotherRoutine =
              Variable->first != Variable->second &&
              importCalleeName(*Image, Variable->first).empty() &&
              !Image->readOnlyAfterRelocations(Variable->first,
                                               ConventionRegs.PointerSize);
          if (MayCallAnotherRoutine) {
            VariableCallSetup = Setups().at(LB, LowOpIndex);
            CountPartlySet(VariableCallSetup, CallSetup);
          }
        }
      if (LOp.Opcode == NdOp::CALL && LOp.NumInputs >= 1 &&
          LOp.Inputs[0].isConst() && Image)
        if (const std::optional<va_t> Own = importOwnRoutine(
                *Image, CallArgumentSources, LOp.Inputs[0].Offset))
          CallArgumentsFrom = *Own;
      // How many vector registers the call tells a variadic callee it
      // passes, at most (System V AL).
      if (VariadicVectorCounts &&
          (LOp.Opcode == NdOp::CALL || LOp.Opcode == NdOp::INDIR_CALL)) {
        if (const std::optional<uint8_t> Count =
                VariadicVectorCounts->at(LB, LowOpIndex);
            Count && *Count <= ConventionRegs.floatingParamRegs(Fmt).size())
          MOp.VariadicVectorCount = static_cast<int8_t>(*Count);
        // One call instruction can serve calls through pointers to callees
        // of different arity, so only a direct call's says its callee's.
        else if (LOp.Opcode == NdOp::CALL &&
                 VariadicVectorCounts->holdsRunTimeValue(LB, LowOpIndex))
          MOp.VariadicVectorCount = MedOp::NoVectorCount;
      }
      // Bind ordinary register arguments first. The checked stack argument
      // is a separate binary80 operand, not an integer register argument.
      const unsigned X87Arguments = LOp.X87ImportArguments
                                        ? LOp.X87ImportArguments
                                        : unsigned(LOp.ConsumesX87Argument);
      if (X87Arguments && LOp.NumInputs == X87Arguments + 1)
        MOp.NumInputs = 1;
      if (ARMGuardCheck) {
        bindIntegerCall(MB, MOp, LOp, arm_guard::arguments(), false);
        MOp.Output = MedVar{};
        MOp.Output.Id = -1;
      } else if (LOp.X87ImportArguments) {
        MOp.CalleeRegisterArgs = 0;
        MOp.CalleeStackArgs = 0;
        MOp.CalleeVectorArgs = 0;
      } else if (const auto *Site = isMIPS(TheArch) && SourceCallHintsEnabled
                                        ? mipsFloatingCallSite(
                                              LOp, TheArch, SourceCallSiteHints)
                                        : nullptr) {
        MOp.NumInputs = 1;
        bindScalarCall(MB, MOp, LOp, *Site->Signature.MIPSScalars, TailCall);
        MOp.SourceCallHint = std::make_shared<const SourceCallTypeHint>(*Site);
      } else if (!bindFormattedCall(MB, MOp, LOp))
        applyCallRegisterEffect(MB, MOp, LOp, TailCall);
      // An ordinary Win64 callback can load a scalar through the integer
      // register of the same position. Keep which vector the call alone
      // reads before SSA hides the address calculation. No search into
      // predecessors is needed to distinguish these local writes.
      if (TheArch == Arch::X64 && Fmt == BinaryFormat::COFF && Convention &&
          Convention->PositionalArgumentSlots &&
          LOp.Opcode == NdOp::INDIR_CALL && LOp.NumInputs == 1 &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs == 1 &&
          !LOp.Inputs[0].isConst() && !RegisterCallSlot && !CallArgumentsFrom &&
          MOp.CalleeRegisterArgs < 0 && MOp.CalleeVectorArgs < 0 &&
          !MOp.ExactArguments && LB.ExceptionalPreds.empty() &&
          MayPassNumbers()) {
        const auto Setup = Setups().inBlock(LB, LowOpIndex);
        for (size_t I = 0;
             I < ArgSlots && I < sizeof(MOp.IndirectVectorSetup) * 2; ++I) {
          const auto Bytes = numberInSlot(Setup, I, /*IntegerSet=*/true);
          if (Bytes == sizeof(float) || Bytes == sizeof(double) ||
              Bytes == ConventionRegs.FPABIRegWidth)
            MOp.IndirectVectorSetup |= uint16_t(Bytes / sizeof(float))
                                       << (4 * I);
        }
      }
      // Across a join the call's own block may set only the first few
      // arguments. Preserve which later registers the caller updated
      // before SSA, while reads of a loop counter or a scratch pointer
      // are still visible. A clobbered position breaks the prefix.
      if (LOp.Opcode == NdOp::INDIR_CALL && LOp.NumInputs == 1 &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs == 1 &&
          !LOp.Inputs[0].isConst() && !RegisterCallSlot && !CallArgumentsFrom &&
          MOp.CalleeRegisterArgs < 0 && !MOp.ExactArguments && Convention &&
          Convention->IndirectCallsTakePrecedingSetup && !LB.Preds.empty() &&
          LB.ExceptionalPreds.empty()) {
        const auto Setup = Setups().at(LB, LowOpIndex);
        for (size_t I = 0; I < ArgSlots; ++I) {
          if (!((Setup.Held >> I) & 1)) {
            // A call on one edge may have clobbered this slot. Keep a
            // partially written argument and any earlier positions a
            // later setup establishes. A register used to index the
            // target table does not by itself establish them.
            if (I && ((CallSetup.Leftover >> I) & 1) && !CallSetup.Bytes[I] &&
                !(Setup.SetForCall >> I))
              MOp.IndirectArgumentGap = static_cast<uint8_t>(I);
            break;
          }
          MOp.IndirectArgumentUpdates |= Setup.UpdatedForCall & (1u << I);
        }
      }
      // A write barrier defines only the buffer space it returns, in its own
      // register, and returns nothing where it performs the store itself
      // (GoWriteBarrierKind): no result register changes.
      if (isGoWriteBarrierContract(MOp.RegisterContract) && MOp.NumInputs &&
          MOp.Inputs[0].isConst())
        if (const GoWriteBarrier *Barrier =
                goWriteBarrierAt(*Image, MOp.Inputs[0].ConstVal)) {
          if (const std::optional<uint64_t> Buffer =
                  goWriteBarrierResult(TheArch, Barrier->Kind)) {
            if (!(TailCall && GoBarrierResult == Buffer))
              MOp.Output = ndVarToMedVar(NdVar::reg(*Buffer, 8));
          } else {
            MOp.Output = MedVar{};
            MOp.Output.Id = -1;
            MOp.Output.Size = 0;
          }
        }
      if (CallUnreadGPRs &&
          ((TheArch == Arch::X64 && !TailCall) || TheArch == Arch::ARM) &&
          LOp.Opcode == NdOp::CALL && MOp.Opcode == NdOp::CALL &&
          LOp.NumInputs && LOp.Inputs[0].isConst() && MOp.NumInputs &&
          MOp.Inputs[0].isConst() &&
          MOp.Inputs[0].ConstVal == LOp.Inputs[0].Offset &&
          !CallArgumentsFrom) {
        const va_t Target = LOp.Inputs[0].Offset;
        if (CallSummaryKeysRead)
          CallSummaryKeysRead->insert(Target);
        if (const auto Read = CallUnreadGPRs->find(Target);
            Read != CallUnreadGPRs->end())
          Func.CallUnreadRegisters.emplace(
              MOp.CallSiteId,
              MedCallUnreadRegisters{Target, MOp.Addr, MOp.OriginSeq,
                                     Read->second});
      }
      if (X87Arguments && LOp.NumInputs == X87Arguments + 1) {
        MOp.X87ArgumentInput = MOp.NumInputs;
        MOp.X87ImportArguments = LOp.X87ImportArguments;
        for (unsigned K = 1; K <= X87Arguments; ++K)
          MOp.addInput(ndVarToMedVar(LOp.Inputs[K]));
        const unsigned Slot = x86reg::stRegIndex(LOp.Inputs[1].Offset);
        for (unsigned K = 0; K <= LOp.X87ScratchSlots; ++K)
          MOp.X87ClobberedSlots |= uint8_t(1u << ((Slot + 8 - K) & 7));
      }
      // The checked i386 wrapper delegates get_temp(tz, temp) through
      // ECX. The callee can write *temp even if the wrapper never reads
      // EDX. Use the same linked contract for this edge and its callers.
      if (TheArch == Arch::X86 && LinuxCalls && ResolvedCall &&
          Physical.Opcode == NdOp::CALL && MOp.Opcode == NdOp::INDIR_CALL &&
          MOp.NumInputs == 1 && LOp.Inputs[0] == NdVar::reg(x86reg::RCX, 4) &&
          !TailCall && !MOp.SourceCallHint && !MOp.ScalarCallSignature &&
          !MOp.IntegerCallSignature && !X87Arguments && !CachedTarget &&
          Func.Name == "__thermal_zone_get_temp" && !Func.SourceTypeHint &&
          (!UserPrototypeCallees || !UserPrototypeCallees->count(Func.Entry))) {
        if (auto It = LinuxCalls->Direct.find(Func.Entry);
            It != LinuxCalls->Direct.end())
          bindIntegerCall(MB, MOp, LOp, It->second.Arguments, false);
      }
      if (IRQ.InPlace == &Physical && !TailCall && !MOp.SourceCallHint &&
          !MOp.IntegerCallSignature && !MOp.ScalarCallSignature &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs == 1 &&
          LOp.Inputs[0] == NdVar::reg(x86reg::RDX, 4)) {
        FixedIntegerCallArguments Args;
        Args.Parameters.push_back(
            {SourceABICarrierKind::IntegerRegister, x86reg::RAX, 0, 4});
        bindIntegerCall(MB, MOp, LOp, Args, false);
        MOp.Output = MedVar{};
        MOp.Output.Id = -1;
      }
      if (LinuxCalls && Image && CachedTarget && CachedTarget->ThroughSlot &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs &&
          !MOp.IntegerCallSignature && !MOp.ScalarCallSignature &&
          !MOp.SourceCallHint && !X87Arguments &&
          (!UserPrototypeCallees || !UserPrototypeCallees->count(Func.Entry)))
        if (const auto *Args = LinuxCalls->forwardedSlotArguments(
                *Image, Func.Entry, CachedTarget->Address)) {
          MOp.NumInputs = 1;
          bindIntegerCall(MB, MOp, LOp, *Args, TailCall);
        }
      if (LinuxCalls && Image && SourceReturnProjectionEnabled && TailCall &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs == 1 &&
          Func.Name == "restore_image" && !MOp.IntegerCallSignature &&
          !MOp.ScalarCallSignature && !MOp.SourceCallHint && !X87Arguments &&
          (!SourceEntryTypeHints ||
           !SourceEntryTypeHints->contains(Func.Entry)) &&
          (!UserPrototypeCallees || !UserPrototypeCallees->count(Func.Entry)))
        if (auto Args = x86LinuxRestoreTransfer(*Image, Low, LB, LowOpIndex,
                                                CallTargetWork))
          bindIntegerCall(MB, MOp, LOp, *Args, true);
      const bool LookupCallback =
          LinuxCalls &&
          (LinuxCalls->Callbacks ||
           (TheArch == Arch::X64 && MOp.Opcode == NdOp::INDIR_CALL &&
            LinuxCalls->Direct.contains(Func.Entry)) ||
           (TheArch == Arch::X86 && !TailCall &&
            ((ResolvedCall && Physical.Opcode == NdOp::CALL) ||
             (Physical.Opcode == NdOp::INDIR_CALL &&
              (!LinuxCalls->ApicMethods.empty() ||
               LinuxCalls->Fib6FlushSlot != InvalidVA ||
               X86LinuxCalls::i386MemberCaller(Func.Name))))));
      if (LinuxCalls && Image && (LookupCallback || LinuxCalls->HyperVPage) &&
          SourceReturnProjectionEnabled &&
          (!CachedTarget ||
           (CachedTarget->ThroughSlot &&
            (((LinuxCalls->Callbacks ||
               LinuxCalls->Fib6FlushSlot == CachedTarget->Address) &&
              Physical.Opcode == NdOp::INDIR_CALL) ||
             LinuxCalls->HyperVPage == CachedTarget->Address))) &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs == 1 &&
          !MOp.IntegerCallSignature && !MOp.ScalarCallSignature &&
          !MOp.SourceCallHint && !X87Arguments &&
          (!SourceEntryTypeHints ||
           !SourceEntryTypeHints->contains(Func.Entry)) &&
          (!UserPrototypeCallees || !UserPrototypeCallees->count(Func.Entry))) {
        std::optional<X86LinuxCall> ABI;
        if (LinuxCalls->HyperVPage && !TailCall &&
            (!UserPrototypeCallees ||
             !UserPrototypeCallees->count(*LinuxCalls->HyperVPage)) &&
            (!SourceEntryTypeHints ||
             !SourceEntryTypeHints->contains(*LinuxCalls->HyperVPage))) {
          ABI = LinuxCalls->hyperVPageCall(
              *Image, Low, LB, LowOpIndex, LOp.Inputs[0],
              CachedTarget ? std::optional<va_t>(CachedTarget->Address)
                           : std::nullopt,
              CallbackWork);
          if (ABI)
            MOp.CallPreservedGPRs = ABI->Preserved;
        }
        const auto MayBindSlot = [&](va_t Slot) {
          return (!UserPrototypeCallees ||
                  !UserPrototypeCallees->count(Slot)) &&
                 (!SourceEntryTypeHints ||
                  !SourceEntryTypeHints->contains(Slot)) &&
                 !LinuxCalls->ParavirtSites.contains(MOp.Addr);
        };
        if (!ABI && (CachedTarget || LOp.Inputs[0].isConst())) {
          const va_t Slot =
              CachedTarget ? CachedTarget->Address : LOp.Inputs[0].Offset;
          if (MayBindSlot(Slot))
            ABI = LinuxCalls->slotCallback(*Image, Slot);
        } else if (!ABI && LookupCallback)
          ABI =
              LinuxCalls->callback(*Image, Low, LB, LowOpIndex, LOp.Inputs[0],
                                   CallbackWork, CallbackTransit, MayBindSlot);
        if (ABI && (!TailCall || ABI->Result || TheArch == Arch::X64)) {
          // A sibling transfer still feeds the physical return. As for
          // direct integer signatures, keep the full AX carrier for a
          // result. A typed void callback clobbers AX even on a jump;
          // bindX86LinuxCallContracts rechecks the actual indirect site.
          bindIntegerCall(MB, MOp, LOp, ABI->Arguments, TailCall);
          if (TheArch == Arch::X86 && ABI->Result && ABI->ResultBytes == 8)
            LinuxWideSites.push_back(MOp.Addr);
          if (!ABI->Result) {
            MOp.Output = MedVar{};
            MOp.Output.Id = -1;
          } else if (linkedEAXResult(TheArch, *ABI))
            MOp.Output =
                ndVarToMedVar(NdVar::reg(*ABI->Result, ABI->ResultBytes));
        }
      }
      if (LinuxCalls && TheArch == Arch::X86 && !TailCall &&
          MOp.Opcode == NdOp::INDIR_CALL && MOp.NumInputs == 1 &&
          !MOp.IntegerCallSignature && !MOp.ScalarCallSignature &&
          !MOp.SourceCallHint && !X87Arguments &&
          !LinuxCalls->WideSlots.empty()) {
        std::optional<va_t> Slot;
        if (CachedTarget && CachedTarget->ThroughSlot)
          Slot = CachedTarget->Address;
        else if (LOp.NumInputs == 1 && LOp.Inputs[0].isConst())
          Slot = LOp.Inputs[0].Offset;
        if (const auto *Args = LinuxCalls->wideSlotCall(
                *Image, Low, LB, LowOpIndex, Slot, CallTargetWork)) {
          bindIntegerCall(MB, MOp, LOp, *Args, false);
          LinuxWideSites.push_back(MOp.Addr);
        }
      }
      if (LinuxCalls &&
          (MOp.Opcode == NdOp::CALL || MOp.Opcode == NdOp::INDIR_CALL) &&
          MOp.NumInputs && MOp.Inputs[0].isConst() && !MOp.SourceCallHint &&
          !MOp.ScalarCallSignature && !X87Arguments &&
          (!UserPrototypeCallees ||
           !UserPrototypeCallees->count(MOp.Inputs[0].ConstVal))) {
        const auto Target = MOp.Inputs[0].ConstVal;
        // A synthetic exit to an inner assembly label can be the first
        // use of a preserved register. Establish its live-in before SSA;
        // the callee's private register signature alone is too late.
        if (TheArch == Arch::X86 && Image && SourceReturnProjectionEnabled &&
            LOp.Seq < 0 && LOp.Addr == Target && LOp.Opcode == NdOp::CALL &&
            MOp.Opcode == NdOp::CALL && MOp.NumInputs == 1 &&
            !MOp.IntegerCallSignature && LB.StartAddr == Target &&
            LB.Ops.size() == 2 && LB.Ops.back().Opcode == NdOp::RETURN &&
            (!SourceEntryTypeHints ||
             !SourceEntryTypeHints->contains(Target))) {
          if (const auto Reg = i386LinuxJumpRegister(*Image, Target)) {
            FixedIntegerCallArguments Args;
            Args.Parameters.push_back(
                {SourceABICarrierKind::IntegerRegister, *Reg, 0, 4});
            bindIntegerCall(MB, MOp, LOp, Args, true);
          }
        }
        // arch/x86/lib/getuser.S has three simultaneous 32-bit results.
        // Bind them before SSA; an i64 call would clobber the high data
        // word in ECX and misidentify the status as part of the load.
        if (TheArch == Arch::X86 && !TailCall && Target != InvalidVA &&
            MOp.Opcode == NdOp::CALL && LOp.Opcode == NdOp::CALL &&
            !MOp.IntegerCallSignature && !MOp.DoesNotReturn &&
            (Target == LinuxCalls->GetUser64 ||
             Target == LinuxCalls->GetUser64NoCheck) &&
            (!SourceEntryTypeHints ||
             !SourceEntryTypeHints->contains(Target))) {
          MedOp Load;
          Load.Opcode = NdOp::INTRINSIC;
          Load.Addr = LOp.Addr;
          Load.OriginSeq = LOp.Seq;
          Load.addInput(
              MedVar::makeConst(unsigned(Intrinsic::X86LinuxGetUser64), 2));
          Load.addInput(ndVarToMedVar(NdVar::reg(x86reg::RAX, 4)));
          Load.addInput(
              MedVar::makeConst(Target == LinuxCalls->GetUser64NoCheck, 1));
          const auto Temp = [&] {
            MedVar V;
            V.Kind = MedVar::Temp;
            V.TheArch = TheArch;
            V.Size = 4;
            V.Id = allocVarId();
            return V;
          };
          Load.Output = Temp();
          const std::array Results{Temp(), Temp(), Temp()};
          Load.IntrinsicOutputs.assign(Results.begin(), Results.end());
          MB.Ops.push_back(std::move(Load));
          unsigned Index = 0;
          for (auto Reg : {x86reg::RAX, x86reg::RDX, x86reg::RCX}) {
            MedOp Write;
            Write.Opcode = NdOp::COPY;
            Write.Addr = LOp.Addr;
            Write.Output = ndVarToMedVar(NdVar::reg(Reg, 4));
            Write.addInput(Results[Index++]);
            MB.Ops.push_back(std::move(Write));
          }
          continue;
        }
        const auto LinkedVoid = [&](const X86LinuxCall &ABI) {
          if (!SourceReturnProjectionEnabled || !Image || ABI.Result ||
              ABI.Preserved ||
              (TailCall && ABI.Transfer != X86LinuxCall::Stack::None) ||
              (SourceEntryTypeHints && SourceEntryTypeHints->contains(Target)))
            return false;
          const auto *S = Image->findSymbolAt(Target);
          return S && x86LinuxVoidParameters(S->Name, TheArch) ==
                          ABI.Arguments.Parameters.size();
        };
        if (MOp.IntegerCallSignature) {
          // An earlier integer carrier plan specifies only the inputs.
          // A matching linked C declaration still owns the result
          // when the caller was selected without the definition.
          if (MOp.Opcode == NdOp::CALL && MOp.Output.Size) {
            const auto It = LinuxCalls->Direct.find(Target);
            if (It != LinuxCalls->Direct.end() &&
                It->second.Arguments == *MOp.IntegerCallSignature) {
              const auto &ABI = It->second;
              if (LinkedVoid(ABI)) {
                MOp.Output = MedVar{};
                MOp.Output.Id = -1;
              } else if (SourceReturnProjectionEnabled &&
                         linkedEAXResult(TheArch, ABI) &&
                         (!SourceEntryTypeHints ||
                          !SourceEntryTypeHints->contains(Target)))
                MOp.Output =
                    ndVarToMedVar(NdVar::reg(*ABI.Result, ABI.ResultBytes));
            }
          }
        } else if (MOp.Opcode == NdOp::CALL) {
          const auto BindKernel = [&](const X86LinuxCall &ABI) {
            if (ABI.I386FirstArgumentPair)
              if (auto Producer = forwardedI386Pair(MB))
                LinuxWideSites.push_back(*Producer);
            MOp.NumInputs = 1;
            bindIntegerCall(MB, MOp, LOp, ABI.Arguments, TailCall);
            MOp.CallPreservedGPRs = ABI.Preserved;
            MOp.Output = ABI.Result
                             ? ndVarToMedVar(NdVar::reg(
                                   *ABI.Result,
                                   TheArch == Arch::X64 ? ABI.ResultBytes : 4))
                             : MedVar{};
            if (!ABI.Result)
              MOp.Output.Id = -1;
          };
          // The range-checked user store can fall through to its
          // separately selected inner label. Only this pair transfers
          // the CX result convention through a sibling call.
          const auto StoreContinuation = [&](const X86LinuxCall &Callee) {
            if (Callee.UserStore != X86LinuxCall::Store::Unchecked)
              return false;
            const auto Parent = LinuxCalls->Direct.find(Func.Entry);
            return Parent != LinuxCalls->Direct.end() &&
                   Parent->second.UserStore == X86LinuxCall::Store::Checked &&
                   Parent->second.Arguments == Callee.Arguments;
          };
          // A register-only amd64 C definition uses the same input
          // carriers on a sibling jump. Stack loads and special result
          // conventions need separate proofs.
          const auto RegisterSibling = [&](const X86LinuxCall &Callee) {
            return TheArch == Arch::X64 && Callee.BindDefinition &&
                   Callee.Result == x86reg::RAX && !Callee.Preserved &&
                   llvm::all_of(Callee.Arguments.Parameters, [](const auto &P) {
                     return P.Kind == SourceABICarrierKind::IntegerRegister;
                   });
          };
          // Sibling jumps to linked void or nullary C helpers have the same
          // declaration. Do not apply ordinary call rules to assembly
          // thunks, register-pair results or callee-pop stack arguments.
          if (auto It = LinuxCalls->Direct.find(Target);
              It != LinuxCalls->Direct.end() &&
              (!TailCall || StoreContinuation(It->second) ||
               RegisterSibling(It->second) || LinkedVoid(It->second) ||
               (Image && It->second.Arguments.Parameters.empty() &&
                isX86LinuxNullaryHelper(*Image, Target,
                                        It->second.Result.has_value())))) {
            BindKernel(It->second);
            if (TheArch == Arch::X64 && LinuxCalls->Pairs.contains(Target))
              LinuxWideSites.push_back(MOp.Addr);
          } else if (Image && SourceReturnProjectionEnabled &&
                     LinuxCalls->ParavirtWrappers.contains(Target) &&
                     (!SourceEntryTypeHints ||
                      !SourceEntryTypeHints->contains(Target))) {
            if (auto ABI = LinuxCalls->paravirtWrapper(*Image, Target))
              BindKernel(*ABI);
          } else if (Image && Image->X86LinuxSites &&
                     Image->X86LinuxSites->isVoidLogger(Target) &&
                     !Image->functionHasBytePatch(Target)) {
            // The result is independent of the format. On i386, keep
            // recovering variadic arguments from the caller's stack.
            MOp.Output = MedVar{};
            MOp.Output.Id = -1;
          } else if (Image && TheArch == Arch::X64 &&
                     (!TailCall || Target == LinuxCalls->ExceptionReturn ||
                      LinuxCalls->ExceptionFrames.contains(Func.Entry))) {
            // The selector can be copied or scheduled before unrelated
            // stores. Prove the complete AX value at the original occurrence
            // once per function, not from the bytes adjacent to each call.
            std::optional<uint64_t> Selector;
            if (Target == LinuxCalls->XenTrampoline &&
                Image->BytePatchRanges.empty()) {
              if (!XenSelectors)
                XenSelectors = lowIntrinsicRegisterConstants(
                    Low, NdVar::reg(x86reg::RAX, 8), [Target](const LowOp &Op) {
                      return Op.Opcode == NdOp::CALL && Op.NumInputs &&
                             Op.Inputs[0].isConst() &&
                             Op.Inputs[0].Offset == Target;
                    });
              if (auto It = XenSelectors->find(&LOp); It != XenSelectors->end())
                Selector = It->second;
            }
            const bool SourceSite = SourceReturnProjectionEnabled &&
                                    (!SourceEntryTypeHints ||
                                     !SourceEntryTypeHints->contains(Target));
            if (!TailCall && SourceSite &&
                (Target == LinuxCalls->EfiCall ||
                 Target == LinuxCalls->EfiThunk)) {
              if (auto ABI = LinuxCalls->efiRuntimeCall(
                      *Image, Low, LB, LowOpIndex, CallTargetWork)) {
                BindKernel(*ABI);
                if (Target == LinuxCalls->EfiThunk) {
                  // Only the u32 service is fixed. The native pad pointer
                  // can occupy the same slot as another service's u32.
                  MOp.CalleeVariadicRegisterFrom = 1;
                  HasMixedEfiCall = true;
                }
              }
            } else if (auto ABI = LinuxCalls->siteCall(Func, MB, MOp, Selector,
                                                       SourceSite))
              BindKernel(*ABI);
          }
        } else if (!TailCall && MOp.Opcode == NdOp::INDIR_CALL) {
          if (auto It = LinuxCalls->ParavirtSites.find(MOp.Addr);
              It != LinuxCalls->ParavirtSites.end() &&
              It->second.Slot == Target) {
            using Contract = X86LinuxCalls::Paravirt::Contract;
            const auto ABI = It->second.ABI;
            // The patch record and the memory-indirect instruction agree:
            // this is the storage address, not a callable code address.
            MOp.Inputs[0].Provenance = ConstantAddressProvenance::DataAddress;
            MOp.Inputs[0].AddressOwnerVA = Target;
            FixedIntegerCallArguments Args;
            for (uint64_t Reg : It->second.argumentRegisters(TheArch))
              Args.Parameters.push_back({SourceABICarrierKind::IntegerRegister,
                                         Reg, 0, ConventionRegs.PointerSize});
            MOp.NumInputs = 1;
            bindIntegerCall(MB, MOp, LOp, Args, false);
            // PVOP_*CALLEE preserves GPRs, not the flags or vector file.
            if (It->second.calleeSave()) {
              if (TheArch == Arch::X86)
                MOp.CallPreservedGPRs = 1u << (x86reg::RCX / 8);
              else
                MOp.CallPreservedGPRs =
                    ABI == Contract::CalleeSaveVoid ? 0xffffu : 0xfffeu;
            }
            if (It->second.returnsVoid()) {
              MOp.Output = MedVar{};
              MOp.Output.Id = -1;
            }
          }
        }
      }
      const bool ImmediateCall =
          TheArch == Arch::X86 && Fmt == BinaryFormat::COFF &&
          LOp.Opcode == NdOp::CALL && LOp.NumInputs == 1 &&
          LOp.Inputs[0].isConst() && LOp.Inputs[0].Size == 4;
      // The image's checked cookie check returns only on its success path,
      // where it touches no register but the flags; what it jumps to
      // otherwise never returns (BinaryImage's SecurityCookieCheckVAs).
      const bool CookieCall =
          ImmediateCall &&
          ((Low.RegistrationStates &&
            Low.RegistrationStates->SecurityCookiesComplete &&
            LOp.Inputs[0].Offset == Low.RegistrationStates->CookieCheckVA &&
            Low.RegistrationStates->cookieCheck(LOp.Addr, LOp.Seq)) ||
           (Image &&
            std::binary_search(Image->DynInfo.SecurityCookieCheckVAs.begin(),
                               Image->DynInfo.SecurityCookieCheckVAs.end(),
                               LOp.Inputs[0].Offset)));
      const bool EntryProbe = (TheArch == Arch::X86 || TheArch == Arch::X64) &&
                              Fmt == BinaryFormat::ELF && Image &&
                              LOp.Addr == Low.Entry && !TailCall &&
                              isReturningEntryProbe(*Image, LOp, MOp);
      if (CookieCall || EntryProbe) {
        // A checked entry probe reads none of the incoming regparm
        // registers. Do not let a second ABI pass promote them by position.
        if (EntryProbe && TheArch == Arch::X86 && !MOp.SourceCallHint &&
            !MOp.IntegerCallSignature && !MOp.ScalarCallSignature) {
          MOp.NumInputs = 1;
          bindIntegerCall(MB, MOp, LOp, {}, false);
        }
        MOp.Output = MedVar{};
        MOp.Output.Id = -1;
        // The family-mask summary is x64-only. The checked leaf preserves
        // every non-arithmetic register, including vectors and x87 state.
        MOp.PreservesCallerSaved = true;
      }
      if (TrackDispatchArgs)
        StepCallSetup(CallSetup, LOp, LowBlockIndex - 1, LowOpIndex);

      if (LOp.Opcode == NdOp::INTRINSIC && LOp.NumInputs > 0 &&
          LOp.Inputs[0].isConst()) {
        const auto Id = static_cast<Intrinsic>(LOp.Inputs[0].Offset);
        if (isX86SgxIntrinsic(Id))
          specializeSgxInputs(MB, MOp, Id);
        const uint8_t Count = intrinsicOutputCount(Id);
        for (const auto &Source : collectLowIntrinsicOutputBindings(
                 LOp, llvm::ArrayRef(LB.Ops).drop_front(LowOpIndex + 1), Count))
          MOp.IntrinsicOutputs.push_back(ndVarToMedVar(Source));
      }

      const OccurrenceKey MaterializationKey{LOp.Addr, LOp.Seq};
      auto Materialization = RelativeLiterals.Exact.find(MaterializationKey);
      if (Materialization != RelativeLiterals.Exact.end() &&
          !RelativeLiterals.Ambiguous.count(MaterializationKey) &&
          LOp.Opcode == NdOp::INT_ADD && LOp.NumInputs == 2 &&
          LOp.Output == Materialization->second->OutputWitness &&
          MOp.Opcode == NdOp::INT_ADD && MOp.Output.Size == 4 &&
          MOp.IntrinsicOutputs.empty() &&
          MOp.MemoryOrdering == NdMemoryOrdering::None &&
          MOp.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const auto &Proof = *Materialization->second;
        MOp.Opcode = NdOp::COPY;
        MOp.NumInputs = 0;
        MOp.addInput(MedVar::makeConst(Proof.TargetVA, 4, Proof.Provenance,
                                       Proof.TargetOwnerVA));
      }
      // A word of a literal pool that nothing relocates is a number.
      if (const auto Number = PoolNumbers.find(MaterializationKey);
          Number != PoolNumbers.end() && MOp.Opcode == NdOp::LOAD &&
          MOp.IntrinsicOutputs.empty()) {
        MOp.Opcode = NdOp::COPY;
        MOp.NumInputs = 0;
        MOp.addInput(MedVar::makeConst(Number->second, MOp.Output.Size,
                                       ConstantAddressProvenance::Scalar));
      }
      // The zero extension that completes an x86-64 relocated 32-bit address
      // holds that whole address.
      if (const auto Completed = ZeroExtendedAddresses.find(MaterializationKey);
          Completed != ZeroExtendedAddresses.end() &&
          MOp.Opcode == NdOp::INT_ZEXT && MOp.Output.Size == 8 &&
          MOp.IntrinsicOutputs.empty() &&
          MOp.MemoryOrdering == NdMemoryOrdering::None &&
          MOp.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const auto &Field = *Completed->second;
        MOp.Opcode = NdOp::COPY;
        MOp.NumInputs = 0;
        MOp.addInput(MedVar::makeConst(Field.TargetVA, 8, Field.Provenance,
                                       Field.TargetOwnerVA));
      }
      const ImportedCallSlotFacts::Operation Position{LB.Id, LowOpIndex};
      if (const auto Reload = CachedImports.Reloads.find(Position);
          Reload != CachedImports.Reloads.end()) {
        // Preserve the original load's value, not a later read of a mutable
        // import slot. Only the shared private-byte proof permits forwarding.
        MOp.Opcode = NdOp::COPY;
        MOp.NumInputs = 0;
        MOp.addInput(ImportSnapshots.at(
            {Reload->second.BlockId, Reload->second.OperationIndex}));
      }
      MB.Ops.push_back(MOp);
      if (CookieCall)
        for (const auto &[Flag, Bit] : kX86EqualComparisonFlags) {
          MedOp Write;
          Write.Opcode = NdOp::COPY;
          Write.Addr = LOp.Addr;
          Write.Output = ndVarToMedVar(NdVar::reg(Flag, 1));
          Write.addInput(
              MedVar::makeConst(Bit, 1, ConstantAddressProvenance::Scalar));
          MB.Ops.push_back(std::move(Write));
        }
      if (CallExitConstants && LOp.Opcode == NdOp::CALL &&
          MOp.Opcode == NdOp::CALL && !MOp.DoesNotReturn && LOp.NumInputs &&
          LOp.Inputs[0].isConst())
        if (const auto Exit = CallExitConstants->find(LOp.Inputs[0].Offset);
            Exit != CallExitConstants->end())
          for (const auto &[Register, Value] : Exit->second) {
            // Ordinary call results retain their ABI contract. These extra
            // definitions carry proved scalar machine state into SSA before
            // either C route can replace a volatile register with unknown.
            if (TheArch != Arch::X64 || ConventionRegs.isReturnReg(Register) ||
                (MOp.Output.Kind == MedVar::Reg &&
                 MOp.Output.RegOff == Register) ||
                Register == x86reg::RSP || !gprFamilyOf(TheArch, Register) ||
                Register % sizeof(uint64_t))
              continue;
            MedOp Write;
            Write.Opcode = NdOp::COPY;
            Write.Addr = LOp.Addr;
            Write.Output =
                ndVarToMedVar(NdVar::reg(Register, sizeof(uint64_t)));
            Write.addInput(MedVar::makeConst(
                Value, sizeof(uint64_t), ConstantAddressProvenance::Scalar));
            MB.Ops.push_back(std::move(Write));
          }
      if (const auto Snapshot = ImportSnapshots.find(Position);
          Snapshot != ImportSnapshots.end()) {
        MedOp Save;
        Save.Opcode = NdOp::COPY;
        Save.Addr = LOp.Addr;
        Save.Output = Snapshot->second;
        Save.addInput(MOp.Output);
        MB.Ops.push_back(std::move(Save));
      }
      if (QualifyMIPSReturns && Image && MOp.ScalarCallSignature &&
          MOp.CallSiteId && !MOp.SourceCallHint && !CallArgumentsFrom &&
          !TailCall && LOp.NumInputs) {
        const va_t Target =
            LOp.Inputs[0].isConst() ? LOp.Inputs[0].Offset : RegisterCallSlot;
        const auto &Signature = *MOp.ScalarCallSignature;
        if (Target && Signature.ReturnKind == NdTypeKind::Ptr) {
          // Static allocation analysis requires its own binding evidence.
          if (const auto Origin = mipsImportedPointerOrigin(
                  *Image, Low.Entry, Target, Signature, CallArgumentSources,
                  UserPrototypeCallees);
              Origin && (!StaticAllocatorSlots ||
                         *Origin != MIPSImportedPointer::Allocation))
            ImportedPointers.push_back({MOp.CallSiteId, *Origin});
        } else if (Target && Signature.ReturnKind == NdTypeKind::Int &&
                   llvm::any_of(Signature.Scalars,
                                [](const auto &Arg) { return Arg.Pointer; })) {
          if (const auto Buffer = mipsImportedBuffer(
                  *Image, Low.Entry, Target, MOp.CallSiteId, Signature,
                  CallArgumentSources, UserPrototypeCallees))
            ImportedBuffers.push_back(*Buffer);
        }
      }
      if (isMIPS(TheArch) && !isMIPS64(TheArch) && MOp.ScalarCallSignature &&
          MOp.ScalarCallSignature->MIPS16Parameters &&
          MOp.ScalarCallSignature->ReturnKind == NdTypeKind::Float) {
        // MIPS16 returns scalar FP bits in both the classic FPR carrier and
        // o32 integer words. Define the aliases before SSA so compressed and
        // classic callers observe the same logical result.
        const auto &Signature = *MOp.ScalarCallSignature;
        const unsigned ComponentBytes = Signature.ReturnComplex
                                            ? Signature.ReturnBytes / 2
                                            : Signature.ReturnBytes;
        for (unsigned I = 0; I < Signature.ReturnBytes / 4; ++I) {
          MedOp Word;
          Word.Opcode = NdOp::SUBBYTES;
          Word.Addr = LOp.Addr;
          Word.Output = ndVarToMedVar(NdVar::reg(mipsreg::r(2 + I), 4));
          Word.addInput(MOp.Output);
          const unsigned Component = I / (ComponentBytes / 4);
          const unsigned WordInComponent = I % (ComponentBytes / 4);
          const unsigned Offset =
              ComponentBytes == 4
                  ? 0
                  : ConventionRegs.integerReturnWordOffset(WordInComponent);
          Word.addInput(MedVar::makeConst(Component * ComponentBytes + Offset,
                                          4,
                                          ConstantAddressProvenance::Scalar));
          MB.Ops.push_back(std::move(Word));
        }
      }
      if (MOp.ScalarCallSignature && MOp.Output.Size &&
          MOp.Output.Kind == MedVar::Temp &&
          integerResultInTemporary(TheArch, *MOp.ScalarCallSignature)) {
        const auto &Signature = *MOp.ScalarCallSignature;
        const uint16_t Word = ConventionRegs.integerReturnWordBytes();
        if (Signature.ReturnBytes < Word) {
          MedOp Extend;
          Extend.Opcode = Signature.SignedResult || Signature.ReturnBytes == 4
                              ? NdOp::INT_SEXT
                              : NdOp::INT_ZEXT;
          Extend.Addr = LOp.Addr;
          Extend.Output =
              ndVarToMedVar(NdVar::reg(ConventionRegs.IntReturnReg, Word));
          Extend.addInput(MOp.Output);
          MB.Ops.push_back(std::move(Extend));
        } else {
          for (unsigned I = 0; I != 2; ++I) {
            MedOp Part;
            Part.Opcode = NdOp::SUBBYTES;
            Part.Addr = LOp.Addr;
            Part.Output = ndVarToMedVar(
                NdVar::reg(ConventionRegs.IntReturnRegs[I], Word));
            Part.addInput(MOp.Output);
            Part.addInput(
                MedVar::makeConst(ConventionRegs.integerReturnWordOffset(I), 4,
                                  ConstantAddressProvenance::Scalar));
            MB.Ops.push_back(std::move(Part));
          }
        }
      }
      if (MOp.ScalarCallSignature && MOp.ScalarCallSignature->ReturnElements) {
        // The selected header owns every aggregate result register before SSA.
        // A following call may consume those fields without a single move.
        const auto &Signature = *MOp.ScalarCallSignature;
        const uint16_t Bytes = Signature.ReturnBytes / Signature.ReturnElements;
        for (uint16_t I = 0; I < Signature.ReturnElements; ++I) {
          MedOp Field;
          Field.Opcode = NdOp::SUBBYTES;
          Field.Addr = LOp.Addr;
          Field.Output =
              ndVarToMedVar(NdVar::reg(ConventionRegs.FPReturnRegs[I], Bytes));
          Field.addInput(MOp.Output);
          Field.addInput(MedVar::makeConst(I * Bytes, 4,
                                           ConstantAddressProvenance::Scalar));
          MB.Ops.push_back(std::move(Field));
          // A full-width field already defines the complete ABI carrier.
          // Only a narrow component needs a second, widened register view.
          if (Bytes < ConventionRegs.FPABIRegWidth) {
            MedOp Register;
            Register.Opcode = NdOp::INT_ZEXT;
            Register.Addr = LOp.Addr;
            Register.Output = ndVarToMedVar(NdVar::reg(
                ConventionRegs.FPReturnRegs[I], ConventionRegs.FPABIRegWidth));
            Register.addInput(MB.Ops.back().Output);
            MB.Ops.push_back(std::move(Register));
          }
        }
      }

      // i386 callee-cleanup: a checked runtime import or direct callee pops on
      // return (x86 `ret imm`, the SysV hidden struct-return (sret) pointer
      // pop) leaves the caller's stack pointer that many bytes higher than a
      // balanced call. The lifter modeled the CALL as SP-neutral, so add the
      // pop here -- before SSA, so the chain is well-formed -- and later stack
      // accesses (the cdecl `add esp, k` cleanup, the result-buffer reload) use
      // the corrected SP. A decoded tail jump has no continuation here: its
      // synthetic RETURN must stay next to the CALL, so argument recovery
      // recognizes the incoming stack rather than an ordinary call's stack.
      if ((MOp.Opcode == NdOp::CALL || MOp.Opcode == NdOp::INDIR_CALL) &&
          MOp.NumInputs >= 1 && !TailCall) {
        // A call that became direct during lowering can also name a
        // callee whose return pops its arguments.
        const auto Known = CallPops.find(&Physical);
        const uint32_t Pop = Known != CallPops.end() ? Known->second
                             : MOp.Inputs[0].isConst()
                                 ? PopAt(MOp.Inputs[0].ConstVal)
                             : RegisterCallSlot ? PopAt(RegisterCallSlot)
                                                : 0;
        if (Pop) {
          const auto &TRI = getTargetRegInfo(TheArch);
          MedVar Sp;
          Sp.Kind = MedVar::Reg;
          Sp.RegOff = TRI.StackPointer;
          Sp.Size = static_cast<uint16_t>(TRI.PointerSize);
          Sp.TheArch = TheArch;
          // Thread the SAME SSA variable the lifter uses for the stack pointer
          // (ndVarToMedVar keys registers by (RegOff,Size) in RegVarMap).  A
          // hand-built MedVar would otherwise keep the default id 0 — a foreign
          // variable — so buildSsa would split SP into two SSA names and a
          // loop- carried SP would take this call's intermediate +imm value
          // instead of the later balanced (post-`sub esp`) value, drifting each
          // iteration.
          auto SpKey = std::make_pair(static_cast<uint64_t>(TRI.StackPointer),
                                      static_cast<uint16_t>(TRI.PointerSize));
          auto SpIt = RegVarMap.find(SpKey);
          Sp.Id = (SpIt != RegVarMap.end()) ? SpIt->second
                                            : (RegVarMap[SpKey] = allocVarId());
          MedOp Adj;
          Adj.Opcode = NdOp::INT_ADD;
          Adj.Addr = LOp.Addr;
          Adj.Output = Sp;
          Adj.addInput(Sp);
          Adj.addInput(
              MedVar::makeConst(static_cast<uint64_t>(Pop),
                                static_cast<uint16_t>(TRI.PointerSize)));
          MB.Ops.push_back(Adj);
        }
      }
    }

    if (TheArch == Arch::AArch64 && Image)
      recoverAArch64SVERegisterClears(Func, MB, Low, *Image);
    Func.Blocks.push_back(std::move(MB));
  }

  // Probe the original instructions only for a physical register candidate
  // already identified in LowIR or by the Linux continuation contract.
  if (TheArch == Arch::AArch64 && Image && !Func.AArch64SVEContextRestore) {
    const auto hasVectorCandidate = [&] {
      if (!MayTransferQ || RegVarMap.empty() ||
          RegVarMap.rbegin()->first.first < a64reg::V(8))
        return false;
      auto V =
          RegVarMap.lower_bound({a64reg::V(8), aarch64_sve::kNeonStorageBytes});
      for (; V != RegVarMap.end() && V->first.first <= a64reg::V(31); ++V)
        if (V->first.second == aarch64_sve::kNeonStorageBytes)
          return true;
      return false;
    };
    if (HasPhysicalSVE || hasVectorCandidate())
      Func.AArch64SVEContextRestore =
          recoverAArch64SVEContextRestore(Low, *Image);
    if (!Func.AArch64SVEContextRestore) {
      const bool GeneralBank = CopiesAArch64ContextSP &&
                               RegVarMap.contains({a64reg::X19, 8}) &&
                               RegVarMap.contains({a64reg::X28, 8}) &&
                               RegVarMap.contains({a64reg::X30, 8});
      const bool SystemContext =
          HasAArch64SystemRegister && TransfersAArch64PlatformRegister;
      std::optional<AArch64LinuxRoutineABI> PhysicalEntryABI;
      if (const auto *Kernel = Image->AArch64LinuxKernel.get()) {
        const auto ABI = Kernel->RoutineABIs.find(Low.Entry);
        if (ABI != Kernel->RoutineABIs.end() &&
            (aarch64LinuxHasPhysicalEntry(ABI->second) ||
             aarch64LinuxMemoryRoutine(ABI->second) ||
             (HasMatrixTransfer &&
              ABI->second == AArch64LinuxRoutineABI::VoidFunction)))
          PhysicalEntryABI = ABI->second;
        else if (ABI == Kernel->RoutineABIs.end() &&
                 Kernel->ColdContinuations.contains(Low.Entry))
          PhysicalEntryABI = AArch64LinuxRoutineABI::TailBranchContinuation;
      }
      if (GeneralBank || SystemContext || PhysicalEntryABI ||
          (HasAArch64ExceptionReturn && Image->AArch64LinuxKernel))
        Func.AArch64SVEContextRestore =
            recoverAArch64GeneralRegisterContext(Low, *Image, PhysicalEntryABI);
    }
  }

  // Reconstruct loader-authenticated symbolic operands only in the source
  // view. Do this before any SSA pass can freeze their link-time bit patterns.
  if (isMIPS(TheArch))
    projectMIPSRelocatedImmediates(Func);

  // Before sub-register fixup: model calls to known i64-returning callees
  // (32-bit register-pair return EDX:EAX / R1:R0) as defining the pair. Running
  // ahead of fixupSubRegisters lets its implicit zero-extension widen BOTH the
  // low (EAX) and the synthesized high (EDX) halves into their 64-bit
  // containers symmetrically — otherwise only the low half (whose wide alias
  // survives from the call's original return-register output) reaches the
  // container and a post-call read of the high half resolves to the stale
  // pre-call value. buildSsa then creates the loop-carried high-half PHI for a
  // threaded i64 accumulator.  No-op unless the pipeline set the i64-callee set
  // (only known after whole-program return-type inference).
  size_t CopiedOps = 0;
  for (const auto &Block : Func.Blocks)
    CopiedOps += Block.Ops.size();
  if (Low.DecodedInstructionCount >
          static_cast<uint64_t>(limits::kMaxSSABuildOps) ||
      CopiedOps > limits::kMaxSSABuildOps) {
    LLVM_DEBUG(llvm::dbgs() << "LowIR -> MedIR: skipping SSA for " << Func.Name
                            << " insns=" << Low.DecodedInstructionCount
                            << " ops=" << CopiedOps << "\n");
    if (TheArch == Arch::X64 && Low.ExceptionMetadata &&
        Low.ExceptionMetadata->SEH)
      throw LowToMedConversionError(
          "Windows SEH establisher frame: SSA size limit prevents proof");
    // The unoptimized ops still carry their LowIR occurrences, so switch
    // selectors bind exactly as they would after the full pipeline.
    resolveSwitchSelectorPlans(Func);
    if (isPowerPC64ELFv1(TheArch))
      throw LowToMedConversionError(
          "PPC64 ELFv1 descriptor and TOC recovery requires SSA");
    if (Image && isPowerPC64ELFv2(TheArch) &&
        (Image->PPC64EntryContexts.contains(Low.Entry) ||
         !Image->PPC64LinkageStubs.empty()))
      throw LowToMedConversionError(
          "PPC64 ELFv2 entry and TOC recovery requires SSA");
    if (Image && !Image->PPC32PLTGOTDisplacements.empty())
      for (const auto &Block : Func.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
              Op.Inputs[0].isConst() &&
              Image->PPC32PLTGOTDisplacements.contains(Op.Inputs[0].ConstVal))
            throw LowToMedConversionError("PPC32 PIC PLT call requires SSA");
    if (TheArch == Arch::SPU && Fmt == BinaryFormat::ELF &&
        SourceReturnProjectionEnabled)
      for (const auto &B : Func.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead && Op.Opcode == NdOp::INDIR_CALL)
            throw LowToMedConversionError("SPU source callback requires SSA");
    Func.SkippedSSA = true;
    if (isPowerPC(TheArch) || TheArch == Arch::AArch64 || TheArch == Arch::SPU)
      materializePredicatedEffects(Func, Low);
    if (isMIPS(TheArch))
      requireMIPSSourceAccumulators(Func);
    if (QualifyMIPSReturns)
      throw LowToMedConversionError("MIPS source return proof requires SSA");
    projectOriginalAddressSelectors(Func);
    return Func;
  }

  try {
    modelSEHLocalUnwindExits(Func, UnwindEvidence);
    debugVerifyMedFunc(Func, "modelSEHLocalUnwindExits");

    x86_registration::RegistrationRoots(Low, TheArch, Fmt)
        .disconnectNoReturnFallthroughs(Func);
    bool BoundMIPSRecordCall = false;
    const auto *EntrySignature =
        bindSourceCalls(Func, Low, Fmt, BoundMIPSRecordCall);
    const bool RecordEntry = EntrySignature && EntrySignature->MIPSRecords;
    if (!MIPSRecordResult.empty()) {
      Func.MultiReturn.assign(MIPSRecordResult.begin(), MIPSRecordResult.end());
      Func.ExplicitMIPSRecordResult = true;
      for (auto &Block : Func.Blocks)
        for (auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::RETURN) {
            if (Op.NumInputs != 1)
              throw LowToMedConversionError(
                  "A MIPS record return lost its captured jump target");
            const auto Link = Op.Inputs[0];
            Op.NumInputs = 0;
            for (const auto &P : MIPSRecordResult)
              Op.addInput(ndVarToMedVar(NdVar::reg(P.RegOff, P.Size)));
            Op.addInput(Link);
          }
    }
    // The logical parameters can still fail to bind (for example when a stack
    // argument has a mutable home). Keep the already captured result operands
    // and their register banks for the physical entry in that case.
    if (RecordEntry && EntrySignature->ReturnType->Kind == NdTypeKind::Struct &&
        EntrySignature->ReturnComponents.size() == 2) {
      Func.MultiReturn.clear();
      for (const auto &P : EntrySignature->ReturnComponents)
        Func.MultiReturn.push_back(
            {P.RegisterOffset, P.ValueBytes,
             P.Kind == SourceABICarrierKind::FloatingRegister});
      Func.ExplicitMIPSRecordResult = true;
    }
    // A typed record can expose a private result buffer even in an image
    // whose ELF header carries no floating-point ABI metadata.
    const bool RequireMIPSReturnProof = QualifyMIPSReturns || RecordEntry ||
                                        Func.ExplicitMIPSRecordResult ||
                                        BoundMIPSRecordCall;
    MIPSReturnsQualified = !RequireMIPSReturnProof;
    modelKnownWideCallReturns(Func, LinuxWideSites);
    debugVerifyMedFunc(Func, "modelKnownWideCallReturns");

    modelSEHFinallyRegisters(Func);
    debugVerifyMedFunc(Func, "modelSEHFinallyRegisters");

    if (isMIPS(TheArch) && Image && Image->MIPS &&
        Image->MIPS->hasScalarFP32ABI(TheArch))
      projectMIPSFP32Registers(
          Func,
          [&](uint16_t Bytes) {
            MedVar Value;
            Value.Kind = MedVar::Temp;
            Value.Id = allocVarId();
            Value.Size = Bytes;
            Value.TheArch = TheArch;
            return Value;
          },
          [&](unsigned Even) {
            return ndVarToMedVar(NdVar::reg(mipsreg::w(Even), 8));
          });

    const X86LinuxCall *LinuxEntry = nullptr;
    bool XenBridge = false;
    std::optional<X86LinuxCall> Wrapper;
    // A selected definition must agree with the fixed void or zero-argument
    // contract used at its callers. A stack reservation made with PUSH
    // is not an additional C parameter. For a boolean result observe
    // AL before subregister repair: MOV EAX, ECX after SETcc CL needs
    // a slice of the reaching EAX, not a distinct live-in AL.
    if (LinuxCalls && SourceReturnProjectionEnabled && !BoundEntry &&
        !Func.SourceTypeHint &&
        (!SourceEntryTypeHints ||
         !SourceEntryTypeHints->contains(Func.Entry)) &&
        (!UserPrototypeCallees ||
         !UserPrototypeCallees->contains(Func.Entry))) {
      auto It = LinuxCalls->Direct.find(Func.Entry);
      if (It == LinuxCalls->Direct.end() && Image &&
          !LinuxCalls->ParavirtWrappers.empty())
        Wrapper = LinuxCalls->paravirtWrapper(*Image, Func.Entry);
      // A selected Xen trampoline must not impose the register count
      // of its jump destination on every caller. The source bridge takes
      // the selector and a variable number of integer payload words.
      if (Image && !Image->IsRelocatable &&
          LinuxCalls->XenTrampoline == Func.Entry &&
          Func.Name == "__SCT__xen_hypercall" && !Func.AnalystStackFrame) {
        Wrapper.emplace();
        Wrapper->Arguments.Parameters.push_back(
            {SourceABICarrierKind::IntegerRegister, x86reg::RDI, 0, 8});
        Wrapper->Result = x86reg::RAX;
        Wrapper->ResultBytes = 8;
        XenBridge = true;
      }
      if (Wrapper ||
          (It != LinuxCalls->Direct.end() &&
           (!It->second.Result || It->second.Arguments.Parameters.empty() ||
            It->second.BindDefinition ||
            It->second.UserStore != X86LinuxCall::Store::None))) {
        const auto &ABI = Wrapper ? *Wrapper : It->second;
        LinuxEntry = &ABI;
        BoundEntry = &ABI.Arguments;
        // A selected null static-call trampoline executes RET without
        // writing its result. Preserve the incoming physical lanes, not
        // a fabricated zero or a void declaration for the patched call.
        if (TheArch == Arch::X86 && ABI.BindDefinition &&
            llvm::StringRef(Func.Name).starts_with("__SCT__") &&
            Func.Blocks.size() == 1 && !Func.Blocks.front().Ops.empty()) {
          auto &Ops = Func.Blocks.front().Ops;
          auto &Ret = Ops.back();
          if (Ret.Opcode == NdOp::RETURN && Ret.Addr == Func.Entry) {
            auto LowWord = ndVarToMedVar(NdVar::reg(x86reg::RAX, 4));
            Ret.NumInputs = 0;
            if (ABI.ResultBytes == 8) {
              MedOp Join;
              Join.Opcode = NdOp::CONCAT;
              Join.Output.Kind = MedVar::Temp;
              Join.Output.Id = allocVarId();
              Join.Output.Size = 8;
              Join.Output.TheArch = TheArch;
              Join.Addr = Ret.Addr;
              Join.OriginSeq = Ret.OriginSeq;
              Join.addInput(ndVarToMedVar(NdVar::reg(x86reg::RDX, 4)));
              Join.addInput(LowWord);
              Ret.addInput(Join.Output);
              Ops.insert(Ops.end() - 1, std::move(Join));
            } else
              Ret.addInput(LowWord);
          }
        }
        // The linked C declaration can require EAX even when a sibling
        // transfer left a physical RAX use at the synthetic return.
        const bool WordResult = linkedEAXResult(TheArch, ABI);
        if (!ABI.Result || ABI.ResultBytes == 1 || WordResult ||
            ABI.UserStore != X86LinuxCall::Store::None)
          for (auto &Block : Func.Blocks)
            for (auto &Op : Block.Ops) {
              if (Op.Opcode != NdOp::RETURN)
                continue;
              if (!ABI.Result)
                Op.NumInputs = 0;
              else if (ABI.UserStore != X86LinuxCall::Store::None) {
                Op.NumInputs = 0;
                Op.addInput(
                    ndVarToMedVar(NdVar::reg(*ABI.Result, ABI.ResultBytes)));
              } else if (Op.NumInputs == 1 &&
                         Op.Inputs[0].Kind == MedVar::Reg &&
                         Op.Inputs[0].RegOff == *ABI.Result &&
                         Op.Inputs[0].Size == (WordResult ? 8 : 4))
                Op.Inputs[0] =
                    ndVarToMedVar(NdVar::reg(*ABI.Result, ABI.ResultBytes));
            }
      }
    }
    defineAVREntryZero(Func);
    composeAVRResult(Func);
    fixupSubRegisters(Func);
    debugVerifyMedFunc(Func, "fixupSubRegisters");

    // A Go function enters its body directly: the stack-growth path restarts
    // it unchanged (GoStackGrowth::Restarts).
    const std::optional<GoStackGrowth> GoGrowth =
        Image ? goStackGrowth(*Image, Low.Blocks) : std::nullopt;
    Func.ChecksGoStack = GoGrowth.has_value();
    if (GoGrowth && GoGrowth->Restarts)
      elideGoStackGrowth(Func, GoGrowth->GrowthStart, GoGrowth->SecondCheck);
    // A compiler wrapper of Go 1.25 and earlier hands a running panic's
    // recover() to the function it calls through the runtime's record, which
    // source C states through the support library instead.
    if (GoSupportLowering && Image && Image->ExceptionMetadata.GoModule &&
        std::binary_search(
            Image->ExceptionMetadata.GoModule->WrapperEntries.begin(),
            Image->ExceptionMetadata.GoModule->WrapperEntries.end(),
            Low.Entry) &&
        usesGoRegisterArguments(*Image, Low.Entry))
      if (const std::optional<uint64_t> Goroutine = goRoutineRegister(TheArch))
        elideGoWrapperPanicHandOff(Func, *Goroutine, GoGoroutinePanicOffset);
    const GPRReadWidths *OwnEntryReads = nullptr;
    if (CallEntryReadGPRs)
      if (const auto Reads = CallEntryReadGPRs->find(Low.Entry);
          Reads != CallEntryReadGPRs->end())
        OwnEntryReads = &Reads->second;
    // Keep the bound used by direct callers even if local simplification
    // removes an access to a word in the outgoing area.
    if (HasCall && OwnEntryReads && TheArch == Arch::X64 &&
        Fmt == BinaryFormat::COFF)
      for (size_t K = 0; K < ArgSlots; ++K)
        if (const auto Family = gprFamilyOf(TheArch, ArgRegs[K]);
            Family && (*OwnEntryReads)[*Family] == ConventionRegs.PointerSize)
          Func.Win64EntryWordReads |= 1u << K;
    // Go's internal ABI enters a function with X15 zero, and its calls keep
    // it so (CallRegisterContract::GoInternal).  Assembly that takes Go's
    // argument registers follows that ABI (goAssemblyTakesRegisterArguments):
    // `runtime.memclrNoHeapPointers` stores X15 as its zero.  So does a Duff's
    // device routine (goDuffDeviceAt), which compiled code alone calls, at
    // whichever entry: `runtime.duffzero` stores X15 sixty-four times.
    if (Image && TheArch == Arch::X64 && !Func.Blocks.empty() &&
        (usesGoRegisterArguments(*Image, Low.Entry) ||
         (goDuffDeviceAt(*Image, Low.Entry) &&
          Image->ExceptionMetadata.GoModule->RegisterArguments) ||
         (OwnEntryReads && goAssemblyTakesRegisterArguments(*Image, Low.Entry,
                                                            *OwnEntryReads)))) {
      MedOp Zero;
      Zero.Opcode = NdOp::COPY;
      Zero.Addr = Func.Blocks.front().StartAddr;
      Zero.Output = ndVarToMedVar(NdVar::reg(x86reg::XMM15, 16));
      Zero.addInput(MedVar::makeConst(0, 16));
      auto &EntryOps = Func.Blocks.front().Ops;
      EntryOps.insert(EntryOps.begin(), std::move(Zero));
    }

    simplifyCfg(Func);
    debugVerifyMedFunc(Func, "simplifyCfg");

    // ARM predication, MIPS annulled slots, PowerPC conditional transfers,
    // SPU event calls and AArch64 Linux alternatives use execution-unit guards.
    // Materialize that micro-CFG before SSA so the skip path keeps the incoming
    // architectural registers while the effect path receives the new
    // definitions.  Doing this in the LLVM emitter would be too late: SSA would
    // already have treated every effect as unconditional.
    materializePredicatedEffects(Func, Low);
    debugVerifyMedFunc(Func, "materializePredicatedEffects");

    // Apple clang's prologue stack-probe (____chkstk_darwin) is modeled as an
    // ordinary call returning in x0; clear that spurious output before SSA so
    // its liveness does not kill the live-in argument registers (the probe
    // preserves every register except x16/x17).  No-op unless the pipeline
    // provided the chkstk slot set (Mach-O only).
    neutralizeStackProbeCalls(Func);
    debugVerifyMedFunc(Func, "neutralizeStackProbeCalls");
    removeHybridCallCheckerCalls(Func);
    debugVerifyMedFunc(Func, "removeHybridCallCheckerCalls");
    refuseHybridVariadicCalls(Func);
    liftRuntimeRoutineCalls(Func);
    debugVerifyMedFunc(Func, "liftRuntimeRoutineCalls");
    modelArmDivModCalls(Func);
    debugVerifyMedFunc(Func, "modelArmDivModCalls");

    spu::CallbackEntries SPUCallbacks;
    if (TheArch == Arch::SPU && Fmt == BinaryFormat::ELF &&
        SourceReturnProjectionEnabled)
      spu::prepareFrameCalls(Func, SourceCalleeFunctions, NextVarId,
                             SPUCallbacks,
                             [&](const NdVar &V) { return ndVarToMedVar(V); });

    splitEntryLoopHeader(Func);
    debugVerifyMedFunc(Func, "splitEntryLoopHeader");
    splitSEHHandlerResumes(Func);
    debugVerifyMedFunc(Func, "splitSEHHandlerResumes");
    const bool PPC32PIC =
        Image && (TheArch == Arch::PPC32 || TheArch == Arch::PPC32LE) &&
        (!Image->PPC32PLTGOTDisplacements.empty() ||
         !Image->PPC32PICLiterals.empty());
    llvm::DenseMap<uint32_t, uint32_t> PPC32Calls;
    if (PPC32PIC && !Image->PPC32PLTGOTDisplacements.empty())
      PPC32Calls = preparePPC32PLTCalls(
          Func, *Image,
          ndVarToMedVar(NdVar::reg(integerreg::gpr(ppc_elf::PPC32GOTRegister),
                                   ppc_elf::PPC32WordSize)));
    PPC64LinkageCalls PPC64Calls;
    if (Image && isPowerPC64(TheArch) && Fmt == BinaryFormat::ELF) {
      auto TOC = ndVarToMedVar(
          NdVar::reg(integerreg::gpr(ppc_elf::TOCRegister), ppc_elf::WordSize));
      auto SP = ndVarToMedVar(NdVar::reg(getTargetRegInfo(TheArch).StackPointer,
                                         ppc_elf::WordSize));
      auto R12 = ndVarToMedVar(NdVar::reg(
          integerreg::gpr(ppc_elf::GlobalEntryRegister), ppc_elf::WordSize));
      PPC64Calls =
          preparePPC64LinkageCalls(Func, *Image, TOC, SP, R12, NextVarId);
    }
    if (!SavedMIPSFPRs.empty())
      for (auto &Block : Func.Blocks)
        for (auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::RETURN)
            for (uint64_t Reg : SavedMIPSFPRs)
              Op.addInput(ndVarToMedVar(NdVar::reg(Reg, 8)));
    buildSsa(Func, UnwindEvidence);
    const auto MIPSByteTransfer = [&](va_t Slot) {
      if (!Image || !Image->isELF() || Image->IsRelocatable ||
          Image->functionHasBytePatch(Func.Entry) ||
          (UserPrototypeCallees && UserPrototypeCallees->count(Slot)))
        return false;
      const auto *Imported = Image->findImportAt(Slot);
      return Imported && Imported->IATAddr == Slot &&
             importBytePointerCount(*Image, Slot, 3) != 0;
    };
    if (isMIPS(TheArch) && Physical && Image && Image->MIPS &&
        Image->MIPS->PICGP)
      recoverMIPSTransferSpills(Func, TheArch, *Image->MIPS->PICGP,
                                MIPSByteTransfer);
    if (PPC32PIC)
      recoverPPC32PICAddresses(Func, *Image, PPC32Calls);
    if (isPowerPC64ELFv1(TheArch) ||
        (Image && isPowerPC64ELFv2(TheArch) && Fmt == BinaryFormat::ELF))
      recoverPPC64ELFCalls(Func, Image, PPC64Calls, isPowerPC64ELFv1(TheArch));
    debugVerifyMedFunc(Func, "buildSsa");
    if (isMIPS(TheArch))
      requireMIPSSourceAccumulators(Func);
    if (RequireMIPSReturnProof) {
      unsigned ResultInputs = MIPSRecordResult.size();
      if (RecordEntry && EntrySignature->ReturnType->Kind != NdTypeKind::Void)
        ResultInputs = EntrySignature->ReturnType->Kind == NdTypeKind::Struct
                           ? EntrySignature->ReturnComponents.size()
                           : 1;
      llvm::SmallVector<uint32_t, 2> StaticAllocatorCalls;
      bool AllStaticCallsBound = true;
      if (StaticAllocatorSlots) {
        for (const auto &B : Func.Blocks) {
          for (size_t I = 0; I < B.Ops.size(); ++I) {
            const auto &Call = B.Ops[I];
            if (Call.Opcode == NdOp::CALL) {
              if (!Call.NumInputs || !Call.Inputs[0].isConst() ||
                  !SourceCalleeFunctions ||
                  !SourceCalleeFunctions->contains(Call.Inputs[0].ConstVal))
                AllStaticCallsBound = false;
              continue;
            }
            if (Call.Opcode != NdOp::INDIR_CALL)
              continue;
            const auto Bound =
                Call.NumInputs && Call.CallSiteId
                    ? resolveMedCallTarget(B, I, Call.Inputs[0],
                                           &CallTargetWork, TheArch, Image)
                    : std::nullopt;
            if (!Bound || !Bound->ThroughSlot ||
                B.Ops[Bound->LoadIndex].Output.Size != 4) {
              AllStaticCallsBound = false;
              continue;
            }
            if (StaticAllocatorSlots->contains(Bound->Address))
              StaticAllocatorCalls.push_back(Call.CallSiteId);
            else if (!StaticReleaseSlots->contains(Bound->Address))
              AllStaticCallsBound = false;
          }
        }
      }
      bool PrivateSaves = false;
      const auto IsLocalMIPSEntry = [&](va_t Entry) {
        return Image && mips::hasClassicProcedureMode(*Image) &&
               !Image->functionHasBytePatch(Func.Entry) &&
               !Image->functionHasBytePatch(Entry) &&
               Image->isFunctionEntryCandidateAt(Entry) &&
               Image->hasFunctionSymbolAt(Entry, nullptr,
                                          /*IncludeBoundaryGuesses=*/false);
      };
      MIPSReturnsQualified = hasMIPSSourceReturnTargets(
          Low, Func, TheArch, Fmt, ResultInputs, StaticAllocatorCalls,
          &Func.UsesStaticAllocatorBinding,
          !SavedMIPSFPRs.empty() ||
                  (StaticAllocatorSlots && AllStaticCallsBound)
              ? &PrivateSaves
              : nullptr,
          SavedMIPSFPRs, MIPSByteTransfer, MIPSFrames, IsLocalMIPSEntry,
          ImportedPointers, ImportedBuffers);
      if (StaticAllocatorSlots && AllStaticCallsBound)
        Func.PreservesStaticAllocationBindings = PrivateSaves;
      if (!SavedMIPSFPRs.empty()) {
        if (!PrivateSaves || !MIPSReturnsQualified)
          throw LowToMedConversionError(
              "MIPS n32 saved FPR restoration is not proven");
        for (auto &Block : Func.Blocks)
          for (auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::RETURN)
              Op.NumInputs -= SavedMIPSFPRs.size();
      }
      if (!MIPSReturnsQualified)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "MIPS source return target is not proven to preserve the incoming "
            "link and mode");
      if (RecordEntry || Func.ExplicitMIPSRecordResult)
        for (auto &Block : Func.Blocks)
          for (auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::RETURN)
              --Op.NumInputs;
    }

    // The x86 lifter's PUSHF and the ARM lifter's MRS of APSR.
    foldMachineFlagsIntoStatusImages(Func, NextVarId);
    debugVerifyMedFunc(Func, "foldMachineFlagsIntoStatusImages");

    // Model a call's floating-point/vector return (x86-64 returns it in XMM0, a
    // caller-saved vector register the lifter did not model the call as
    // defining). Done before copy propagation so a post-call read of the result
    // register is not folded back to the pre-call argument value. Model a
    // direct call's small struct-by-value return across multiple registers
    // (x86-64 eightbytes / AArch64 HFA) before modelCallFPReturn so it claims
    // the FP return register of a struct-returning call as one of the aggregate
    // fields rather than the lone scalar FP result.
    modelGoCallResults(Func);
    debugVerifyMedFunc(Func, "modelGoCallResults");
    modelCallStructReturn(Func);
    debugVerifyMedFunc(Func, "modelCallStructReturn");

    modelCallFPReturn(Func);
    debugVerifyMedFunc(Func, "modelCallFPReturn");

    // Model a call's x87 floating-point return on i386 (the cdecl convention
    // leaves it on the x87 top-of-stack, st0): reconnect the post-call `fstp`
    // read of st0 to the call's result, which the lifter did not model.
    modelCallX87Return(Func);
    debugVerifyMedFunc(Func, "modelCallX87Return");

    // Model a call's 64-bit integer return on 32-bit targets (i386 EDX:EAX,
    // ARM32 R1:R0): the lifter did not model the call as defining the high-half
    // register, so reconnect post-call reads of it to the call's high result.
    modelCallWideIntReturn(Func, TargetArch, nullptr, &SourceLow,
                           LinuxCalls != nullptr);
    debugVerifyMedFunc(Func, "modelCallWideIntReturn");

    // Post-SSA pass: fix sub-register reads that should reference a loop PHI.
    // When a sub-register (e.g. SIL) has SSAVer=0 (entry block definition)
    // but the current block has a PHI for a wider register (RSI), insert a
    // SUBBYTES and update the read to use the extracted value.
    {
      int NextVer = lowtomed_detail::nextDefinitionVersion(Func);

      for (auto &MB : Func.Blocks) {
        if (MB.Phis.empty())
          continue;
        // Only apply to loop headers (blocks that have themselves as a
        // predecessor).
        bool IsLoopHeader = false;
        for (int P : MB.Preds)
          if (P == MB.Id)
            IsLoopHeader = true;
        if (!IsLoopHeader)
          continue;
        std::map<uint64_t, const PhiNode *> PhiByRegOff;
        for (const auto &Phi : MB.Phis) {
          if (Phi.Output.Kind == MedVar::Reg && Phi.Output.Size > 0) {
            PhiByRegOff[Phi.Output.RegOff] = &Phi;
          }
        }
        if (PhiByRegOff.empty())
          continue;

        struct PostSSASub {
          size_t InsertBefore;
          MedOp Op;
          size_t OpIdx;
          uint8_t InpIdx;
          int NewVer;
        };
        std::vector<PostSSASub> Fixes;
        std::map<std::pair<int, uint64_t>, int> AlreadyFixed;

        for (size_t OI = 0; OI < MB.Ops.size(); ++OI) {
          auto &MOp = MB.Ops[OI];
          for (uint8_t I = 0; I < MOp.NumInputs; ++I) {
            auto &Inp = MOp.Inputs[I];
            if (Inp.Kind != MedVar::Reg || Inp.Size == 0 || Inp.SSAVer != 0)
              continue;
            // Direct RegOff match: if a PHI at the same RegOff has a wider
            // size, the current register is a sub-register of the PHI.
            {
              auto PhiIt = PhiByRegOff.find(Inp.RegOff);
              if (PhiIt == PhiByRegOff.end() ||
                  PhiIt->second->Output.Size <= Inp.Size)
                continue;
              auto FixKey = std::make_pair(Inp.Id, Inp.RegOff);
              auto FIt = AlreadyFixed.find(FixKey);
              int NewVarVer;
              if (FIt != AlreadyFixed.end()) {
                NewVarVer = FIt->second;
              } else {
                NewVarVer = NextVer++;
                AlreadyFixed[FixKey] = NewVarVer;
                MedOp Sub;
                Sub.Opcode = NdOp::SUBBYTES;
                Sub.Addr = MOp.Addr;
                Sub.Output = Inp;
                Sub.Output.SSAVer = NewVarVer;
                const auto &PhiOut = PhiIt->second->Output;
                MedVar Wide;
                Wide.Kind = MedVar::Reg;
                Wide.Id = PhiOut.Id;
                Wide.Size = PhiOut.Size;
                Wide.RegOff = PhiOut.RegOff;
                Wide.SSAVer = PhiOut.SSAVer;
                Wide.TheArch = TargetArch;
                Sub.addInput(Wide);
                Sub.addInput(MedVar::makeConst(0, 4));
                Fixes.push_back({OI, std::move(Sub), OI, I, NewVarVer});
              }
              Inp.SSAVer = NewVarVer;
            }
          }
        }
        for (auto It = Fixes.rbegin(); It != Fixes.rend(); ++It)
          MB.Ops.insert(MB.Ops.begin() + static_cast<long>(It->InsertBefore),
                        std::move(It->Op));
      }
    }

    // ARM/AArch64: a wide vector (Q) read at a loop header that
    // resolves to the loop-invariant preamble value because only its 64-bit
    // halves (D sub-registers) are loop-carried via phis.  Reconstruct from the
    // half phis.
    mergeLoopCarriedVectorReads(Func);
    debugVerifyMedFunc(Func, "mergeLoopCarriedVectorReads");

    if (TheArch == Arch::X86 && Image && !Low.I386GetPcOccurrences.empty())
      if (const auto GOT = Image->linkedI386GlobalOffsetTable()) {
        // Use the same POP witnesses here and on the final SSA below. The
        // bindings at this point must not survive the intervening rewrites.
        resolveI386GetPcModels(Func, Low.I386GetPcOccurrences);
        x86::bindI386GotData(Func, Low, *Image, *GOT);
        Func.I386GetPcModels.clear();
      }

    // A mask that changes a scalar's sign says how wide the scalar is, which
    // ABI discovery then finds for the parameter it arrived in.
    if (Image && readX86SignMasks(Func, TheArch, Fmt, *Image,
                                  [this] { return allocVarId(); }))
      debugVerifyMedFunc(Func, "readX86SignMasks");

    // A selection a dominating branch decides takes its arm before ABI
    // discovery, so the arm it never takes reads no register: `bsf` keeps
    // its destination where its source is zero, which a test before it
    // has ruled out.
    const bool Decided = foldDominatedSelects(Func);
    if (Decided)
      debugVerifyMedFunc(Func, "foldDominatedSelects");
    // A PHI arm that a selection never takes where the arm's edge leaves
    // reads no register (`ite ne; ldrne r3, [r5]; addeq r3, r0, #12` where
    // the load's guard skips it), and the merges that only fed that arm go
    // with it, before ABI discovery invents a parameter for what they read.
    if (foldUnobservedPhiArms(Func))
      debugVerifyMedFunc(Func, "foldUnobservedPhiArms");
    // Nor does a selection whose readers now read the arm that holds there:
    // `cmp r2, #0; movne r1, #0; strbne r1, [r2]` stores the zero, and what
    // R1 held is no parameter.
    if (Decided) {
      runDce(Func);
      debugVerifyMedFunc(Func, "runDce(selections)");
    }
    // A CPUID whose constant leaf ignores ECX reads no sub-leaf.
    if (TheArch == Arch::X64 || TheArch == Arch::X86)
      if (dropIgnoredCpuidSubleaves(Func))
        debugVerifyMedFunc(Func, "dropIgnoredCpuidSubleaves");

    // SGX's implicit register dependencies are conditional on EAX. Resolve
    // constant leaf selectors before ABI discovery, so an unused hardware
    // operand cannot become a source parameter or an unknown-register trap.
    const bool HasSgx =
        std::any_of(Func.Blocks.begin(), Func.Blocks.end(), [](const auto &B) {
          return std::any_of(B.Ops.begin(), B.Ops.end(), [](const auto &Op) {
            return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                   Op.Inputs[0].isConst() &&
                   (isX86SgxIntrinsic(
                        static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) ||
                    isX86BoundedLeafIntrinsic(
                        static_cast<Intrinsic>(Op.Inputs[0].ConstVal)));
          });
        });
    if (HasSgx) {
      propagate(Func);
      runDce(Func);
      debugVerifyMedFunc(Func, "SGX conditional inputs");
    }
    x86_registration::discardUnusedSEHCallInputs(Func);
    if (HasMIPSScalarValues) {
      // Remove unobserved HI/LO definitions, partial-load upper words and
      // dead merge values before ABI recovery invents input parameters.
      propagate(Func);
      runDce(Func);
      if (discardUnobservedMIPSMergeInputs(Func, Low, TheArch))
        runDce(Func);
      if (HasMIPSAccumulatorTransport) {
        requireMIPSSourceAccumulators(Func);
        for (const auto &Block : Func.Blocks)
          for (const auto &Op : Block.Ops)
            if (!Op.Dead && mipsScalarMedShapeIsValid(Op, TheArch) &&
                static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
                    Intrinsic::MIPSAccumulatorAfterWrite)
              throw LowToMedConversionError(mips::kAccumulatorHistoryUnknown);
      }
      debugVerifyMedFunc(Func, "MIPS scalar value projection");
    }
    GoArgumentSpillBegin.reset();
    GoArgumentSpillReads.reset();
    GoArgumentSpillFloats.clear();
    if (GoGrowth && usesGoRegisterArguments(*Image, Low.Entry)) {
      GPRReadWidths Reads{};
      const llvm::ArrayRef<uint64_t> Floats = goFloatArgumentRegisters(TheArch);
      for (const GoArgumentSpill &Spill : GoGrowth->Spills)
        if (llvm::is_contained(Floats, Spill.Register))
          GoArgumentSpillFloats.emplace_back(Spill.Register, Spill.Size);
        else if (Spill.Register / 8 < kX64VectorFamilyBase)
          Reads[Spill.Register / 8] = std::max<uint8_t>(
              Reads[Spill.Register / 8], static_cast<uint8_t>(Spill.Size));
      GoArgumentSpillReads = Reads;
      if (!GoGrowth->Spills.empty())
        GoArgumentSpillBegin = GoGrowth->Spills.front().EntryOffset;
    }
    GoFixedArguments.reset();
    if (Image) {
      GoFixedArguments = goWriteBarrierArguments(*Image, Low.Entry);
      if (!GoFixedArguments)
        GoFixedArguments =
            goRegisterStubArguments(*Image, Low.Entry, Low.Blocks);
      // A routine that runs in its caller's place takes the registers its
      // body reads (goInlinedRoutineOperands).
      if (!GoFixedArguments)
        GoFixedArguments = goInlinedRoutineOperands(*Image, Low.Entry);
      // Go assembly that takes registers of its own takes those its callers
      // bind (goEntryRegisterOperands).
      if (!GoFixedArguments && CallEntryReadGPRs && CallEntryIntegerArguments)
        if (const auto Reads = CallEntryReadGPRs->find(Low.Entry);
            Reads != CallEntryReadGPRs->end() &&
            goEntryRegisterOperands(*Image, Low.Entry, Reads->second))
          if (const auto Bound = CallEntryIntegerArguments->find(Low.Entry);
              Bound != CallEntryIntegerArguments->end())
            GoFixedArguments = Bound->second;
    }
    if (!BoundEntry) {
      // Omitted i386 callees use the same byte proof as selected bodies.
      // Their signature-only conversion does not enable source returns.
      const bool Shifted =
          TheArch == Arch::X86 && LinuxCalls && hasShiftedPartialWrite(Func);
      // The flag expressions for a shift can read the high lanes.
      // Only drop them if DCE has proved that no flag consumer remains.
      if (Shifted)
        runDce(Func);
      if (((SourceReturnProjectionEnabled && TheArch == Arch::X64) ||
           Shifted) &&
          discardUnreadRegisterSlices(Func, getTargetRegInfo(TheArch), Fmt)) {
        runDce(Func);
        debugVerifyMedFunc(Func, "discardUnreadRegisterSlices");
      }
    }
    if (SourceReturnProjectionEnabled &&
        return_contract::foldUnusedShiftCarriers(
            Func, getTargetRegInfo(TheArch), Fmt)) {
      runDce(Func);
      debugVerifyMedFunc(Func, "foldUnusedShiftCarriers");
    }
    if (isAVR(TheArch)) {
      // Fold the byte chains and the data addresses taken from the stack
      // pointer before ABI recovery reads the frame: an argument the caller
      // left on the stack, read through Y, is the entry stack pointer's.
      propagate(Func);
      runDce(Func);
      debugVerifyMedFunc(Func, "AVR folds before ABI recovery");
    }
    if (LinuxCalls && SourceReturnProjectionEnabled && !Func.SkippedSSA &&
        !BoundEntry)
      bindColdEntryComparison(Func, *Image);
    if (!SPUCallbacks.empty())
      spu::bindCallbackInputs(Func);
    detectCc(Func, TheArch, Fmt, BoundEntry, LinuxEntry, ForCallSignature);
    if (XenBridge)
      Func.IsVariadic = true;
    // An interrupt handler takes no arguments: what it reads of the
    // registers is the state of the code it interrupts, which it keeps.
    if (Func.PreservesAllRegisters) {
      Func.Params.clear();
      Func.TypedParams.clear();
    }
    completeX86RegistrationEntryParameters(Func);
    debugVerifyMedFunc(Func, "detectCc");

    propagate(Func);
    debugVerifyMedFunc(Func, "propagate");
    if (XenSelectors)
      LinuxCalls->refineXenArguments(
          Func, SourceReturnProjectionEnabled ? Image : nullptr);
    if (LinuxCalls && SourceReturnProjectionEnabled)
      bindX86LinuxExchanges(*Image, Func);
    // A bound call passes what the block stored in its outgoing slots; the
    // loads become dead, as for a call recovery takes from those stores.
    // The Linux binders match a pushed word by its load at the call.
    if (forwardBoundCallStackArguments(
            Func, LinuxCalls ? BoundStackStores::SameStackPointer
                             : BoundStackStores::Proven))
      debugVerifyMedFunc(Func, "forwardBoundCallStackArguments");

    eliminateFlags(Func);
    debugVerifyMedFunc(Func, "eliminateFlags");

    // Where ordinary arithmetic writes the flags, flag lowering leaves PF/AF/OF
    // writes that no remaining COND_BR reads.  Without DCE those become LLVMC
    // `__builtin_popcount` / flag SSA noise on `test`/`cmp` that only consume
    // ZF.
    if (getTargetRegInfo(TheArch).ArithmeticWritesFlags) {
      runDce(Func);
      debugVerifyMedFunc(Func, "runDce");
    }
    // Each condition is now one comparison.  A way no run takes goes before
    // anything asks what reaches a return or a read of the frame.
    if (SourceReturnProjectionEnabled && foldDecidedBranches(Func)) {
      propagate(Func);
      runDce(Func);
      debugVerifyMedFunc(Func, "foldDecidedBranches");
    }

    // Compiled Go code reads the goroutine its ABI keeps in a register.  On
    // arm64 every Go function does, before the internal ABI too: Go has kept
    // the goroutine in R28 since its arm64 port, where x86-64 kept it in
    // thread-local storage until R14 took it.
    // A write barrier of a register-ABI image finds its buffer through it
    // too (`MOVQ g_m(R14), R13`): compiled code alone calls it.
    // So does any other x86-64 assembly of such an image that Go code
    // enters, whatever ABI it declares: the register still holds what the
    // caller's internal ABI keeps there.  Assembly the platform enters, a
    // signal trampoline or a callback, only saves R14 for its caller, so the
    // one that addresses memory through the register as it was entered reads
    // the goroutine (addressesThroughEntryRegister): `runtime.mcall` saves
    // its caller's state in `g.sched` so.
    const std::optional<uint64_t> GoroutineRegister =
        goRoutineRegister(TheArch);
    const bool RegisterABIGoCode =
        Image && Image->ExceptionMetadata.GoModule &&
        Image->ExceptionMetadata.GoModule->RegisterArguments &&
        isGoCode(*Image, Low.Entry);
    if (Image &&
        (usesGoRegisterArguments(*Image, Low.Entry) ||
         (TheArch == Arch::AArch64 && isGoCode(*Image, Low.Entry)) ||
         (RegisterABIGoCode && goWriteBarrierAt(*Image, Low.Entry)) ||
         (RegisterABIGoCode && TheArch == Arch::X64 && GoroutineRegister &&
          addressesThroughEntryRegister(Func, *GoroutineRegister))))
      if (const std::optional<uint64_t> Goroutine =
              goRoutineRegister(TheArch)) {
        defineGoCurrentGoroutine(Func, *Goroutine);
        debugVerifyMedFunc(Func, "defineGoCurrentGoroutine");
      }
    // A closure it compiled reads the context its caller passes in a
    // register, as does Go code before its internal ABI that takes no
    // register argument (MedFunc::StackArgumentsOnly): a stub that takes some,
    // as Go 1.16's panicSliceAlen takes CX and DX, reads those instead.
    // Assembly Go code enters by the internal ABI is a closure's body too:
    // the compiler's closures for comparing values of a size they hold jump
    // to `runtime.memequal_varlen`, which reads it through the context
    // (`MOVQ 8(DX), BX`).  x86-64 assembly that takes Go's argument registers
    // is such code (goAssemblyTakesRegisterArguments).  arm64 summaries list
    // no entry reads, and there it is assembly that addresses memory through
    // the register as it was entered: what the platform enters only saves
    // X26 for its caller.
    const std::optional<uint64_t> ClosureContext =
        goClosureContextRegister(TheArch);
    const bool ClosureAssembly =
        RegisterABIGoCode && ClosureContext &&
        !usesGoRegisterArguments(*Image, Low.Entry) &&
        (TheArch == Arch::X64
             ? OwnEntryReads && goAssemblyTakesRegisterArguments(
                                    *Image, Low.Entry, *OwnEntryReads)
             : TheArch == Arch::AArch64 &&
                   addressesThroughEntryRegister(Func, *ClosureContext));
    if (Image && ClosureContext &&
        (Func.StackArgumentsOnly ||
         usesGoRegisterArguments(*Image, Low.Entry) || ClosureAssembly)) {
      defineGoClosureContext(Func, *ClosureContext);
      debugVerifyMedFunc(Func, "defineGoClosureContext");
    }
    // Compiled Go code sets the closure context for each call through a func
    // value and for each closure it calls by name, at the call or blocks
    // before it: a function Go's compiler compiled takes it where it reads
    // the register on entry, which no argument is.  The summaries track no
    // arm64 R26, which Go reserves for the context; a callee without a
    // summary takes it too.
    if (Image && ClosureContext &&
        (Func.StackArgumentsOnly ||
         usesGoRegisterArguments(*Image, Low.Entry))) {
      const std::optional<unsigned> ContextFamily =
          gprFamilyOf(TheArch, *ClosureContext);
      // Go assembly keeps register conventions of its own: gogo<> takes the
      // goroutine to resume in DX, which is no closure's context.
      const auto &GoModule = Image->ExceptionMetadata.GoModule;
      const auto Assembled = [&](va_t Callee) {
        if (!GoModule)
          return false;
        const auto &Ranges = GoModule->GoAssembly;
        const auto After = llvm::upper_bound(
            Ranges, Callee, [](va_t Address, const ExceptionAddressRange &R) {
              return Address < R.Begin;
            });
        return After != Ranges.begin() && std::prev(After)->contains(Callee);
      };
      passGoClosureContexts(Func, *ClosureContext, [&](va_t Callee) {
        if (Assembled(Callee) || (!usesGoRegisterArguments(*Image, Callee) &&
                                  !goTakesStackArguments(*Image, Callee)))
          return false;
        // A runtime entry the support library stands for is no closure.
        if (const Symbol *Named = Image->findSymbolAt(Callee);
            Named && goSupportCallFor(cNameOfSymbol(Named->Name, Image->Format,
                                                    Image->Arch)))
          return false;
        if (!ContextFamily || !CallEntryReadGPRs)
          return true;
        const auto Reads = CallEntryReadGPRs->find(Callee);
        return Reads == CallEntryReadGPRs->end() ||
               Reads->second[*ContextFamily] != 0;
      });
      debugVerifyMedFunc(Func, "passGoClosureContexts");
    }

    // Bind public LowIR selector occurrences only after every MedIR rewrite and
    // SSA/propagation pass has finished.  A source op that disappeared, was
    // duplicated, or no longer has the certified operand role deliberately
    // yields no plan; backends must fail closed rather than fall back to a
    // physical register-number scan.
    if (Image && foldImmutableTableScans(Func, *Image)) {
      propagateInvariantConstants(Func);
      runDce(Func);
      debugVerifyMedFunc(Func, "foldImmutableTableScans");
    }
    // The passes below add temporaries. Whatever numbered the values before
    // them, a new one repeats no identity the function already holds.
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        NextVarId = std::max(NextVarId, Phi.Output.Id + 1);
      for (const MedOp &Op : Block.Ops) {
        if (Op.Output.Kind == MedVar::Reg || Op.Output.Kind == MedVar::Temp)
          NextVarId = std::max(NextVarId, Op.Output.Id + 1);
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].Kind == MedVar::Reg ||
              Op.Inputs[I].Kind == MedVar::Temp)
            NextVarId = std::max(NextVarId, Op.Inputs[I].Id + 1);
      }
    }
    if (HasMIPSTrap && SourceReturnProjectionEnabled &&
        recoverGuardedMIPSWordDivisions(Func, TheArch,
                                        [this] { return allocVarId(); })) {
      runDce(Func);
      debugVerifyMedFunc(Func, "recoverGuardedMIPSWordDivisions");
    }
    // A constant division reads as the C that writes it once SSA and
    // propagation have settled its operations, before any selector plan
    // binds them.
    if (ConstantDivisionRecovery &&
        recoverConstantDivisions(Func, [this] { return allocVarId(); })) {
      runDce(Func);
      debugVerifyMedFunc(Func, "recoverConstantDivisions");
    }
    // So does a scalar SSE instruction of a function that leaves the
    // floating environment alone: C's operation.
    if (PlainX86Floating &&
        readX86FloatingAsC(Func, TheArch, Fmt, Image,
                           [this] { return allocVarId(); })) {
      runDce(Func);
      debugVerifyMedFunc(Func, "readX86FloatingAsC");
    }
    // A RET that pops a slot straddling the caller's return address jumps to
    // the word it pops.
    if (lowerX86ReturnTransfers(Func, TheArch, Fmt,
                                [this] { return allocVarId(); }))
      debugVerifyMedFunc(Func, "lowerX86ReturnTransfers");
    if (LinuxCalls && SourceReturnProjectionEnabled) {
      // Wait for copy propagation and dead flag elimination. Otherwise
      // unused carry/borrow calculations look like escaping cursor uses.
      if (HasSegmentAccess)
        bindPerCpuOffsets(Func, *Image);
      if (RepeatedCopies >= 2)
        bindLinkedFieldCopies(Func, *Image);
      if (!Func.SkippedSSA)
        bindLinkedCursors(Func, *Image, [this] { return allocVarId(); });
      if (HasMixedEfiCall && LinuxCalls->foldEfiSelectorSpill(Func)) {
        runDce(Func);
        debugVerifyMedFunc(Func, "foldEfiSelectorSpill");
      }
      preserveX86LinuxObservations(Func, *Image);
    }
    if (TheArch == Arch::SPU && Fmt == BinaryFormat::ELF &&
        SourceReturnProjectionEnabled) {
      bool Changed = spu::projectMemory(Func, SourceCalleeFunctions);
      Changed |= spu::dispatchCallbacks(Func, SPUCallbacks);
      if (Changed) {
        runDce(Func);
        debugVerifyMedFunc(Func, "projectSPUMemory");
      }
    }
    if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF)
      x86_registration::discardUnusedNestedFinallyStackRoots(Func);
    resolveSwitchSelectorPlans(Func);
    if (Image && !preserveComputedBranchScalars(Func, *Image))
      throw LowToMedConversionError(
          "computed code branch has an escaping or unproved numeric selector");
    projectOriginalAddressSelectors(Func);
    resolveScalarAddressModels(Func,
                               Low.RelocatedInstructionScalarModelOccurrences);
    resolveI386GetPcModels(Func, Low.I386GetPcOccurrences);
    resolveCxxContinuationExits(
        Func, Low,
        static_cast<uint16_t>(getTargetRegInfo(TheArch).PointerSize));

    LLVM_DEBUG(llvm::dbgs() << "LowIR -> MedIR: " << Func.Blocks.size()
                            << " blocks, " << Func.Params.size() << " params, "
                            << Func.Locals.size() << " locals\n");
  } catch (const LowToMedConversionError &) {
    throw;
  } catch (const std::exception &) {
    LLVM_DEBUG(llvm::dbgs() << "LowIR -> MedIR: SSA/rewrite threw; keeping "
                               "copied blocks for "
                            << Func.Name << "\n");
  } catch (...) {
    LLVM_DEBUG(llvm::dbgs() << "LowIR -> MedIR: SSA/rewrite threw; keeping "
                               "copied blocks for "
                            << Func.Name << "\n");
  }
  if (!MIPSReturnsQualified)
    throw LowToMedConversionError(
        "MIPS source return target qualification did not complete");
  return Func;
}

void LowToMedConverter::resolveCxxContinuationExits(MedFunc &Func,
                                                    const LowFunc &Low,
                                                    uint16_t PointerSize) {
  Func.CxxContinuationExits.clear();
  Func.CxxContinuationExitAnalysisComplete = false;
  if (!Low.CxxContinuationExitAnalysisComplete || PointerSize == 0)
    return;

  using OccurrenceKey = std::pair<va_t, int>;
  std::set<OccurrenceKey> SeenOccurrences;
  std::vector<MedCxxContinuationExitEvidence> BoundExits;
  BoundExits.reserve(Low.CxxContinuationExits.size());

  for (const LowCxxContinuationExitEvidence &Evidence :
       Low.CxxContinuationExits) {
    const OccurrenceKey Key{Evidence.ReturnAddr, Evidence.ReturnSeq};
    if (Evidence.ReturnAddr == InvalidVA || Evidence.ReturnSeq < 0 ||
        !SeenOccurrences.insert(Key).second ||
        !std::is_sorted(Evidence.Targets.begin(), Evidence.Targets.end()) ||
        std::adjacent_find(Evidence.Targets.begin(), Evidence.Targets.end()) !=
            Evidence.Targets.end() ||
        std::find(Evidence.Targets.begin(), Evidence.Targets.end(),
                  InvalidVA) != Evidence.Targets.end() ||
        (!Evidence.Complete && !Evidence.Targets.empty()))
      return;

    const MedBlock *BoundBlock = nullptr;
    const MedOp *BoundReturn = nullptr;
    for (const MedBlock &Block : Func.Blocks) {
      for (const MedOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::RETURN || Op.Addr != Evidence.ReturnAddr ||
            Op.OriginSeq != Evidence.ReturnSeq)
          continue;
        if (BoundReturn)
          return;
        BoundBlock = &Block;
        BoundReturn = &Op;
      }
    }
    if (!BoundBlock || !BoundReturn || BoundReturn->NumInputs != 1 ||
        BoundReturn->Inputs[0].Size != PointerSize)
      return;

    MedCxxContinuationExitEvidence Bound;
    Bound.ReturnAddr = Evidence.ReturnAddr;
    Bound.ReturnSeq = Evidence.ReturnSeq;
    Bound.BlockId = BoundBlock->Id;
    Bound.ReturnValue = BoundReturn->Inputs[0];
    Bound.Targets = Evidence.Targets;
    Bound.Complete = Evidence.Complete;
    BoundExits.push_back(std::move(Bound));
  }

  Func.CxxContinuationExits = std::move(BoundExits);
  Func.CxxContinuationExitAnalysisComplete = true;
}

void LowToMedConverter::resolveScalarAddressModels(
    MedFunc &Func,
    const std::vector<RelocatedInstructionScalarModelOccurrence> &Models) {
  Func.ScalarAddressModels.clear();
  for (const RelocatedInstructionScalarModelOccurrence &Model : Models) {
    if (Model.InstructionAddr == InvalidVA || Model.OpSeq < 0 ||
        Model.Width == 0 || Model.OutputWitness.Size != Model.Width ||
        (!Model.OutputWitness.isReg() && !Model.OutputWitness.isTemp()))
      continue;

    const MedVar Expected = ndVarToMedVar(Model.OutputWitness);
    std::optional<MedVar> Bound;
    bool Ambiguous = false;
    for (const MedBlock &Block : Func.Blocks) {
      for (const MedOp &Op : Block.Ops) {
        if (Op.Addr != Model.InstructionAddr || Op.OriginSeq != Model.OpSeq ||
            Op.Opcode != Model.OutputOpcode || Op.Output.Size != Model.Width)
          continue;
        const MedVar &Candidate = Op.Output;
        const bool SameLane =
            !Candidate.isConst() && Candidate.Kind == Expected.Kind &&
            Candidate.Id == Expected.Id && Candidate.Size == Expected.Size &&
            (Candidate.Kind != MedVar::Reg ||
             Candidate.RegOff == Expected.RegOff);
        if (!SameLane)
          continue;
        if (Bound) {
          Ambiguous = true;
          break;
        }
        Bound = Candidate;
      }
      if (Ambiguous)
        break;
    }
    if (Ambiguous || !Bound)
      continue;
    Func.ScalarAddressModels.push_back({Model.Model, *Bound});
  }
}

void LowToMedConverter::resolveI386GetPcModels(
    MedFunc &Func, const std::vector<I386GetPcOccurrence> &Occurrences) {
  Func.I386GetPcModels.clear();
  using Key = std::tuple<int, int, int, uint16_t, int>;
  auto keyFor = [](const MedVar &Value) {
    return Key{static_cast<int>(Value.Kind), Value.Id, Value.SSAVer, Value.Size,
               Value.RegOff};
  };
  std::map<Key, MedI386GetPcModel> BoundModels;
  std::set<Key> Ambiguous;

  for (const I386GetPcOccurrence &Occurrence : Occurrences) {
    if (!Occurrence.RawPCAuthenticated ||
        Occurrence.InstructionAddr == InvalidVA || Occurrence.OpSeq < 0 ||
        Occurrence.OutputOpcode != NdOp::COPY ||
        Occurrence.OutputWitness.Size != 4 ||
        (!Occurrence.OutputWitness.isReg() &&
         !Occurrence.OutputWitness.isTemp()) ||
        !Occurrence.InputWitness.isTemp() || Occurrence.InputWitness.Size != 4)
      continue;

    const MedVar Expected = ndVarToMedVar(Occurrence.OutputWitness);
    const MedVar ExpectedInput = ndVarToMedVar(Occurrence.InputWitness);
    std::optional<MedI386GetPcModel> Bound;
    bool Multiple = false;
    bool SawSurvivingCopy = false;
    for (const MedBlock &Block : Func.Blocks) {
      for (const MedOp &Op : Block.Ops) {
        if (Op.Addr != Occurrence.InstructionAddr ||
            Op.OriginSeq != Occurrence.OpSeq ||
            Op.Opcode != Occurrence.OutputOpcode || Op.Output.Size != 4)
          continue;
        const MedVar &Candidate = Op.Output;
        const bool SameLane =
            !Candidate.isConst() && Candidate.Kind == Expected.Kind &&
            Candidate.Id == Expected.Id && Candidate.Size == Expected.Size &&
            (Candidate.Kind != MedVar::Reg ||
             Candidate.RegOff == Expected.RegOff);
        if (!SameLane)
          continue;
        SawSurvivingCopy = true;
        if (Op.NumInputs != 1)
          continue;
        const MedVar &CandidateInput = Op.Inputs[0];
        const bool SameInputLane =
            !CandidateInput.isConst() &&
            CandidateInput.Kind == ExpectedInput.Kind &&
            CandidateInput.Id == ExpectedInput.Id &&
            CandidateInput.Size == ExpectedInput.Size &&
            (CandidateInput.Kind != MedVar::Reg ||
             CandidateInput.RegOff == ExpectedInput.RegOff);
        if (!SameInputLane)
          continue;
        if (Bound) {
          Multiple = true;
          break;
        }
        Bound =
            MedI386GetPcModel{Candidate, CandidateInput, Occurrence.PCValue};
      }
      if (Multiple)
        break;
    }
    // Propagation can redirect every user of the POP's architectural COPY to
    // its input and DCE can then remove that COPY.  The CFG proof still names
    // the exact POP LOAD temporary.  Bind that surviving producer only when
    // there is no conflicting rewritten COPY, and require one matching LOAD at
    // the same instruction before the original COPY sequence.  Its raw stack
    // load remains in MedIR; only an address expression derived from this
    // authenticated SSA value may fold to the call-next PC.
    if (!Multiple && !Bound && !SawSurvivingCopy) {
      const MedVar *PopLoad = nullptr;
      for (const MedBlock &Block : Func.Blocks) {
        for (const MedOp &Op : Block.Ops) {
          if (Op.Addr != Occurrence.InstructionAddr ||
              Op.OriginSeq >= Occurrence.OpSeq || Op.Opcode != NdOp::LOAD ||
              Op.NumInputs != 1 ||
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              Op.Output.Kind != ExpectedInput.Kind ||
              Op.Output.Id != ExpectedInput.Id ||
              Op.Output.Size != ExpectedInput.Size)
            continue;
          if (PopLoad) {
            Multiple = true;
            break;
          }
          PopLoad = &Op.Output;
        }
        if (Multiple)
          break;
      }
      if (PopLoad)
        Bound = MedI386GetPcModel{MedVar{}, *PopLoad, Occurrence.PCValue};
    }
    if (Multiple || !Bound)
      continue;

    const Key BoundKey =
        keyFor(Bound->Output.Size != 0 ? Bound->Output : Bound->Value);
    if (Ambiguous.count(BoundKey))
      continue;
    auto [It, Inserted] = BoundModels.emplace(BoundKey, *Bound);
    if (!Inserted && It->second.PCValue != Occurrence.PCValue) {
      BoundModels.erase(It);
      Ambiguous.insert(BoundKey);
    }
  }

  for (const auto &[BoundKey, Model] : BoundModels) {
    (void)BoundKey;
    Func.I386GetPcModels.push_back(Model);
  }
}

void LowToMedConverter::resolveSwitchSelectorPlans(MedFunc &Func) {
  Func.SwitchSelectorPlans.clear();
  struct BoundSelector {
    int BlockId = -1;
    MedVar Value = {};
  };
  std::map<int, const MedBlock *> Blocks;
  for (const MedBlock &Block : Func.Blocks)
    if (!Blocks.emplace(Block.Id, &Block).second)
      return;
  auto bindUseRef = [&](const JumpTableSelectorUseRef &Ref, int DispatchBlock,
                        const std::set<int> *AllowedBlocks =
                            nullptr) -> std::optional<BoundSelector> {
    std::map<int, std::vector<MedVar>> Bindings;
    size_t Count = 0;
    for (const MedBlock &Block : Func.Blocks) {
      if (AllowedBlocks && !AllowedBlocks->count(Block.Id))
        continue;
      for (const MedOp &Op : Block.Ops) {
        if (Op.Addr != Ref.Addr || Op.OriginSeq != Ref.Seq ||
            Op.Opcode != Ref.ExpectedOpcode)
          continue;
        MedVar Candidate;
        if (Ref.Role == JumpTableSelectorUseRef::ValueRole::Input) {
          if (Ref.InputNo >= Op.NumInputs ||
              Op.Inputs[Ref.InputNo].Size != Ref.ExpectedSize)
            continue;
          Candidate = Op.Inputs[Ref.InputNo];
        } else {
          if (Op.Output.Size != Ref.ExpectedSize)
            continue;
          Candidate = Op.Output;
        }
        ++Count;
        Bindings[Block.Id].push_back(Candidate);
      }
    }
    // A CFG product (for example x87 TOP states) copies the instruction but
    // gives each dispatcher its own SSA lifetime. Every incoming path must
    // encounter the same occurrence before an independent entry. A surviving
    // use in a sibling clone cannot repair this clone's missing/changed use.
    std::optional<BoundSelector> Bound;
    if (AllowedBlocks) {
      // An edge-merged plan binds each explicitly admitted predecessor once;
      // the caller checks complete, one-to-one predecessor coverage below.
      if (Count == 1)
        Bound = BoundSelector{Bindings.begin()->first,
                              Bindings.begin()->second.front()};
    } else {
      std::set<int> Seen;
      std::vector<int> Work{DispatchBlock};
      size_t Remaining = limits::kMaxSSAFunctionOps;
      while (!Work.empty()) {
        if (Remaining-- == 0)
          return std::nullopt;
        const int Id = Work.back();
        Work.pop_back();
        if (!Seen.insert(Id).second)
          continue;
        const auto BlockIt = Blocks.find(Id);
        if (BlockIt == Blocks.end())
          return std::nullopt;
        if (const auto Found = Bindings.find(Id); Found != Bindings.end()) {
          if (Found->second.size() != 1 || (Bound && Bound->BlockId != Id))
            return std::nullopt;
          Bound = BoundSelector{Id, Found->second.front()};
          continue;
        }
        const MedBlock &Block = *BlockIt->second;
        if (Block.Preds.empty() || Block.Id == Func.Blocks.front().Id ||
            Func.ModuleAnalysisRoots.count(Block.StartAddr))
          return std::nullopt;
        if (Block.Preds.size() > Remaining)
          return std::nullopt;
        Remaining -= Block.Preds.size();
        Work.insert(Work.end(), Block.Preds.begin(), Block.Preds.end());
      }
    }
    if (!Bound || Bound->Value.Size == 0 || Bound->Value.isConst())
      return std::nullopt;
    return Bound;
  };

  for (const JumpTable &JT : Func.JumpTables) {
    for (const MedBlock &Dispatch : Func.Blocks) {
      const size_t Branches = std::count_if(
          Dispatch.Ops.begin(), Dispatch.Ops.end(), [&](const MedOp &Op) {
            return Op.Addr == JT.InsnAddr && Op.Opcode == NdOp::INDIR_BR;
          });
      if (Branches != 1)
        continue;
      const auto Key = std::make_pair(JT.InsnAddr, Dispatch.Id);
      if (JT.CompositeSelectorUseRef) {
        const JumpTableCompositeSelectorUseRef &Composite =
            *JT.CompositeSelectorUseRef;
        if (!JT.TwoTableSelect || !JT.SelectorUseRefs.empty() ||
            Composite.RecipeKind !=
                JumpTableCompositeSelectorUseRef::Kind::SelectOffset)
          continue;
        auto ByteIndex = bindUseRef(Composite.ByteIndex, Dispatch.Id);
        auto Condition = bindUseRef(Composite.Condition, Dispatch.Id);
        if (!ByteIndex || !Condition ||
            ByteIndex->Value.Size != Composite.ResultSize)
          continue;

        MedSwitchSelectorPlan Plan;
        Plan.PlanKind = MedSwitchSelectorPlan::Kind::SelectOffset;
        Plan.Selector = ByteIndex->Value;
        Plan.Condition = Condition->Value;
        Plan.TrueOffset = Composite.TrueOffset;
        Plan.FalseOffset = Composite.FalseOffset;
        Plan.ResultSize = Composite.ResultSize;
        Func.SwitchSelectorPlans.emplace(Key, std::move(Plan));
        continue;
      }
      if (JT.SelectorUseRefs.empty() || JT.TwoTableSelect)
        continue;
      if (JT.SelectorUseRefs.size() > 1) {
        if (Dispatch.Preds.size() < 2 ||
            Dispatch.Preds.size() != JT.SelectorUseRefs.size())
          continue;
        const std::set<int> Preds(Dispatch.Preds.begin(), Dispatch.Preds.end());
        MedSwitchSelectorPlan Plan;
        Plan.PlanKind = MedSwitchSelectorPlan::Kind::EdgeMerged;
        std::set<int> SeenPreds;
        bool Valid = true;
        for (const JumpTableSelectorUseRef &Ref : JT.SelectorUseRefs) {
          auto Selector = bindUseRef(Ref, Dispatch.Id, &Preds);
          if (!Selector || Selector->Value.Size == 0 ||
              (Plan.ResultSize != 0 &&
               Selector->Value.Size != Plan.ResultSize) ||
              !SeenPreds.insert(Selector->BlockId).second) {
            Valid = false;
            break;
          }
          Plan.ResultSize = Selector->Value.Size;
          Plan.EdgeSelectors.emplace_back(Selector->BlockId, Selector->Value);
        }
        if (!Valid || SeenPreds != Preds)
          continue;
        std::sort(
            Plan.EdgeSelectors.begin(), Plan.EdgeSelectors.end(),
            [](const auto &A, const auto &B) { return A.first < B.first; });
        Func.SwitchSelectorPlans.emplace(Key, std::move(Plan));
        continue;
      }
      auto Selector = bindUseRef(JT.SelectorUseRefs.front(), Dispatch.Id);
      if (!Selector)
        continue;

      MedSwitchSelectorPlan Plan;
      Plan.PlanKind = MedSwitchSelectorPlan::Kind::Direct;
      Plan.Selector = Selector->Value;
      Plan.ResultSize = Selector->Value.Size;
      Func.SwitchSelectorPlans.emplace(Key, std::move(Plan));
    }
  }
}

//===----------------------------------------------------------------------===//
// NdVar -> MedVar conversion
//===----------------------------------------------------------------------===//

MedVar LowToMedConverter::ndVarToMedVar(const NdVar &VN) {
  MedVar MV;
  MV.Size = VN.Size;

  switch (VN.Space) {
  case VnodeSpace::REG: {
    auto Key = std::make_pair(VN.Offset, VN.Size);
    auto It = RegVarMap.find(Key);
    if (It != RegVarMap.end()) {
      MV.Kind = MedVar::Reg;
      MV.Id = It->second;
    } else {
      MV.Kind = MedVar::Reg;
      MV.Id = allocVarId();
      RegVarMap[Key] = MV.Id;
    }
    MV.RegOff = VN.Offset;
    MV.TheArch = TargetArch;

    {
      const auto &TRI = getTargetRegInfo(TargetArch);
      if (TRI.isFlag(VN.Offset, VN.Size))
        MV.Kind = MedVar::Flag;
    }
    break;
  }
  case VnodeSpace::TEMP: {
    auto Key = std::make_pair(VN.Offset, VN.Size);
    auto It = TempVarMap.find(Key);
    if (It != TempVarMap.end()) {
      MV.Kind = MedVar::Temp;
      MV.Id = It->second;
    } else {
      MV.Kind = MedVar::Temp;
      MV.Id = allocVarId();
      TempVarMap[Key] = MV.Id;
    }
    break;
  }
  case VnodeSpace::CONST: {
    MV =
        MedVar::makeConst(VN.Offset, VN.Size, VN.Provenance, VN.AddressOwnerVA);
    break;
  }
  case VnodeSpace::STACK: {
    MV.Kind = MedVar::Stack;
    for (const auto &Slot : StackSlots) {
      if (Slot.Offset == static_cast<int64_t>(VN.Offset) &&
          Slot.Size == VN.Size) {
        MV.Id = Slot.VarId;
        break;
      }
    }
    MV.StackOff = static_cast<int64_t>(VN.Offset);
    break;
  }
  default:
    MV.Kind = MedVar::Temp;
    MV.Id = allocVarId();
    break;
  }

  return MV;
}

} // namespace neverd
