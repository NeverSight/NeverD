//===- LLVMCStmtWriter.cpp - LLVM IR instruction rendering ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Instruction rendering for the LLVM IR C emitter: converts individual
/// LLVM instructions into C source lines.  Function-level orchestration
/// lives in LLVMCFuncWriter.cpp.
///
//===----------------------------------------------------------------------===//

#include "../CLogicalCondition.h"
#include "../COFFArmTrap.h"
#include "../CRecordCall.h"
#include "../CVaList.h"
#include "../HeaderPrototype.h"
#include "../LibraryPrototype.h"
#include "../UnalignedMemory.h"
#include "../WindowsPrintf.h"
#include "../render/X86/I386Regparm.h"
#include "../render/X86/I386SegmentPair.h"
#include "../render/X86/X64CallRCX.h"
#include "../render/X86/X86APXAtomic.h"
#include "../render/X86/X86AmxState.h"
#include "../render/X86/X86AtomicRmw.h"
#include "../render/X86/X86BitTest.h"
#include "../render/X86/X86Bound.h"
#include "../render/X86/X86BoundedLeaf.h"
#include "../render/X86/X86CompressExpand.h"
#include "../render/X86/X86DivRem.h"
#include "../render/X86/X86FPStateHelpers.h"
#include "../render/X86/X86Flags.h"
#include "../render/X86/X86FourSource.h"
#include "../render/X86/X86Hle.h"
#include "../render/X86/X86RepState.h"
#include "../render/X86/X86ReturnTransfer.h"
#include "../render/X86/X86Sgx.h"
#include "../render/X86/X86SystemState.h"
#include "../render/X86/X86UD0.h"
#include "../render/X86/X86Virtualization.h"
#include "../render/X86/X87NativeState.h"
#include "LLVMCAtomicOrdering.h"
#include "LLVMCIntegerCompare.h"
#include "LLVMCIntegerMinMax.h"
#include "LLVMCIntegerSaturation.h"
#include "LLVMCScalarUnary.h"
#include "LLVMCSourceStrings.h"
#include "LLVMCStackAllocation.h"
#include "LLVMCWriter.h"
#include "LLVMCX87Precision.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/IntegerMemorySource.h"
#include "neverd/backend/LLVMControlFlowFailure.h"
#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSBarrierSource.h"
#include "neverd/backend/MIPS/MIPSDSPSource.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSMSASource.h"
#include "neverd/backend/MIPS/MIPSScalarFPSource.h"
#include "neverd/backend/MachineInstructionText.h"
#include "neverd/backend/PowerPC/PowerPCFixedPointSource.h"
#include "neverd/backend/PowerPC/PowerPCFloatingSource.h"
#include "neverd/backend/PowerPC/PowerPCVMXSource.h"
#include "neverd/backend/RISCV/RISCVCounterSource.h"
#include "neverd/backend/RISCV/RISCVFloatingSource.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/render/AArch64/AArch64ExclusiveC.h"
#include "neverd/backend/c/render/AArch64/AArch64MemoryTagC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/backend/c/render/NativeVectorCall.h"
#include "neverd/backend/c/render/X86/X86LinuxSitesC.h"
#include "neverd/backend/c/render/X86/X86SegmentAsm.h"
#include "neverd/backend/c/render/X86/X87ContextRender.h"
#include "neverd/backend/c/render/X86/X87GuardedValueRender.h"
#include "neverd/backend/llvm/AArch64/AArch64SourceResultCall.h"
#include "neverd/backend/llvm/AArch64/LLVMAArch64AuthenticatedCall.h"
#include "neverd/backend/llvm/LLVMDivisorGuard.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LLVMSourceCallValue.h"
#include "neverd/backend/llvm/LLVMSourceSEHFilter.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/WindowsSEHEmulatedFrame.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/backend/llvm/X86/LLVMX86DivRem.h"
#include "neverd/backend/llvm/X86/LLVMX86DivideError.h"
#include "neverd/backend/llvm/X86/LLVMX86FPStateAsm.h"
#include "neverd/backend/llvm/X86/LLVMX86SHA.h"
#include "neverd/backend/llvm/X86/LLVMX86ShadowStackAsm.h"
#include "neverd/backend/llvm/X86/LLVMX86X87StateAsm.h"
#include "neverd/backend/llvm/X86/LLVMX87ConstantAsm.h"
#include "neverd/backend/llvm/X86/LLVMX87NativeState.h"
#include "neverd/backend/llvm/X86/LLVMX87ValueAsm.h"
#include "neverd/backend/llvm/X86/X86AmxNative.h"
#include "neverd/backend/llvm/X86/X86SgxNative.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedSyscallConvention.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ObjC/ObjCFormattedCalls.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Analysis/SimplifyQuery.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsAArch64.h"
#include "llvm/IR/IntrinsicsARM.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/SaveAndRestore.h"

#include <bit>
#include <cctype>
#include <climits>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string_view>

namespace neverd {

bool LLVMCWriter::needsCallSiteCType(const llvm::CallBase &Call) {
  const auto *Declared = llvm::dyn_cast<llvm::Function>(
      Call.getCalledOperand()->stripPointerCasts());
  return Declared && (Declared->getFunctionType() != Call.getFunctionType() ||
                      Declared->getCallingConv() != Call.getCallingConv());
}

namespace {

#define C_STACK_TEXT(Name, Text) constexpr llvm::StringLiteral Name = Text;
#include "neverd/backend/c/render/CStackIntrinsic.def"
std::string retainCallSiteCType(const llvm::CallBase &Call,
                                llvm::StringRef Type, std::string Cast) {
  if (!LLVMCWriter::needsCallSiteCType(Call))
    return Cast;
  // Clang can lower a directly cast function designator using its original
  // declaration's non-variadic ABI, dropping Windows x64's floating GPR copy.
  // A scalar compound literal supplies a value of the call's own pointer
  // type. It evaluates the target once, preserves the symbol declaration and
  // needs no volatile barrier; optimized C can still make a direct call.
  return "((" + Type.str() + "){" + Cast + "})";
}

/// ` /* dmb ishld */` for a call or fence that carries the instruction it
/// was lifted from, where its C leaves out that instruction's operand.
std::string instructionComment(const llvm::Instruction &I) {
  const std::string Text = machine_instruction_text::get(I);
  // An instruction without an operand (`isb`) says no more than its C.
  return Text.find(' ') == std::string::npos ? std::string()
                                             : " /* " + Text + " */";
}

constexpr uint32_t kCxxCatchConst = 0x1u;
constexpr uint32_t kCxxCatchVolatile = 0x2u;
constexpr uint32_t kCxxCatchReference = 0x8u;
constexpr uint32_t kCxxCatchAll = 0x40u;

// The constrained integer conversions printed below all follow the current
// rounding mode. Their last two arguments describe that environment, not
// values the C expression evaluates.
const llvm::Value *dynamicIntegerOperand(const llvm::CallBase &Call) {
  if (Call.arg_size() != 3)
    return nullptr;
  const auto MetadataText = [&](unsigned Index) -> llvm::StringRef {
    const auto *Value =
        llvm::dyn_cast<llvm::MetadataAsValue>(Call.getArgOperand(Index));
    const auto *String =
        Value ? llvm::dyn_cast<llvm::MDString>(Value->getMetadata()) : nullptr;
    return String ? String->getString() : llvm::StringRef();
  };
  const auto *Input = Call.getArgOperand(0);
  if ((!Input->getType()->isIntegerTy(32) &&
       !Input->getType()->isIntegerTy(64)) ||
      MetadataText(1) != "round.dynamic" ||
      (MetadataText(2) != "fpexcept.strict" &&
       MetadataText(2) != "fpexcept.ignore"))
    return nullptr;
  return Input;
}

// LLVM's definedness query deliberately stops at short expression depths and
// at unconstrained loads. C nevertheless has a total bitvector projection for
// this small integer sublanguage. Using that value for freeze is a valid
// refinement: it equals the LLVM value when defined, and chooses one stable
// value when poison-producing flags would make the LLVM result poison. This
// does not introduce C undefined behavior on an LLVM-defined execution.
// Shifts use bounded C counts, including on LLVM poison executions. A float
// or a double has a value under every comparison, arithmetic operation and
// conversion but the one to an integer it does not fit, which stays
// unsupported, as do unsafe division and uninitialized PHI cycles.
// Memory/call results are reused, never evaluated again.
bool freezeHasDefinedCProjection(const llvm::Value *Root,
                                 const llvm::DataLayout &Layout,
                                 const llvm::Instruction *Context,
                                 const llvm::DominatorTree &Dominators,
                                 const CEmitterOptions &Options,
                                 const auto &VectorGathers) {
  const Arch Architecture = Options.TheArch;
  std::vector<const llvm::Value *> Work{Root}, Anchors;
  std::set<const llvm::Value *> Seen, Defined;
  std::map<const llvm::Value *, std::vector<const llvm::Value *>> Users;
  size_t Budget = ::neverd::limits::backend::
      kLLVMCStmtWriterFreezeHasDefinedCProjectionBudget;
  while (!Work.empty()) {
    const auto *Value = Work.back();
    Work.pop_back();
    if (!Budget--)
      return false;
    if (!Seen.insert(Value).second)
      continue;
    // A projected cmpxchg captures both fields with one builtin. LLVM can
    // freeze the pair before extraction, or either individual result.
    if (const auto *Exchange = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(Value)) {
      if (Exchange->getPointerAddressSpace() != 0)
        return false;
      Anchors.push_back(Value);
      for (const auto *Input :
           {Exchange->getCompareOperand(), Exchange->getNewValOperand()}) {
        Users[Input].push_back(Value);
        Work.push_back(Input);
      }
      continue;
    }
    // A complete gather is printed as one C vector literal. Prove the
    // scalar expressions it actually reads, even for overwritten seeds.
    // A partial assembly has no such projection.
    if (const auto *Insert = llvm::dyn_cast<llvm::InsertElementInst>(Value)) {
      const auto Gather = VectorGathers.find(Insert);
      if (Gather == VectorGathers.end() || Work.size() > Budget ||
          Gather->second.size() > Budget - Work.size())
        return false;
      for (const auto *Lane : Gather->second) {
        Users[Lane].push_back(Value);
        Work.push_back(Lane);
      }
      continue;
    }
    auto *Type = llvm::dyn_cast<llvm::IntegerType>(Value->getType());
    if ((!Type && !Value->getType()->isPointerTy() &&
         !Value->getType()->isFloatTy() && !Value->getType()->isDoubleTy()) ||
        (Type && Type->getBitWidth() > 128) ||
        llvm::isa<llvm::UndefValue, llvm::PoisonValue>(Value))
      return false;
    if (llvm::isa<llvm::ConstantInt, llvm::ConstantPointerNull,
                  llvm::GlobalValue, llvm::AllocaInst, llvm::Argument,
                  llvm::FreezeInst>(Value)) {
      Anchors.push_back(Value);
      continue;
    }
    if (llvm::isGuaranteedNotToBeUndefOrPoison(Value, nullptr, Context,
                                               &Dominators)) {
      Anchors.push_back(Value);
      continue;
    }
    if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(Value)) {
      int64_t Offset = 0;
      const auto *Base =
          llvm::GetPointerBaseWithConstantOffset(GEP, Offset, Layout);
      std::optional<llvm::TypeSize> Size;
      if (const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Base))
        Size = Layout.getTypeAllocSize(Global->getValueType());
      else if (const auto *Local = llvm::dyn_cast<llvm::AllocaInst>(Base))
        Size = Local->getAllocationSize(Layout);
      else if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(Base))
        if (const auto Allocation = llvmc::cStackAllocation(*Call))
          if (const auto *Count =
                  llvm::dyn_cast<llvm::ConstantInt>(Call->getArgOperand(0))) {
            // Counted allocations have already become the emitter's private
            // allocation call. Keep its exact layout, without assuming a
            // dynamic count or wrapping the allocation's size.
            bool Overflow = false;
            const auto Bytes = Count->getValue().umul_ov(
                llvm::APInt(Allocation->CountBits, Allocation->Stride),
                Overflow);
            if (!Overflow)
              Size = llvm::TypeSize::getFixed(Bytes.getZExtValue());
          }
      if (!Size || Size->isScalable() || Offset < 0 ||
          uint64_t(Offset) > Size->getFixedValue())
        return false;
      Anchors.push_back(Value);
      continue;
    }
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Value)) {
      if (Load->getPointerAddressSpace() != 0 &&
          !isLLVMX86SegmentedAddressSpace(Load->getPointerAddressSpace()))
        return false;
      // The existing memory projection materializes this access. In C an
      // integer byte representation contains no LLVM poison bit.
      Anchors.push_back(Value);
      continue;
    }
    if (const auto *Atomic = llvm::dyn_cast<llvm::AtomicRMWInst>(Value)) {
      if (Atomic->getPointerAddressSpace() != 0)
        return false;
      // The atomic statement has already captured the old integer value.
      // Reusing that result must neither repeat nor weaken the operation.
      Anchors.push_back(Value);
      continue;
    }
    if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(Value)) {
      const auto *Callee = Call->getCalledFunction();
      // A direct call to an ordinary Win64 function on its native target
      // captures its scalar result just like a C call. The operands still
      // need their own proofs below.
      const bool NativeWin64 =
          Architecture == Arch::X64 && Options.Format == BinaryFormat::COFF &&
          Call->getCallingConv() == llvm::CallingConv::Win64 &&
          llvm::isa<llvm::CallInst>(Call) && Callee && !Callee->isIntrinsic() &&
          Callee->getCallingConv() == Call->getCallingConv();
      if (Call->hasOperandBundles() ||
          (Call->getCallingConv() != llvm::CallingConv::C && !NativeWin64))
        return false;
      // An invoke defines its scalar result only along its normal edge.
      // writeInvokedCall assigns it there just as for an ordinary call.
      // The intrinsic and assembly projections below are for calls only.
      if (!llvm::isa<llvm::CallInst>(Call) &&
          (!llvm::isa<llvm::InvokeInst>(Call) || Call->isInlineAsm() ||
           (Callee && Callee->isIntrinsic())))
        return false;
      if (Call->isInlineAsm()) {
        const auto &Asm = llvm::cast<llvm::CallInst>(*Call);
        // Only modeled assembly captures a register or loaded value once.
        if (!modeledSyscallInlineAsm(Architecture, Asm) &&
            !validateAArch64AddressMemoryCall(Architecture, Asm) &&
            !validateAArch64LinuxLoadCall(Architecture, Asm) &&
            !x86AtomicRmwCallPlan(Architecture, Asm) &&
            !isAArch64SystemRegisterRead(Architecture, Asm) &&
            !x86LinuxEntryRegister(Architecture, Asm))
          return false;
      }
      if (Callee && Callee->isIntrinsic()) {
        // These intrinsics have total scalar C projections. Their operands
        // still need the same definedness proof as ordinary arithmetic;
        // accepting the intrinsic alone would hide poison inputs.
        switch (Callee->getIntrinsicID()) {
        case llvm::Intrinsic::aarch64_ldxr:
        case llvm::Intrinsic::aarch64_ldaxr:
          // The exclusive builtin already captured the old integer.
          // Reuse it once, including when LLVM freezes a later cmpxchg
          // pair. Its address still needs the ordinary argument proof.
          if (Architecture != Arch::AArch64 || Call->arg_size() != 1 ||
              !Call->getArgOperand(0)->getType()->isPointerTy() ||
              Call->getArgOperand(0)->getType()->getPointerAddressSpace() != 0)
            return false;
          break;
        case llvm::Intrinsic::smin:
        case llvm::Intrinsic::smax:
        case llvm::Intrinsic::umin:
        case llvm::Intrinsic::umax:
        case llvm::Intrinsic::ctpop:
        case llvm::Intrinsic::ctlz:
        case llvm::Intrinsic::cttz:
        case llvm::Intrinsic::abs:
        case llvm::Intrinsic::uadd_sat:
        case llvm::Intrinsic::usub_sat:
        case llvm::Intrinsic::sadd_sat:
        case llvm::Intrinsic::ssub_sat:
        // A funnel shift's helper reduces the count modulo the width.
        case llvm::Intrinsic::fshl:
        case llvm::Intrinsic::fshr:
        case llvm::Intrinsic::bswap:
        case llvm::Intrinsic::bitreverse:
          if (!Type || Type->getBitWidth() > 64)
            return false;
          break;
        // A conversion from an integer, and one to an integer by the helper
        // that saturates, has a value for every input.
        case llvm::Intrinsic::experimental_constrained_sitofp:
        case llvm::Intrinsic::experimental_constrained_uitofp:
        case llvm::Intrinsic::fptosi_sat:
        case llvm::Intrinsic::fptoui_sat:
        case llvm::Intrinsic::fabs:
        case llvm::Intrinsic::copysign:
        case llvm::Intrinsic::sqrt:
          break;
        default:
          return false;
        }
      }
      // An ordinary integer C call materializes one returned bit pattern.
      // Reuse that value, without a new invocation or an LLVM noundef fact.
      // Its arguments must independently have a total projection: passing
      // poison is not necessarily immediate LLVM UB, so an unsafe argument
      // cannot be hidden behind the call's otherwise ordinary C result.
      Anchors.push_back(Value);
      for (const auto &Argument : Call->args()) {
        // The rounding mode a constrained operation states is no value.
        if (Argument->getType()->isMetadataTy())
          continue;
        Users[Argument].push_back(Value);
        Work.push_back(Argument);
      }
      // A called pointer is an operand like any other; assembly text is not
      // a value.
      if (!Callee && !Call->isInlineAsm()) {
        Users[Call->getCalledOperand()].push_back(Value);
        Work.push_back(Call->getCalledOperand());
      }
      continue;
    }
    // An address the linker computes, as an integer: the casts and sums of a
    // constant expression are those of the instructions below.
    if (const auto *Expression = llvm::dyn_cast<llvm::ConstantExpr>(Value)) {
      switch (Expression->getOpcode()) {
      case llvm::Instruction::PtrToInt:
      case llvm::Instruction::IntToPtr:
      case llvm::Instruction::Trunc:
      case llvm::Instruction::Add:
      case llvm::Instruction::Sub:
      case llvm::Instruction::Xor:
        break;
      default:
        return false;
      }
      for (const auto &Operand : Expression->operands()) {
        Users[Operand].push_back(Value);
        Work.push_back(Operand);
      }
      continue;
    }
    const auto *Inst = llvm::dyn_cast<llvm::Instruction>(Value);
    if (!Inst)
      return false;
    if (const auto *Extract = llvm::dyn_cast<llvm::ExtractValueInst>(Inst);
        Extract &&
        llvm::isa<llvm::AtomicCmpXchgInst>(Extract->getAggregateOperand())) {
      const auto *Pair = Extract->getAggregateOperand();
      Users[Pair].push_back(Value);
      Work.push_back(Pair);
      continue;
    }
    // One member of a call's result is part of the bit pattern the call
    // returned. As for a scalar result, the arguments need their own proof.
    if (llvm::isa<llvm::ExtractValueInst, llvm::ExtractElementInst>(Inst)) {
      if (const auto *Extract =
              llvm::dyn_cast<llvm::ExtractElementInst>(Inst)) {
        const auto *Vector = llvm::dyn_cast<llvm::FixedVectorType>(
            Extract->getVectorOperandType());
        const auto *Index =
            llvm::dyn_cast<llvm::ConstantInt>(Extract->getIndexOperand());
        if (!Vector || !Index ||
            Index->getValue().uge(Vector->getNumElements()))
          return false;
      }
      const auto AddResult = [&](const llvm::Value *Producer) {
        const auto *Call = llvm::dyn_cast<llvm::CallInst>(Producer);
        if (!Call || Call->hasOperandBundles() ||
            Call->getCallingConv() != llvm::CallingConv::C ||
            Work.size() > Budget || Call->arg_size() > Budget - Work.size())
          return false;
        if (const auto *Callee = Call->getCalledFunction();
            Callee && Callee->isIntrinsic())
          switch (Callee->getIntrinsicID()) {
          case llvm::Intrinsic::sadd_with_overflow:
          case llvm::Intrinsic::uadd_with_overflow:
          case llvm::Intrinsic::ssub_with_overflow:
          case llvm::Intrinsic::usub_with_overflow:
          case llvm::Intrinsic::smul_with_overflow:
          case llvm::Intrinsic::umul_with_overflow:
            break;
          default:
            // Native DIV/IDIV either faults at its original call or
            // defines both words. Still prove every operand below.
            if (!classifyX86DivRemNative(*Call, Architecture))
              return false;
            break;
          }
        for (const auto &Argument : Call->args()) {
          Users[Argument].push_back(Value);
          Work.push_back(Argument);
        }
        if (!Call->getCalledFunction() && !Call->isInlineAsm()) {
          Users[Call->getCalledOperand()].push_back(Value);
          Work.push_back(Call->getCalledOperand());
        }
        return true;
      };
      // A scalar extract can sink below a merge of aggregate calls. Check
      // each reaching producer and its operands under the same work budget;
      // the PHI copies a result, it never executes the call again.
      const auto *Source = Inst->getOperand(0);
      if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(Source)) {
        if (!llvm::isa<llvm::ExtractValueInst>(Inst) ||
            !Phi->getNumIncomingValues() ||
            Phi->getNumIncomingValues() > Budget)
          return false;
        Budget -= Phi->getNumIncomingValues();
        for (const auto &Incoming : Phi->incoming_values())
          if (!AddResult(Incoming.get()))
            return false;
      } else if (!AddResult(Source)) {
        return false;
      }
      Anchors.push_back(Value);
      continue;
    }
    if (Inst->getOpcode() == llvm::Instruction::SDiv ||
        Inst->getOpcode() == llvm::Instruction::UDiv ||
        Inst->getOpcode() == llvm::Instruction::SRem ||
        Inst->getOpcode() == llvm::Instruction::URem) {
      // Zero divisors and signed overflow are immediate LLVM UB, matching C.
      // A poison *operand*, however, may yield poison that an enclosing freeze
      // must define. Require LLVM-defined inputs, rather than reusing a
      // wrapping C refinement of an upstream poison-producing expression.
      // Dropping an `exact` flag then merely chooses the ordinary rounded
      // quotient.
      const bool DefinedInputs =
          llvm::all_of(Inst->operands(), [&](const llvm::Use &Operand) {
            return llvm::isGuaranteedNotToBeUndefOrPoison(Operand, nullptr,
                                                          Inst, &Dominators);
          });
      if (DefinedInputs) {
        Anchors.push_back(Value);
        continue;
      }
      // A poison or zero divisor is immediate LLVM UB as well, so on every
      // defined execution the divisor is a value, C's is that value, and it
      // is not zero: only the dividend can be the poison freeze defines. It
      // needs a total projection of its own. A signed division overflows in
      // C for the least dividend and -1, which is LLVM UB only when that
      // dividend is LLVM's own value rather than C's choice for a poison one.
      const llvm::SimplifyQuery Query(Layout, &Dominators, nullptr, Inst,
                                      /*UseInstrInfo=*/false,
                                      /*CanUseUndef=*/false);
      auto *Dividend = Inst->getOperand(0);
      auto *Denominator = Inst->getOperand(1);
      const bool Signed = Inst->getOpcode() == llvm::Instruction::SDiv ||
                          Inst->getOpcode() == llvm::Instruction::SRem;
      if (Signed &&
          !llvm::isGuaranteedNotToBeUndefOrPoison(Dividend, nullptr, Inst,
                                                  &Dominators) &&
          !llvm::isKnownNonEqual(
              Denominator, llvm::ConstantInt::getSigned(Type, -1), Query)) {
        // A divisor may equal -1, but not when this very dividend is
        // INT_MIN. Check both projections, including the guard inputs:
        // a matching select is not an independent definedness anchor.
        const auto *Choice = llvm::dyn_cast<llvm::SelectInst>(Denominator);
        if (!Choice || classifyDivisorGuard(Dividend, *Choice) !=
                           LLVMDivisorGuard::CoversSignedOverflow)
          return false;
        Users[Denominator].push_back(Value);
        Work.push_back(Denominator);
      }
      Users[Dividend].push_back(Value);
      Work.push_back(Dividend);
      continue;
    }
    switch (Inst->getOpcode()) {
    case llvm::Instruction::PHI:
      if (!Inst->getNumOperands())
        return false;
      break;
    case llvm::Instruction::Add:
    case llvm::Instruction::Sub:
    case llvm::Instruction::Mul:
    case llvm::Instruction::And:
    case llvm::Instruction::Or:
    case llvm::Instruction::Xor:
    case llvm::Instruction::Trunc:
    case llvm::Instruction::ZExt:
    case llvm::Instruction::SExt:
    case llvm::Instruction::PtrToInt:
    case llvm::Instruction::IntToPtr:
    case llvm::Instruction::ICmp:
    case llvm::Instruction::Select:
      break;
    case llvm::Instruction::FCmp:
    case llvm::Instruction::FNeg:
    case llvm::Instruction::FAdd:
    case llvm::Instruction::FSub:
    case llvm::Instruction::FMul:
    case llvm::Instruction::FDiv:
    case llvm::Instruction::FRem:
    case llvm::Instruction::FPExt:
    case llvm::Instruction::FPTrunc:
    case llvm::Instruction::SIToFP:
    case llvm::Instruction::UIToFP:
    case llvm::Instruction::BitCast:
      break;
    case llvm::Instruction::Shl:
    case llvm::Instruction::LShr:
    case llvm::Instruction::AShr:
      break;
    default:
      return false;
    }
    for (const auto &Operand : Inst->operands()) {
      Users[Operand].push_back(Value);
      Work.push_back(Operand);
    }
  }
  while (!Anchors.empty()) {
    const auto *Value = Anchors.back();
    Anchors.pop_back();
    if (!Budget--)
      return false;
    if (Defined.insert(Value).second)
      if (auto It = Users.find(Value); It != Users.end())
        Anchors.insert(Anchors.end(), It->second.begin(), It->second.end());
  }
  return Defined.size() == Seen.size();
}

std::optional<std::string> peelWrappedNot(const std::string &S) {
  if (S.size() < 3 || S[0] != '!' || S[1] != '(' || S.back() != ')')
    return std::nullopt;
  int Depth = 0;
  for (size_t I = 1; I < S.size(); ++I) {
    if (S[I] == '(')
      ++Depth;
    else if (S[I] == ')') {
      --Depth;
      if (Depth == 0 && I + 1 != S.size())
        return std::nullopt;
    }
  }
  if (Depth != 0)
    return std::nullopt;
  return S.substr(2, S.size() - 3);
}

std::string orSkipConds(std::string A, std::string B) {
  if (auto Left = peelWrappedNot(A))
    if (auto Right = peelWrappedNot(B))
      return "!(" +
             joinLogicalConditions(std::move(*Left), std::move(*Right),
                                   /*IsAnd=*/true) +
             ")";
  return joinLogicalConditions(std::move(A), std::move(B), /*IsAnd=*/false);
}

bool isCIdentifier(llvm::StringRef Name) {
  if (Name.empty() ||
      (!std::isalpha(static_cast<unsigned char>(Name.front())) &&
       Name.front() != '_'))
    return false;
  return llvm::all_of(Name, [](char Ch) {
    return std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_';
  });
}

std::string cxxTypeFromDescriptor(const BinaryImage *Img, va_t DescriptorVA) {
  if (!Img || !DescriptorVA)
    return {};
  const size_t PointerSize = Img->is64Bit() ? 8 : 4;
  if (DescriptorVA > InvalidVA - 2 * PointerSize)
    return {};
  const va_t NameVA = DescriptorVA + 2 * PointerSize;
  std::string Name;
  for (size_t I = 0; I < limits::kMaxMsvcTypeDescriptorNameBytes; ++I) {
    if (I > InvalidVA - NameVA)
      return {};
    const uint8_t *Byte = Img->readVA(NameVA + I, 1);
    if (!Byte)
      return {};
    if (*Byte == 0)
      break;
    Name.push_back(static_cast<char>(*Byte));
  }
  llvm::StringRef Mangled(Name);
  if (Mangled.starts_with(".?A") && Mangled.size() > 4) {
    llvm::StringRef Rest = Mangled.drop_front(4);
    const size_t At = Rest.find('@');
    if (At != llvm::StringRef::npos)
      Rest = Rest.take_front(At);
    if (isCIdentifier(Rest))
      return Rest.str();
  }
  return Name;
}
} // namespace

void LLVMCWriter::emitIndent(int N) { emitCIndent(OS.stream(), N); }

const llvm::AllocaInst *
LLVMCWriter::asAllocaPointer(const llvm::Value *V) const {
  if (!V)
    return nullptr;
  const auto *Alloca = llvm::dyn_cast<llvm::AllocaInst>(V->stripPointerCasts());
  // Arrays and mixed-width slots are backing memory, not assignable
  // scalar homes, even when the access is at offset zero.
  return Alloca && !Alloca->getAllocatedType()->isArrayTy() &&
                 !PartialAllocas.contains(Alloca)
             ? Alloca
             : nullptr;
}

bool LLVMCWriter::isThisFieldAddress(const llvm::Value *V) const {
  const auto Peeled = peelPointerOffset(V);
  return Peeled && DebugThisArg && Peeled->first == DebugThisArg &&
         Peeled->second != 0;
}

bool LLVMCWriter::isThisFieldValueHome(const llvm::AllocaInst *Slot) const {
  if (!Slot || !DebugThisArg)
    return false;
  auto Home = AllocaHomeValues.find(Slot);
  if (Home == AllocaHomeValues.end() || !Home->second)
    return false;
  const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Home->second);
  if (!LI)
    return false;
  return isThisFieldAddress(LI->getPointerOperand());
}

bool LLVMCWriter::isFrameFieldValueHome(const llvm::AllocaInst *Slot) const {
  if (!Slot || !SyntheticFrame)
    return false;
  auto Home = AllocaHomeValues.find(Slot);
  if (Home == AllocaHomeValues.end() || !Home->second)
    return false;
  const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Home->second);
  if (!LI)
    return false;
  const auto Peeled = peelPointerOffset(LI->getPointerOperand());
  return Peeled && Peeled->first == SyntheticFrame;
}

TypeRef
LLVMCWriter::recordPointerAllocaType(const llvm::AllocaInst *Slot) const {
  const auto Type = AllocaTypes.find(Slot);
  if (Type != AllocaTypes.end() && Type->second &&
      Type->second->Kind == NdTypeKind::Ptr && Type->second->Pointee &&
      Type->second->Pointee->Kind == NdTypeKind::Struct &&
      !Type->second->Pointee->SourceName.empty())
    return Type->second;
  return {};
}

bool LLVMCWriter::isTypedRecordCursorSlot(const llvm::AllocaInst *Slot) const {
  if (!Slot || ThisHomes.count(Slot))
    return false;
  // The checks below only exclude named record cursors. Most homes have no
  // such type, and their field checks can recursively peel other homes.
  if (!recordPointerAllocaType(Slot))
    return false;
  // `isThisFieldAddress` peels. A cursor whose last home is `load(cursor+k)`
  // (`m_pNext`) would recurse peel → cursor → this-field → peel.
  static thread_local int Depth = 0;
  if (Depth)
    return true;
  struct DepthGuard {
    int &D;
    explicit DepthGuard(int &D) : D(D) { ++D; }
    ~DepthGuard() { --D; }
  } Guard(Depth);
  // A home that holds `this+imm` is the address of a this-field, not a
  // heap cursor.  Walking through it names `this->m_pGem.p`.  Stopping
  // treats the slot as `CGemBase*` and reprints `*(uint64_t*)t`.
  if (auto Home = AllocaHomeValues.find(Slot);
      Home != AllocaHomeValues.end() && isThisFieldAddress(Home->second))
    return false;
  if (isFrameFieldValueHome(Slot))
    return false;
  return true;
}

bool LLVMCWriter::isTypedRecordCursorValue(const llvm::Value *V) const {
  if (!V)
    return false;
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V))
    return isTypedRecordCursorSlot(asAllocaPointer(LI->getPointerOperand()));
  if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(V))
    return isTypedRecordCursorSlot(AI);
  return false;
}

bool LLVMCWriter::allocaHasLoad(const llvm::AllocaInst *Slot) const {
  return Slot && !allocaUseFacts(Slot).Loads.empty();
}

bool LLVMCWriter::cursorSlotIsObserved(const llvm::AllocaInst *Slot) const {
  if (!Slot)
    return false;
  for (const llvm::User *U : Slot->users()) {
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U);
    if (!LI)
      continue;
    for (const llvm::User *LU : LI->users()) {
      if (llvm::isa<llvm::ICmpInst, llvm::CondBrInst, llvm::UncondBrInst,
                    llvm::ReturnInst>(LU))
        return true;
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(LU);
          SI && SI->getValueOperand() == LI)
        continue;
      if (llvm::isa<llvm::BinaryOperator, llvm::IntToPtrInst,
                    llvm::GetElementPtrInst, llvm::LoadInst>(LU))
        return true;
    }
  }
  return false;
}

const llvm::Value *
LLVMCWriter::allocaStoredValueBefore(const llvm::LoadInst *Load,
                                     bool BoundExpansion) const {
  if (!Load || !Load->isSimple() || !Load->getFunction())
    return nullptr;
  const auto *Slot = asAllocaPointer(Load->getPointerOperand());
  if (!Slot || allocaAddressTaken(Slot))
    return nullptr;
  // Printing a stored expression may revisit a load from before that store.
  // The current printer state is not reaching-definition evidence for it.
  // Index exact local stores once. Cross-block loads need the separate
  // reaching-definition proof below.
  if (LocalLoadValuesFor != Load->getFunction()) {
    LocalLoadValuesFor = Load->getFunction();
    LocalLoadValues.clear();
    LocalReachingValues.clear();
    ExactLocalLoadSlots.clear();
    for (const auto &B : *LocalLoadValuesFor) {
      llvm::DenseMap<const llvm::AllocaInst *, const llvm::Value *> Stores;
      llvm::DenseMap<const llvm::Value *, unsigned> ExpansionDepth;
      llvm::DenseMap<const llvm::Value *, unsigned> ExpansionCost;
      auto Expansion = [&](const llvm::Value *V) {
        // A definition outside this local index may itself inline a large
        // expression. Do not silently price an unmeasured instruction as a
        // leaf, including when basic blocks appear out of dominance order.
        if (llvm::isa<llvm::Instruction>(V) && !ExpansionCost.count(V))
          return std::pair(
              ::neverd::limits::backend::kLLVMCStmtWriterMaxForwardDepth,
              ::neverd::limits::backend::kLLVMCStmtWriterMaxForwardCost);
        return std::pair(ExpansionDepth.lookup(V),
                         std::max(1u, ExpansionCost.lookup(V)));
      };
      for (const auto &I : B) {
        unsigned Depth = 0, Cost = 1;
        for (const auto &Operand : I.operands()) {
          const auto [OperandDepth, OperandCost] = Expansion(Operand.get());
          Depth = std::max(Depth, OperandDepth);
          // Count duplicate operands twice: printed expressions are trees.
          Cost = std::min(
              ::neverd::limits::backend::kLLVMCStmtWriterMaxForwardCost,
              Cost + OperandCost);
        }
        if (!I.getType()->isVoidTy()) {
          ExpansionDepth[&I] = std::min(
              ::neverd::limits::backend::kLLVMCStmtWriterMaxForwardDepth,
              Depth + 1);
          ExpansionCost[&I] = Cost;
        }
        if (const auto *S = llvm::dyn_cast<llvm::StoreInst>(&I)) {
          if (const auto *A = asAllocaPointer(S->getPointerOperand()))
            Stores[A] = S->isSimple() ? S->getValueOperand() : nullptr;
        } else if (const auto *L = llvm::dyn_cast<llvm::LoadInst>(&I)) {
          // Long chains of mutable updates must not become deeply nested C
          // expressions or repeated recursive folding. A retained load is a
          // real snapshot and a fresh expression boundary.
          ExpansionDepth[L] = 0;
          ExpansionCost[L] = 1;
          const auto *A = asAllocaPointer(L->getPointerOperand());
          auto It = Stores.find(A);
          if (It != Stores.end() && It->second &&
              It->second->getType() == L->getType())
            LocalReachingValues[L] = It->second;
          if (It != Stores.end() && It->second &&
              It->second->getType() == L->getType() &&
              Expansion(It->second).first <
                  ::neverd::limits::backend::kLLVMCStmtWriterMaxForwardDepth &&
              Expansion(It->second).second <
                  ::neverd::limits::backend::kLLVMCStmtWriterMaxForwardCost) {
            LocalLoadValues[L] = It->second;
            ExpansionDepth[L] = ExpansionDepth.lookup(It->second) + 1;
            ExpansionCost[L] = ExpansionCost.lookup(It->second) + 1;
          }
        }
      }
    }
  }
  auto Exact = ExactLocalLoadSlots.find(Slot);
  if (Exact == ExactLocalLoadSlots.end()) {
    bool Valid = Slot->getAllocatedType()->isIntegerTy() ||
                 Slot->getAllocatedType()->isPointerTy();
    size_t Budget = ::neverd::limits::backend::kLLVMCStoredValueGraphWork;
    for (const auto *U : Slot->users()) {
      if (!Budget-- || !Valid) {
        Valid = false;
        break;
      }
      if (const auto *L = llvm::dyn_cast<llvm::LoadInst>(U))
        Valid &= L->isSimple() && L->getPointerOperand() == Slot &&
                 L->getType() == Slot->getAllocatedType();
      else if (const auto *S = llvm::dyn_cast<llvm::StoreInst>(U))
        Valid &= S->isSimple() && S->getPointerOperand() == Slot &&
                 S->getValueOperand() != Slot &&
                 S->getValueOperand()->getType() == Slot->getAllocatedType();
      else
        Valid = false;
    }
    Exact = ExactLocalLoadSlots.insert({Slot, Valid}).first;
  }
  if (!Exact->second)
    return nullptr;
  const auto &Definitions =
      BoundExpansion ? LocalLoadValues : LocalReachingValues;
  auto It = Definitions.find(Load);
  if (It != Definitions.end())
    return It->second;
  // Module include discovery also queries image addresses before a function's
  // dominance tree exists. Local reaching stores remain valid there, but a
  // cross-block query must belong to the currently analyzed function.
  const auto *Root = Dominators.getRootNode();
  if (!Root || Root->getBlock()->getParent() != Load->getFunction())
    return nullptr;
  if (InitializedAllocaLoads.count(Load))
    return CrossBlockLoadValues.lookup(Load);
  if (!Dominators.isReachableFromEntry(Load->getParent()))
    return nullptr;
  // A cross-block replacement needs the same reaching value on every path.
  // Query immutable stores, never the state left by printing another block.
  const llvm::Value *Common = nullptr;
  bool Conflicting = false;
  unsigned Budget = ::neverd::limits::backend::kLLVMCStoredValueTraversalWork;
  auto FindStore = [&](const llvm::Instruction *End) {
    for (const auto *I = End; I; I = I->getPrevNode()) {
      if (Budget == 0)
        return false;
      --Budget;
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(I);
          Store && Store->getPointerOperand() == Slot) {
        const auto *Value = Store->getValueOperand();
        Conflicting |= Common && Common != Value;
        Common = Value;
        return true;
      }
    }
    return false;
  };
  bool Initialized = true;
  if (!FindStore(Load->getPrevNode())) {
    llvm::SmallVector<const llvm::BasicBlock *, 16> Pending;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Seen;
    if (llvm::pred_empty(Load->getParent()))
      Initialized = false;
    else
      llvm::append_range(Pending, llvm::predecessors(Load->getParent()));
    while (Initialized && !Pending.empty()) {
      const auto *Predecessor = Pending.pop_back_val();
      if (!Seen.insert(Predecessor).second)
        continue;
      if (FindStore(Predecessor->getTerminator()))
        continue;
      if (Budget == 0 || llvm::pred_empty(Predecessor))
        Initialized = false;
      else
        llvm::append_range(Pending, llvm::predecessors(Predecessor));
    }
  }
  Initialized &= Budget != 0;
  InitializedAllocaLoads[Load] = Initialized;
  if (!Initialized || Conflicting || !Common)
    return nullptr;
  // Reprinting a memory read or call would move its observation past effects.
  // Admit only bounded, immutable arithmetic/address expressions here.
  unsigned Work = ::neverd::limits::backend::
      kLLVMCStmtWriterLLVMCWriterAllocaStoredValueBeforeWork;
  auto Stable = [&](auto &&Self, const llvm::Value *Value,
                    unsigned Depth) -> bool {
    if (Work == 0 ||
        Depth >
            ::neverd::limits::backend::
                kLLVMCStmtWriterLLVMCWriterAllocaStoredValueBeforeStableDepthLimit)
      return false;
    --Work;
    if (llvm::isa<llvm::Constant, llvm::Argument, llvm::AllocaInst>(Value))
      return true;
    const auto *Instruction = llvm::dyn_cast<llvm::Instruction>(Value);
    if (!Instruction ||
        !llvm::isa<llvm::BinaryOperator, llvm::CastInst,
                   llvm::GetElementPtrInst, llvm::ICmpInst>(Instruction))
      return false;
    return llvm::all_of(Instruction->operands(), [&](const llvm::Use &Operand) {
      return Self(Self, Operand.get(), Depth + 1);
    });
  };
  if (!Stable(Stable, Common, 0))
    return nullptr;
  CrossBlockLoadValues[Load] = Common;
  return Common;
}

void LLVMCWriter::noteAllocaStore(const llvm::AllocaInst *Slot,
                                  const llvm::Value *Stored) {
  if (!Slot || !Stored)
    return;
  AllocaLastValues[Slot] = Stored;
  if (auto Imm = foldImmediate(Stored))
    AllocaImmediates[Slot] = *Imm;
  else
    AllocaImmediates.erase(Slot);
  if (DebugThisArg) {
    if (auto Peeled = peelPointerOffset(Stored);
        Peeled && Peeled->first == DebugThisArg && Peeled->second == 0)
      ThisHomes.insert(Slot);
    else
      ThisHomes.erase(Slot);
  }
  if (TypeRef Ty = typeOfValue(Stored)) {
    AllocaTypes[Slot] = Ty;
    if (auto Text = ValueTexts.find(Stored); Text != ValueTexts.end())
      AllocaTexts[Slot] = Text->second;
    else if (!(Ty->Kind == NdTypeKind::Ptr && Ty->Pointee &&
               Ty->Pointee->Kind == NdTypeKind::Ptr))
      AllocaTexts.erase(Slot);
  } else if (auto It = AllocaTypes.find(Slot);
             It == AllocaTypes.end() || !It->second ||
             It->second->Kind != NdTypeKind::Ptr || !It->second->Pointee ||
             It->second->Pointee->Kind != NdTypeKind::Struct ||
             It->second->Pointee->SourceName.empty() ||
             It->second->Pointee->IsEnum) {
    AllocaTypes.erase(Slot);
    AllocaTexts.erase(Slot);
  }
}

bool LLVMCWriter::allocaLoadHasReachingStore(const llvm::LoadInst *Load) const {
  if (!Load || !Load->isSimple())
    return false;
  if (auto It = InitializedAllocaLoads.find(Load);
      It != InitializedAllocaLoads.end())
    return It->second;
  if (allocaStoredValueBefore(Load))
    return true;
  return InitializedAllocaLoads.lookup(Load);
}

bool LLVMCWriter::computedAllocaLoadIsForwarded(
    const llvm::LoadInst *LI) const {
  if (!LI)
    return false;
  const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
  if (!Slot || allocaAddressTaken(Slot) || joinFieldDefaultText(Slot))
    return false;
  if (const auto *Stored = allocaStoredValueBefore(LI))
    return !foldImmediate(Stored);
  return false;
}

std::optional<uint64_t>
LLVMCWriter::syntheticFrameOwnerOff(const llvm::Value *V) const {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto Peeled = peelPointerOffset(V);
        Peeled && Peeled->first == SyntheticFrame) {
      auto It = FrameSlots.find(Peeled->second);
      if (It != FrameSlots.end())
        return It->first;
      for (const auto &Slot : FrameSlots) {
        uint16_t Size = Slot.second.Type && Slot.second.Type->Size
                            ? Slot.second.Type->Size
                            : 0;
        if (!Size && Slot.second.CallType)
          Size = Slot.second.CallType->Size;
        if (Size < 8 || Slot.first > Peeled->second ||
            Peeled->second >= Slot.first + static_cast<uint64_t>(Size))
          continue;
        return Slot.first;
      }
      return Peeled->second;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const auto Peeled = peelPointerOffset(LI->getPointerOperand());
          Peeled && Peeled->first == SyntheticFrame) {
        V = LI->getPointerOperand();
        continue;
      }
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        if (auto It = AllocaHomeValues.find(Home);
            It != AllocaHomeValues.end() && It->second && It->second != V) {
          V = It->second;
          continue;
        }
        if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
            Prev && Prev != V) {
          V = Prev;
          continue;
        }
      }
      V = LI->getPointerOperand();
      continue;
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      V = Cast->getOperand(0);
      continue;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

bool LLVMCWriter::slotIsArgList(uint64_t Off) const {
  auto It = FrameSlots.find(Off);
  if (It == FrameSlots.end())
    return false;
  auto NamedArgList = [](const TypeRef &Ty) {
    if (!Ty || Ty->Kind != NdTypeKind::Struct || Ty->IsEnum ||
        Ty->SourceName.empty())
      return false;
    if (Ty->SourceName == "ArgList")
      return true;
    if (Ty->FieldDisplayOffsets.size() != Ty->FieldDisplayNames.size())
      return false;
    bool Types = false;
    bool Values = false;
    for (size_t I = 0; I < Ty->FieldDisplayOffsets.size(); ++I) {
      if (Ty->FieldDisplayOffsets[I] == 0 &&
          Ty->FieldDisplayNames[I] == "types_")
        Types = true;
      if (Ty->FieldDisplayOffsets[I] == 8 &&
          Ty->FieldDisplayNames[I] == "values_")
        Values = true;
    }
    return Types && Values;
  };
  return NamedArgList(It->second.CallType) || NamedArgList(It->second.Type);
}

bool LLVMCWriter::isLeftoverArgListSibling(uint64_t Off) const {
  auto It = FrameSlots.find(Off);
  if (It == FrameSlots.end() || It->second.AddressTaken || !slotIsArgList(Off))
    return false;
  for (const auto &Slot : FrameSlots) {
    if (Slot.first >= Off || !Slot.second.AddressTaken ||
        !slotIsArgList(Slot.first))
      continue;
    uint16_t Size =
        Slot.second.Type && Slot.second.Type->Size ? Slot.second.Type->Size : 0;
    if (!Size && Slot.second.CallType)
      Size = Slot.second.CallType->Size;
    if (Size < 8)
      Size = 16;
    if (Slot.first + static_cast<uint64_t>(Size) == Off)
      return true;
  }
  return false;
}

const llvm::CallBase *
LLVMCWriter::leftoverPackedCallResult(const llvm::BasicBlock *BB) const {
  if (!BB)
    return nullptr;
  auto IntegerCall = [&](const llvm::Value *V) -> const llvm::CallBase * {
    std::set<const llvm::Value *> Seen;
    while (V && Seen.insert(V).second) {
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
        if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(Cast)) {
          V = Cast->getOperand(0);
          continue;
        }
      }
      if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(V)) {
        V = Fr->getOperand(0);
        continue;
      }
      if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(V)) {
        llvm::Type *Ty = CB->getType();
        if (Ty && Ty->isIntegerTy() && !Ty->isIntegerTy(1))
          return CB;
        return nullptr;
      }
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
        if (const llvm::AllocaInst *Home =
                asAllocaPointer(LI->getPointerOperand())) {
          const llvm::Value *Best = nullptr;
          if (const llvm::BasicBlock *LoadBB = LI->getParent()) {
            for (const llvm::Instruction &Inst : *LoadBB) {
              if (&Inst == LI)
                break;
              const auto *St = llvm::dyn_cast<llvm::StoreInst>(&Inst);
              if (St && asAllocaPointer(St->getPointerOperand()) == Home)
                Best = St->getValueOperand();
            }
          }
          if (Best && Best != V) {
            V = Best;
            continue;
          }
          if (auto It = AllocaHomeValues.find(Home);
              It != AllocaHomeValues.end() && It->second && It->second != V) {
            V = It->second;
            continue;
          }
          if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
              Prev && Prev != V) {
            V = Prev;
            continue;
          }
        }
      }
      return nullptr;
    }
    return nullptr;
  };
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
  const llvm::BasicBlock *Cur = BB;
  auto uniqueNormalPred =
      [](const llvm::BasicBlock *Block) -> const llvm::BasicBlock * {
    const llvm::BasicBlock *Found = nullptr;
    for (const llvm::BasicBlock *P : llvm::predecessors(Block)) {
      if (P->isEHPad())
        continue;
      if (const auto *II =
              llvm::dyn_cast<llvm::InvokeInst>(P->getTerminator())) {
        if (II->getUnwindDest() == Block)
          continue;
      }
      if (Found)
        return nullptr;
      Found = P;
    }
    return Found;
  };
  for (unsigned I = 0;
       I < ::neverd::limits::backend::
               kLLVMCStmtWriterLLVMCWriterLeftoverPackedCallResultILimit &&
       Cur && Seen.insert(Cur).second;
       ++I) {
    const llvm::BasicBlock *Pred = uniqueNormalPred(Cur);
    if (!Pred)
      break;
    const llvm::Instruction *Term = Pred->getTerminator();
    const llvm::Value *Cond = nullptr;
    const llvm::BasicBlock *Succ0 = nullptr;
    const llvm::BasicBlock *Succ1 = nullptr;
    if (const auto *CBI = llvm::dyn_cast<llvm::CondBrInst>(Term)) {
      Cond = CBI->getCondition();
      Succ0 = CBI->getSuccessor(0);
      Succ1 = CBI->getSuccessor(1);
    } else if (Term && Term->getNumSuccessors() == 2 &&
               llvm::StringRef(Term->getOpcodeName()) == "br") {
      Cond = Term->getOperand(0);
      Succ0 = Term->getSuccessor(0);
      Succ1 = Term->getSuccessor(1);
    }
    if (Cond && Succ0 && Succ1) {
      std::set<const llvm::Value *> Peel;
      while (Cond && Peel.insert(Cond).second) {
        if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Cond)) {
          Cond = Fr->getOperand(0);
          continue;
        }
        if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Cond)) {
          if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(
                  Cast) &&
              Cast->getType()->isIntegerTy(1)) {
            Cond = Cast->getOperand(0);
            continue;
          }
        }
        break;
      }
      const llvm::Value *Tested = nullptr;
      if (const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Cond)) {
        if (Cmp->isEquality()) {
          const llvm::Value *LHS = Cmp->getOperand(0);
          const llvm::Value *RHS = Cmp->getOperand(1);
          if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(RHS);
              CI && CI->isZero())
            Tested = LHS;
          else if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(LHS);
                   CI && CI->isZero())
            Tested = RHS;
        }
      }
      if (Tested) {
        const llvm::CallBase *CB = IntegerCall(Tested);
        if (!CB) {
          for (const llvm::Instruction &Inst : *Pred) {
            const auto *Cand = llvm::dyn_cast<llvm::CallBase>(&Inst);
            if (!Cand)
              continue;
            llvm::Type *Ty = Cand->getType();
            if (Ty && Ty->isIntegerTy() && !Ty->isIntegerTy(1))
              CB = Cand;
          }
        }
        if (CB) {
          auto leadsToBB = [&](const llvm::BasicBlock *From) {
            llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Lead;
            while (From && Lead.insert(From).second) {
              if (From == BB)
                return true;
              const llvm::Instruction *LeadTerm = From->getTerminator();
              if (!LeadTerm)
                return false;
              if (const auto *II = llvm::dyn_cast<llvm::InvokeInst>(LeadTerm)) {
                From = II->getNormalDest();
                continue;
              }
              if (LeadTerm->getNumSuccessors() != 1)
                return false;
              From = LeadTerm->getSuccessor(0);
            }
            return false;
          };
          if (leadsToBB(Succ0) || leadsToBB(Succ1))
            return CB;
        }
      }
    }
    Cur = Pred;
  }
  return nullptr;
}

bool LLVMCWriter::peelsToUnknown(const llvm::Value *V) const {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (isUnknownPlaceholder(V))
      return true;
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      V = Cast->getOperand(0);
      continue;
    }
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(V)) {
      V = Fr->getOperand(0);
      continue;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        if (auto It = AllocaHomeValues.find(Home);
            It != AllocaHomeValues.end() && It->second && It->second != V) {
          V = It->second;
          continue;
        }
        if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
            Prev && Prev != V) {
          V = Prev;
          continue;
        }
      }
    }
    return false;
  }
  return false;
}

bool LLVMCWriter::priorUnknownStoreTo(const llvm::Instruction *SI,
                                      uint64_t Off) const {
  if (!SI)
    return false;
  unsigned Looked = 0;
  for (const llvm::Instruction *Prev = SI->getPrevNode();
       Prev &&
       Looked < ::neverd::limits::backend::
                    kLLVMCStmtWriterLLVMCWriterPriorUnknownStoreToLookedLimit;
       Prev = Prev->getPrevNode()) {
    const auto *St = llvm::dyn_cast<llvm::StoreInst>(Prev);
    if (!St) {
      if (llvm::isa<llvm::AllocaInst, llvm::GetElementPtrInst, llvm::CastInst,
                    llvm::FreezeInst, llvm::PHINode, llvm::LoadInst,
                    llvm::CallBase>(Prev))
        continue;
      ++Looked;
      continue;
    }
    ++Looked;
    if (peelsToUnknown(St->getValueOperand())) {
      if (auto Src = syntheticFrameOwnerOff(St->getPointerOperand());
          Src && *Src == Off)
        return true;
    }
    if (llvmAccessSize(St->getValueOperand()->getType()) >= 16) {
      if (auto Src = syntheticFrameOwnerOff(St->getValueOperand());
          Src && *Src == Off)
        continue;
    }
  }
  return false;
}

const llvm::CallBase *
LLVMCWriter::leftoverPackedSiblingFill(const llvm::StoreInst &SI) const {
  // Ordinary stores cannot fill an argument-list sibling. Check their
  // destination before walking the predecessor chain for a matching call.
  if (FrameSlots.empty())
    return nullptr;
  auto DestOff = syntheticFrameOwnerOff(SI.getPointerOperand());
  if (!DestOff || !isLeftoverArgListSibling(*DestOff))
    return nullptr;
  const llvm::CallBase *Call = leftoverPackedCallResult(SI.getParent());
  if (!Call)
    return nullptr;
  const llvm::Value *Stored = SI.getValueOperand();
  const uint16_t Size = llvmAccessSize(Stored->getType());
  if (isUnknownPlaceholder(Stored) || peelsToUnknown(Stored))
    return Call;
  if (Size < 16)
    return nullptr;
  auto SrcOff = syntheticFrameOwnerOff(Stored);
  if (!SrcOff || *SrcOff == *DestOff)
    return nullptr;
  if (!priorUnknownStoreTo(&SI, *SrcOff))
    return nullptr;
  return Call;
}

bool LLVMCWriter::storeIsLeftoverHomeUndef(const llvm::StoreInst &SI) const {
  if (FrameSlots.empty() || !peelsToUnknown(SI.getValueOperand()))
    return false;
  auto Home = syntheticFrameOwnerOff(SI.getPointerOperand());
  if (!Home || !leftoverPackedCallResult(SI.getParent()))
    return false;
  unsigned Looked = 0;
  for (const llvm::Instruction *Next = SI.getNextNode();
       Next &&
       Looked <
           ::neverd::limits::backend::
               kLLVMCStmtWriterLLVMCWriterStoreIsLeftoverHomeUndefLookedLimit;
       Next = Next->getNextNode()) {
    const auto *St = llvm::dyn_cast<llvm::StoreInst>(Next);
    if (!St) {
      if (llvm::isa<llvm::AllocaInst, llvm::GetElementPtrInst, llvm::CastInst,
                    llvm::FreezeInst, llvm::PHINode, llvm::LoadInst,
                    llvm::CallBase>(Next))
        continue;
      ++Looked;
      continue;
    }
    ++Looked;
    if (leftoverPackedSiblingFill(*St))
      return true;
  }
  return false;
}

const llvm::CallBase *
LLVMCWriter::integerCallValue(const llvm::Value *V) const {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(Cast)) {
        V = Cast->getOperand(0);
        continue;
      }
    }
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(V)) {
      V = Fr->getOperand(0);
      continue;
    }
    if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(V)) {
      llvm::Type *Ty = CB->getType();
      if (Ty && Ty->isIntegerTy() && !Ty->isIntegerTy(1))
        return CB;
      return nullptr;
    }
    if (auto Fwd = Analysis.ForwardedLoads.find(V);
        Fwd != Analysis.ForwardedLoads.end() && Fwd->second &&
        Fwd->second != V) {
      V = Fwd->second;
      continue;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        const llvm::Value *Best = nullptr;
        if (const llvm::BasicBlock *LoadBB = LI->getParent()) {
          for (const llvm::Instruction &Inst : *LoadBB) {
            if (&Inst == LI)
              break;
            const auto *St = llvm::dyn_cast<llvm::StoreInst>(&Inst);
            if (St && asAllocaPointer(St->getPointerOperand()) == Home)
              Best = St->getValueOperand();
          }
        }
        if (Best && Best != V) {
          V = Best;
          continue;
        }
        if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
            Prev && Prev != V) {
          V = Prev;
          continue;
        }
        if (auto It = AllocaHomeValues.find(Home);
            It != AllocaHomeValues.end() && It->second && It->second != V) {
          V = It->second;
          continue;
        }
      }
    }
    return nullptr;
  }
  return nullptr;
}

void LLVMCWriter::collectLeftoverNarrowCallStores(llvm::Function &Fn) {
  OmittedLeftoverNarrow.clear();
  LeftoverSiblingFill.clear();
  if (!SyntheticFrame)
    return;
  const auto SavedLast = AllocaLastValues;
  AllocaLastValues.clear();
  for (llvm::BasicBlock &BB : Fn) {
    for (llvm::Instruction &Inst : BB) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI)
        continue;
      if (const llvm::AllocaInst *Slot =
              asAllocaPointer(SI->getPointerOperand())) {
        AllocaLastValues[Slot] = SI->getValueOperand();
        continue;
      }
      const uint16_t Narrow = llvmAccessSize(SI->getValueOperand()->getType());
      if (!Narrow || Narrow >= 16)
        continue;
      const llvm::CallBase *Call = integerCallValue(SI->getValueOperand());
      if (!Call || leftoverPackedCallResult(SI->getParent()) != Call)
        continue;
      auto DestOff = syntheticFrameOwnerOff(SI->getPointerOperand());
      if (!DestOff)
        continue;
      auto Snap = AllocaLastValues;
      unsigned Looked = 0;
      const llvm::StoreInst *Sibling = nullptr;
      const llvm::StoreInst *ArgListCopy = nullptr;
      const uint16_t FillSize = llvmAccessSize(Call->getType());
      for (
          llvm::Instruction *Next = Inst.getNextNode();
          Next &&
          Looked <
              ::neverd::limits::backend::
                  kLLVMCStmtWriterLLVMCWriterCollectLeftoverNarrowCallStoresLookedLimit;
          Next = Next->getNextNode()) {
        const auto *St = llvm::dyn_cast<llvm::StoreInst>(Next);
        if (!St)
          continue;
        if (const llvm::AllocaInst *Slot =
                asAllocaPointer(St->getPointerOperand())) {
          AllocaLastValues[Slot] = St->getValueOperand();
          continue;
        }
        ++Looked;
        auto EarlyOff = syntheticFrameOwnerOff(St->getPointerOperand());
        if (EarlyOff && *EarlyOff == *DestOff &&
            llvmAccessSize(St->getValueOperand()->getType()) < 16)
          break;
        if (llvmAccessSize(St->getValueOperand()->getType()) < 16)
          continue;
        auto SrcOff = syntheticFrameOwnerOff(St->getValueOperand());
        auto WideOff = syntheticFrameOwnerOff(St->getPointerOperand());
        if (!SrcOff || !WideOff || *SrcOff != *DestOff || *WideOff == *DestOff)
          continue;
        auto Member =
            frameSlotAccess(St->getPointerOperand(), FillSize ? FillSize : 4,
                            /*AddressOf=*/false,
                            /*Synthesize=*/false,
                            /*Overlay=*/true, Call->getType());
        if (!Member || !(llvm::StringRef(Member->Text).ends_with(".types_") ||
                         llvm::StringRef(Member->Text).ends_with("->types_")))
          continue;
        if (!ArgListCopy)
          ArgListCopy = St;
        // An adjacent leftover sibling wins over a farther ArgList copy.
        if (isLeftoverArgListSibling(*WideOff)) {
          Sibling = St;
          break;
        }
      }
      AllocaLastValues = std::move(Snap);
      const llvm::StoreInst *Wide = Sibling ? Sibling : ArgListCopy;
      if (!Wide)
        continue;
      OmittedLeftoverNarrow.insert(SI);
      LeftoverSiblingFill[Wide] = Call;
    }
  }
  AllocaLastValues = SavedLast;
}

const llvm::BasicBlock *
LLVMCWriter::impliedPointerSuccessor(const llvm::CondBrInst *Br) const {
  if (!Br)
    return nullptr;
  struct Key {
    const llvm::Value *Base = nullptr;
    uint64_t Off = 0;
    uint64_t Bits = 0;
    bool operator==(const Key &O) const {
      return Base == O.Base && Off == O.Off && Bits == O.Bits;
    }
  };
  auto KeyOfPtr = [&](const llvm::Value *Ptr) -> std::optional<Key> {
    if (!Ptr)
      return std::nullopt;
    if (const auto Peeled = peelPointerOffset(Ptr))
      return Key{Peeled->first, Peeled->second};
    if (const llvm::AllocaInst *Slot = asAllocaPointer(Ptr))
      return Key{Slot, 0};
    return std::nullopt;
  };
  struct Fact {
    Key K;
    bool TrueMeansNonZero = false;
    const llvm::LoadInst *Observation = nullptr;
  };
  auto LastStored = [&](const llvm::LoadInst *Load) -> const llvm::Value * {
    const llvm::AllocaInst *Slot = nullptr;
    if (Load)
      Slot = llvm::dyn_cast<llvm::AllocaInst>(
          Load->getPointerOperand()->stripPointerCasts());
    if (!Load || !Load->isSimple() || !Slot || allocaAddressTaken(Slot))
      return nullptr;
    const llvm::Value *Last = nullptr;
    for (const llvm::Instruction &Inst : *Load->getParent()) {
      if (&Inst == Load)
        break;
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI)
        continue;
      if (llvm::dyn_cast<llvm::AllocaInst>(
              SI->getPointerOperand()->stripPointerCasts()) == Slot)
        Last = SI->isSimple() ? SI->getValueOperand() : nullptr;
    }
    return Last;
  };
  auto Canonical =
      [&](const llvm::LoadInst *Load,
          const llvm::LoadInst *&Observation) -> std::optional<Key> {
    Observation = Load;
    if (!Load || !Load->isSimple())
      return std::nullopt;
    std::optional<Key> Own = KeyOfPtr(Load->getPointerOperand());
    if (!Own)
      return std::nullopt;
    Own->Bits = Load->getType()->getScalarSizeInBits();
    const llvm::Value *Stored = LastStored(Load);
    while (const auto *Cast = llvm::dyn_cast_or_null<llvm::CastInst>(Stored)) {
      if (!llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Cast))
        break;
      Stored = Cast->getOperand(0);
    }
    if (const auto *Src = llvm::dyn_cast_or_null<llvm::LoadInst>(Stored)) {
      if (Src->isSimple())
        if (std::optional<Key> Inner = KeyOfPtr(Src->getPointerOperand())) {
          Inner->Bits = Src->getType()->getScalarSizeInBits();
          if (!(*Inner == *Own)) {
            Observation = Src;
            return Inner;
          }
        }
    }
    return Own;
  };
  auto ZeroTest = [&](const llvm::CmpInst *Cmp) -> std::optional<Fact> {
    if (!Cmp || (Cmp->getPredicate() != llvm::CmpInst::ICMP_EQ &&
                 Cmp->getPredicate() != llvm::CmpInst::ICMP_NE))
      return std::nullopt;
    const llvm::Value *Val = nullptr;
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(1));
        CI && CI->isZero())
      Val = Cmp->getOperand(0);
    else if (const auto *CI =
                 llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(0));
             CI && CI->isZero())
      Val = Cmp->getOperand(1);
    if (!Val)
      return std::nullopt;
    while (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Val)) {
      if (!llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Cast))
        break;
      Val = Cast->getOperand(0);
    }
    const auto *InnerCmp = llvm::dyn_cast<llvm::ICmpInst>(Val);
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Val);
    if (!InnerCmp && Load)
      if (const llvm::Value *Stored = LastStored(Load)) {
        const llvm::Value *Peeled = Stored;
        while (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Peeled)) {
          if (!llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Cast))
            break;
          Peeled = Cast->getOperand(0);
        }
        if (const auto *AsCmp = llvm::dyn_cast<llvm::ICmpInst>(Peeled))
          InnerCmp = AsCmp;
      }
    if (InnerCmp && (InnerCmp->getPredicate() == llvm::CmpInst::ICMP_EQ ||
                     InnerCmp->getPredicate() == llvm::CmpInst::ICMP_NE)) {
      const llvm::Value *PtrVal = nullptr;
      if (const auto *CI =
              llvm::dyn_cast<llvm::ConstantInt>(InnerCmp->getOperand(1));
          CI && CI->isZero())
        PtrVal = InnerCmp->getOperand(0);
      else if (const auto *CI =
                   llvm::dyn_cast<llvm::ConstantInt>(InnerCmp->getOperand(0));
               CI && CI->isZero())
        PtrVal = InnerCmp->getOperand(1);
      while (const auto *Cast =
                 llvm::dyn_cast_or_null<llvm::CastInst>(PtrVal)) {
        if (!llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Cast))
          break;
        PtrVal = Cast->getOperand(0);
      }
      if (const auto *PtrLoad =
              llvm::dyn_cast_or_null<llvm::LoadInst>(PtrVal)) {
        const llvm::LoadInst *Observation = nullptr;
        if (const std::optional<Key> K = Canonical(PtrLoad, Observation)) {
          const bool InnerNonZero =
              InnerCmp->getPredicate() == llvm::CmpInst::ICMP_NE;
          const bool OuterNonZero =
              Cmp->getPredicate() == llvm::CmpInst::ICMP_NE;
          return Fact{*K, InnerNonZero == OuterNonZero, Observation};
        }
      }
    }
    if (!Load || !Load->isSimple())
      return std::nullopt;
    const llvm::LoadInst *Observation = nullptr;
    if (const std::optional<Key> K = Canonical(Load, Observation))
      return Fact{*K, Cmp->getPredicate() == llvm::CmpInst::ICMP_NE,
                  Observation};
    return std::nullopt;
  };
  const auto *Here = llvm::dyn_cast<llvm::ICmpInst>(Br->getCondition());
  const std::optional<Fact> HereFact = ZeroTest(Here);
  if (!Here || !HereFact)
    return nullptr;
  const Key &HereKey = HereFact->K;
  const auto *PrivateSlot = llvm::dyn_cast<llvm::AllocaInst>(HereKey.Base);
  const bool Private = PrivateSlot && !allocaAddressTaken(PrivateSlot);
  auto Writes = [&](const llvm::BasicBlock *BB, const llvm::Instruction *Stop,
                    const llvm::Instruction *After = nullptr) {
    bool Active = !After;
    for (const llvm::Instruction &Inst : *BB) {
      if (&Inst == After) {
        Active = true;
        continue;
      }
      if (!Active)
        continue;
      if (Stop && &Inst == Stop)
        break;
      if (!Inst.mayWriteToMemory())
        continue;
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
        const std::optional<Key> Stored = KeyOfPtr(SI->getPointerOperand());
        if (Stored && Stored->Base == HereKey.Base &&
            Stored->Off == HereKey.Off)
          return true;
        // An unescaped register home cannot alias an object field or another
        // home. Any other store or writing call can invalidate a field fact.
        const auto *Slot = asAllocaPointer(SI->getPointerOperand());
        if (Slot && !allocaAddressTaken(Slot))
          continue;
      }
      if (!Private)
        return true;
    }
    return false;
  };
  if (Writes(Br->getParent(), Br))
    return nullptr;
  const bool HereNonZero = HereFact->TrueMeansNonZero;
  const llvm::BasicBlock *Cur = Br->getParent();
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
  Seen.insert(Cur);
  for (int Step = 0;
       Step < ::neverd::limits::backend::
                  kLLVMCStmtWriterLLVMCWriterImpliedPointerSuccessorStepLimit;
       ++Step) {
    const llvm::BasicBlock *Pred = Cur->getSinglePredecessor();
    if (!Pred || !Seen.insert(Pred).second)
      return nullptr;
    if (const auto *PBr =
            llvm::dyn_cast<llvm::CondBrInst>(Pred->getTerminator())) {
      if (const auto *Dom =
              llvm::dyn_cast<llvm::ICmpInst>(PBr->getCondition())) {
        const std::optional<Fact> DomFact = ZeroTest(Dom);
        const bool TrueEdge = PBr->getSuccessor(0) == Cur;
        const bool FalseEdge = PBr->getSuccessor(1) == Cur;
        if (DomFact && DomFact->K == HereKey && (TrueEdge || FalseEdge)) {
          // A condition tests its captured load. A later write in that same
          // block invalidates the memory fact before control leaves it.
          if (!DomFact->Observation ||
              DomFact->Observation->getParent() != Pred ||
              Writes(Pred, PBr, DomFact->Observation))
            return nullptr;
          const bool DomNonZero =
              TrueEdge ? DomFact->TrueMeansNonZero : !DomFact->TrueMeansNonZero;
          const bool TakenTrue = DomNonZero == HereNonZero;
          const llvm::BasicBlock *Taken =
              TakenTrue ? Br->getSuccessor(0) : Br->getSuccessor(1);
          if (Taken && Taken != Br->getParent())
            return Taken;
          return nullptr;
        }
      }
    }
    if (Writes(Pred, nullptr))
      return nullptr;
    Cur = Pred;
  }
  return nullptr;
}

bool LLVMCWriter::deadNullAssignBlocks(
    const llvm::CondBrInst *Br, const llvm::BasicBlock *Taken,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Blocks) {
  Blocks.clear();
  if (!Br || !Taken)
    return false;
  const llvm::BasicBlock *Other =
      Taken == Br->getSuccessor(0) ? Br->getSuccessor(1) : Br->getSuccessor(0);
  if (!Other || Other == Taken || Other == Br->getParent())
    return false;
  if (Other->getSinglePredecessor() != Br->getParent())
    return false;
  llvm::SmallPtrSet<const llvm::AllocaInst *, 4> Slots;
  const llvm::BasicBlock *Pred = Br->getParent();
  const llvm::BasicBlock *Cur = Other;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
  while (Cur && Seen.insert(Cur).second) {
    if (Cur != Other && Cur->getSinglePredecessor() != Pred)
      break;
    for (const llvm::Instruction &Inst : *Cur) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      if (!instructionIsPrinted(Inst))
        continue;
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      const llvm::AllocaInst *Slot =
          SI ? asAllocaPointer(SI->getPointerOperand()) : nullptr;
      auto Imm = Slot ? foldImmediate(SI->getValueOperand()) : std::nullopt;
      if (!Slot || !Imm || *Imm != "0")
        return false;
      Slots.insert(Slot);
    }
    Blocks.push_back(Cur);
    const auto *Go = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
    if (!Go)
      break;
    const llvm::BasicBlock *Next = Go->getSuccessor(0);
    if (!Next || Next == Cur || Next->getSinglePredecessor() != Cur)
      break;
    Pred = Cur;
    Cur = Next;
  }
  if (Slots.empty())
    return false;
  llvm::SmallPtrSet<const llvm::AllocaInst *, 4> Defined;
  Pred = Br->getParent();
  Cur = Taken;
  Seen.clear();
  if (!Cur || Cur->getSinglePredecessor() != Pred)
    return false;
  while (Cur && Seen.insert(Cur).second) {
    if (Cur != Taken && Cur->getSinglePredecessor() != Pred)
      break;
    for (const llvm::Instruction &Inst : *Cur) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI)
        continue;
      const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
      if (Slot && Slots.count(Slot))
        Defined.insert(Slot);
    }
    if (Defined.size() == Slots.size())
      return true;
    const auto *Go = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
    if (!Go)
      break;
    const llvm::BasicBlock *Next = Go->getSuccessor(0);
    if (!Next || Next == Cur || Next->getSinglePredecessor() != Cur)
      break;
    Pred = Cur;
    Cur = Next;
  }
  return false;
}

void LLVMCWriter::writeInstruction(llvm::Instruction &Inst, int Indent,
                                   const llvm::ExtractValueInst *SuccessOnly) {
  // A block laid out inside another's region prints no label of its own; one
  // whose address is taken keeps the place its code starts at.
  noteLabelPlace(Inst.getParent());
  if (LastObservedStore && !llvm::isa<llvm::CallBase>(Inst)) {
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
    if ((!Load || !isImportCalleeOnlyLoad(Load)) &&
        !llvm::isa<llvm::IntToPtrInst, llvm::PtrToIntInst>(Inst))
      LastObservedStore = nullptr;
  }
  llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                          &Inst);
  auto Event =
      SourceRecorder ? SourceRecorder->instruction(Inst) : std::nullopt;
  if (Event)
    OS << SourceRecorder->begin(*Event);
  const auto *Load =
      Opts.EmitComments ? llvm::dyn_cast<llvm::LoadInst>(&Inst) : nullptr;
  const auto Begin = Load ? OS.stream().tell() : 0;
  writeInstructionImpl(Inst, Indent, SuccessOnly);
  if (llvm::isa<llvm::CallBase>(Inst))
    LastObservedStore = nullptr;
  // Annotate only a read that emitted code. Forwarded or inlined reads must
  // not leave an orphan comment where their old instruction used to be.
  if (Load && OS.stream().tell() != Begin)
    if (const auto Comment = imagePointerComment(Load->getPointerOperand());
        !Comment.empty()) {
      emitIndent(Indent);
      OS << "/* " << Comment << " */\n";
    }
  if (Event)
    OS << SourceRecorder->end(*Event);
}

std::pair<std::string, std::string>
LLVMCWriter::deferredIncomingText(const llvm::Instruction &Join,
                                  const llvm::Value *Incoming) {
  const auto A = deferredIncomingAssignment(Join, Incoming);
  if (A.Availability == c_availability::FlagWrite::Unknown)
    return {"0", "0"};
  if (A.Availability == c_availability::FlagWrite::Copy) {
    const auto &Available = DeferredUnknownFlags.at(Incoming);
    llvm::SaveAndRestore<bool> Transport(ReadingDeferredPayload, true);
    return {Available + " ? (" + integerPointerOperandStr(Incoming) + ") : 0",
            Available};
  }
  return {integerPointerOperandStr(Incoming), "1"};
}

bool LLVMCWriter::writeDeferredUnknownCopy(llvm::Instruction &Inst,
                                           int Indent) {
  const auto Assignment = deferredInstructionAssignment(Inst);
  if (!Assignment)
    return false;
  const auto Flag = DeferredUnknownFlags.find(&Inst);
  if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Inst)) {
    // A select transports the chosen arm just like a PHI on that edge.
    // Evaluate the condition once and carry its chosen availability forward.
    auto WriteArm = [&](const llvm::Value *Arm) {
      const auto [Payload, Available] = deferredIncomingText(Inst, Arm);
      emitIndent(Indent + 1);
      OS << getName(&Inst) << " = " << Payload << ";\n";
      emitIndent(Indent + 1);
      OS << Flag->second << " = " << Available << ";\n";
    };
    emitIndent(Indent);
    OS << "if (" << valueStr(Select->getCondition()) << ") {\n";
    WriteArm(Select->getTrueValue());
    emitIndent(Indent);
    OS << "} else {\n";
    WriteArm(Select->getFalseValue());
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  if (Assignment->Availability == c_availability::FlagWrite::Unknown) {
    emitIndent(Indent);
    OS << Flag->second << " = 0;\n";
    return true;
  }
  const auto Source = DeferredUnknownFlags.find(deferredScalarSource(Inst));
  std::string Payload;
  {
    llvm::SaveAndRestore<bool> Transport(ReadingDeferredPayload, true);
    InlineCache.clear();
    Payload = renderInline(Inst);
    InlineCache.clear();
  }
  emitIndent(Indent);
  OS << getName(&Inst) << " = " << Source->second << " ? (" << Payload
     << ") : 0;\n";
  emitIndent(Indent);
  OS << Flag->second << " = " << Source->second << ";\n";
  return true;
}

/// Whether C moves a value of \p Type in one access of that size.
static bool isScalarOfC(const llvm::Type &Type) {
  return Type.isIntegerTy(8) || Type.isIntegerTy(16) || Type.isIntegerTy(32) ||
         Type.isIntegerTy(64) || Type.isFloatTy() || Type.isDoubleTy() ||
         Type.isPointerTy();
}

bool LLVMCWriter::isThroughPointer(const llvm::Value *Address) const {
  if (Analysis.FramePointerLocations.count(Address) ||
      Analysis.CarriedFrameAddresses.count(Address))
    return false;
  // An offset or an index leaves the access in the object it starts from.
  llvm::SmallVector<const llvm::Value *, 4> Work{Address};
  llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
  while (!Work.empty() &&
         Seen.size() <
             ::neverd::limits::backend::
                 kLLVMCExprWriterLLVMCWriterPeelPointerOffsetSeenSizeLimit) {
    const llvm::Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    if (llvm::isa<llvm::GlobalValue, llvm::AllocaInst>(V))
      return false;
    const auto *Op = llvm::dyn_cast<llvm::Operator>(V);
    if (!Op)
      continue;
    const unsigned Code = Op->getOpcode();
    if (Code == llvm::Instruction::Add || Code == llvm::Instruction::Or)
      Work.push_back(Op->getOperand(1));
    if (Code == llvm::Instruction::Add || Code == llvm::Instruction::Or ||
        Code == llvm::Instruction::Sub ||
        Code == llvm::Instruction::GetElementPtr ||
        Code == llvm::Instruction::Freeze || llvm::Instruction::isCast(Code))
      Work.push_back(Op->getOperand(0));
  }
  return true;
}

bool LLVMCWriter::isDiscardedRead(const llvm::LoadInst &Load) const {
  return Load.isVolatile() && !Load.isAtomic() && Load.use_empty() &&
         Load.getPointerAddressSpace() == 0 &&
         (isScalarOfC(*Load.getType()) || Load.getType()->isIntegerTy(128)) &&
         isThroughPointer(Load.getPointerOperand());
}

void LLVMCWriter::writeInstructionImpl(
    llvm::Instruction &Inst, int Indent,
    const llvm::ExtractValueInst *SuccessOnly) {
  if (llvm_source_unknown::isValue(&Inst))
    return;
  if (writeDeferredUnknownCopy(Inst, Indent))
    return;
  if (llvm::isa<llvm::DbgInfoIntrinsic>(&Inst))
    return;
  if (RawMemoryUpdateInputs.count(&Inst))
    return;
  // A named import call already represents the machine's read of its slot.
  // Decide before image-byte, volatile and scalar load rendering diverge.
  if (isImportCalleeOnlyCast(Inst))
    return;
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
      Load && isImportCalleeOnlyLoad(Load))
    return;
  if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst))
    if (writeRawMemoryUpdate(*Store, Indent))
      return;
  // Aggregate SSA values and storage arrays have distinct C declarations but
  // identical byte layouts. A byte copy also preserves unaligned accesses.
  auto AggregateAddress = [&](const llvm::Value *Ptr) { return valueStr(Ptr); };
  if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
      Load && Load->getType()->isAggregateType()) {
    if (!Load->isSimple() || Load->getPointerAddressSpace() != 0)
      throw std::runtime_error(
          "C projection has an unsupported aggregate load");
    emitIndent(Indent);
    OS << "__builtin_memcpy(&" << getName(Load) << ", "
       << AggregateAddress(Load->getPointerOperand()) << ", "
       << CurMod->getDataLayout().getTypeStoreSize(Load->getType()) << ");\n";
    return;
  }
  if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      Store && Store->getValueOperand()->getType()->isAggregateType()) {
    if (!Store->isSimple() || Store->getPointerAddressSpace() != 0)
      throw std::runtime_error(
          "C projection has an unsupported aggregate store");
    auto *Value = Store->getValueOperand();
    const auto Temp = freshVar();
    emitIndent(Indent);
    OS << "{ " << typeToCLLVM(Value->getType()) << " " << Temp << " = "
       << valueStr(Value) << ";\n";
    emitIndent(Indent + 1);
    OS << "__builtin_memcpy(" << AggregateAddress(Store->getPointerOperand())
       << ", &" << Temp << ", "
       << CurMod->getDataLayout().getTypeStoreSize(Value->getType())
       << "); }\n";
    return;
  }
  if (auto *Freeze = llvm::dyn_cast<llvm::FreezeInst>(&Inst)) {
    if (Freeze->use_empty() || isCallClobberValue(Freeze))
      return;
    const auto Name = getName(Freeze);
    auto *Value = Freeze->getOperand(0);
    auto *Ty = Value->getType();
    if (Ty->isIntegerTy() || Ty->isPointerTy() || Ty->isFloatingPointTy() ||
        llvm::isa<llvm::AtomicCmpXchgInst>(Value)) {
      // Explicit undef/poison permits an arbitrary stable choice. Copying a
      // possibly-poison expression into C could instead introduce undefined
      // behavior before freeze has a chance to define its result.
      bool ChooseZero = llvm::isa<llvm::UndefValue, llvm::PoisonValue>(Value);
      if (ChooseZero ||
          llvm::isGuaranteedNotToBeUndefOrPoison(Value, nullptr, Freeze,
                                                 &Dominators) ||
          freezeHasDefinedCProjection(Value, CurMod->getDataLayout(), Freeze,
                                      Dominators, Opts, VectorGathers)) {
        emitIndent(Indent);
        OS << Name << " = " << (ChooseZero ? "0" : valueStr(Value)) << ";\n";
        return;
      }
    }
    if (GuardAnalysisOnlyFunctions)
      throw std::runtime_error("C freeze operand is not proved defined: " +
                               Name);
  }

  // Keep a single volatile read without assuming alignment or giving
  // the backing byte array an unrelated scalar effective type.
  auto EmitObservedRead = [&](const llvm::LoadInst &Load,
                              llvm::StringRef Address) {
    emitIndent(Indent);
    // A read nothing uses has no variable to take its value (collectDecls).
    if (isDiscardedRead(Load))
      OS << "(void)";
    else
      OS << getName(&Load) << " = ";
    OS << c_memory::packedObject(typeToCLLVM(Load.getType()), "const volatile",
                                 ("(" + Address + ")").str())
       << ";\n";
  };

  // A synthesized image byte array can be accessed at several overlapping
  // widths.  Copy through its original base+offset so a scalar access never
  // creates a separate C object or assumes alignment at an interior offset.
  if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
      Load && !Load->isAtomic() && Load->getPointerAddressSpace() == 0) {
    const unsigned Size = imageIntegerAccessSize(Load->getType());
    if (Size)
      if (auto Pointer =
              imageByteArrayPointer(Load->getPointerOperand(), Size)) {
        // A volatile word remains one access even without a discarded-read
        // observation. The packed alias preserves an unaligned byte offset.
        if (Load->isVolatile() &&
            (Size <= 8 || Load->getMetadata(
                              llvm_value_provenance::ObservedLoadAttachment))) {
          EmitObservedRead(*Load, *Pointer);
          return;
        }
        const std::string Name = getName(Load);
        emitIndent(Indent);
        OS << Name << " = 0;\n";
        if (Load->isVolatile()) {
          const std::string Index = freshVar("image_byte");
          emitIndent(Indent);
          OS << "for (unsigned " << Index << " = 0; " << Index << " < " << Size
             << "; ++" << Index << ")\n";
          emitIndent(Indent + 1);
          OS << "((uint8_t*)&" << Name << ")[" << Index
             << "] = ((volatile uint8_t*)" << *Pointer << ")[" << Index
             << "];\n";
        } else {
          emitIndent(Indent);
          OS << "__builtin_memcpy(&" << Name << ", " << *Pointer << ", " << Size
             << ");\n";
        }
        return;
      }
  }
  if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      Store && !Store->isAtomic() && Store->getPointerAddressSpace() == 0) {
    const unsigned Size =
        imageIntegerAccessSize(Store->getValueOperand()->getType());
    if (Size)
      if (auto Pointer =
              imageByteArrayPointer(Store->getPointerOperand(), Size)) {
        const std::string Bits = freshVar("image_bits");
        emitIndent(Indent);
        OS << "{ " << typeToCLLVM(Store->getValueOperand()->getType()) << " "
           << Bits << " = "
           << integerPointerOperandStr(Store->getValueOperand()) << ";\n";
        if (Store->isVolatile() && Size <= 8) {
          // Splitting a word into volatile bytes changes the sequence of
          // externally visible stores. Keep the exact-width scalar lvalue.
          emitIndent(Indent + 1);
          OS << c_memory::packedObject(
                    typeToCLLVM(Store->getValueOperand()->getType()),
                    "volatile", *Pointer)
             << " = " << Bits << ";\n";
        } else if (Store->isVolatile()) {
          const std::string Index = freshVar("image_byte");
          emitIndent(Indent + 1);
          OS << "for (unsigned " << Index << " = 0; " << Index << " < " << Size
             << "; ++" << Index << ")\n";
          emitIndent(Indent + 2);
          OS << "((volatile uint8_t*)" << *Pointer << ")[" << Index
             << "] = ((const uint8_t*)&" << Bits << ")[" << Index << "];\n";
        } else {
          emitIndent(Indent + 1);
          OS << "__builtin_memcpy(" << *Pointer << ", &" << Bits << ", " << Size
             << ");\n";
        }
        emitIndent(Indent);
        OS << "}\n";
        return;
      }
  }
  // Both i80 and x86_fp80 access the exact ten-byte x87 memory image. LLVM
  // may fold an i80 load plus bitcast into an x86_fp80 load from the same
  // integer alloca. Reading that C integer by value would convert it
  // numerically. Copy the ten bytes for either LLVM view, without copying
  // the padding in a C integer or long-double carrier.
  const auto IsBinary80 = [](const llvm::Type *Type) {
    return Type->isIntegerTy(80) || Type->isX86_FP80Ty();
  };
  if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
      Load && IsBinary80(Load->getType()) &&
      Load->getPointerAddressSpace() == 0) {
    if (Load->isAtomic())
      llvm::report_fatal_error("unsupported atomic binary80 C projection");
    const llvm::Value *Address = Load->getPointerOperand();
    std::string Pointer = accessPointerStr(Address);
    if (std::string Image = imageDataCName(Address); !Image.empty())
      Pointer = "&" + Image;
    const std::string Name = getName(Load);
    emitIndent(Indent);
    OS << Name << " = 0;\n";
    if (Load->isVolatile()) {
      const std::string Index = freshVar("x87_byte");
      emitIndent(Indent);
      OS << "for (unsigned " << Index << " = 0; " << Index << " < 10; ++"
         << Index << ")\n";
      emitIndent(Indent + 1);
      OS << "((uint8_t*)&" << Name << ")[" << Index
         << "] = ((const volatile uint8_t*)(" << Pointer << "))[" << Index
         << "];\n";
    } else {
      emitIndent(Indent);
      OS << "__builtin_memcpy(&" << Name << ", (const void*)(" << Pointer
         << "), 10);\n";
    }
    return;
  }
  if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      Store && IsBinary80(Store->getValueOperand()->getType()) &&
      Store->getPointerAddressSpace() == 0) {
    if (Store->isAtomic())
      llvm::report_fatal_error("unsupported atomic binary80 C projection");
    const llvm::Value *Address = Store->getPointerOperand();
    std::string Pointer = accessPointerStr(Address);
    if (std::string Image = imageDataCName(Address); !Image.empty())
      Pointer = "&" + Image;
    const std::string Bits = freshVar("x87_bits");
    emitIndent(Indent);
    OS << "{ " << typeToCLLVM(Store->getValueOperand()->getType()) << " "
       << Bits << " = " << valueStr(Store->getValueOperand()) << ";\n";
    if (Store->isVolatile()) {
      const std::string Index = freshVar("x87_byte");
      emitIndent(Indent + 1);
      OS << "for (unsigned " << Index << " = 0; " << Index << " < 10; ++"
         << Index << ")\n";
      emitIndent(Indent + 2);
      OS << "((volatile uint8_t*)(" << Pointer << "))[" << Index
         << "] = ((const uint8_t*)&" << Bits << ")[" << Index << "];\n";
    } else {
      emitIndent(Indent + 1);
      OS << "__builtin_memcpy((void*)(" << Pointer << "), &" << Bits
         << ", 10);\n";
    }
    emitIndent(Indent);
    OS << "}\n";
    return;
  }
  auto NoteRegister = [&](const llvm::Value *Address, llvm::Type *Type,
                          std::string &Text) {
    if (!Opts.EmitComments || !Opts.Image || !Opts.Image->ARMGameBoyAdvance ||
        !Type->isIntegerTy())
      return;
    const auto *Cast = llvm::dyn_cast<llvm::ConstantExpr>(Address);
    if (!Cast || Cast->getOpcode() != llvm::Instruction::IntToPtr)
      return;
    const auto *At = llvm::dyn_cast<llvm::ConstantInt>(Cast->getOperand(0));
    if (!At || At->getValue().getActiveBits() > 64)
      return;
    const auto Bytes = CurMod->getDataLayout().getTypeStoreSize(Type);
    const auto Reg = Opts.Image->deviceRegisterName(At->getZExtValue(), Bytes);
    if (!Reg.empty())
      Text += " /* " + Reg.str() + " */";
  };
  // A scalar store through a pointer can be a fault-observable touch or the
  // write half of a machine bit update. Dropping volatile on the latter lets
  // the compiler narrow the write even if the load remained volatile.
  auto KeepVolatileStore = [&](const llvm::StoreInst &Store) {
    if (!Store.isVolatile())
      return false;
    const llvm::Type &Type = *Store.getValueOperand()->getType();
    if (Type.isIntegerTy(8))
      return true;
    // A dynamic index can lead through a global. An explicitly observed
    // write must survive even when the pointer heuristic rejects it.
    return isScalarOfC(Type) &&
           (Store.getMetadata(llvm_value_provenance::ObservedStoreAttachment) ||
            (KeepPointerStores && isThroughPointer(Store.getPointerOperand())));
  };
  if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      SI && SI->getPointerAddressSpace() == 0 &&
      (SI->isAtomic() || KeepVolatileStore(*SI))) {
    const llvm::Value *Address = SI->getPointerOperand();
    std::string AddressText;
    if (std::string Image = imageDataCName(Address); !Image.empty())
      AddressText = "&" + Image;
    else if (const auto *Slot = asAllocaPointer(Address))
      AddressText = "&" + getName(Slot);
    else
      AddressText = accessPointerStr(Address);
    if (!SI->isAtomic()) {
      // Keep the full scalar access, including through a pointer-valued slot.
      emitIndent(Indent);
      const llvm::Value *Stored = SI->getValueOperand();
      const std::string Type = typeToCLLVM(Stored->getType());
      if (Stored->getType()->isPointerTy())
        OS << "*(" << Type << " volatile*)(";
      else
        OS << "*(volatile " << Type << "*)(";
      NoteRegister(Address, Stored->getType(), AddressText);
      OS << AddressText << ") = " << integerPointerOperandStr(Stored) << ";\n";
      return;
    }
    const char *Ordering = "__ATOMIC_RELAXED";
    if (SI->getOrdering() == llvm::AtomicOrdering::Release)
      Ordering = "__ATOMIC_RELEASE";
    else if (SI->getOrdering() == llvm::AtomicOrdering::SequentiallyConsistent)
      Ordering = "__ATOMIC_SEQ_CST";
    const std::string Type = typeToCLLVM(SI->getValueOperand()->getType());
    const std::string Value = freshVar("atomic_store");
    emitIndent(Indent);
    OS << "{ " << Type << " " << Value << " = "
       << integerPointerOperandStr(SI->getValueOperand())
       << "; __atomic_store((" << Type << (SI->isVolatile() ? " volatile" : "")
       << "*)(" << AddressText << "), &" << Value << ", " << Ordering
       << "); }\n";
    return;
  }
  if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(SI->getPointerOperand())) {
      if (isJoinArmStore(SI)) {
        const llvm::Value *Stored = SI->getValueOperand();
        noteAllocaStore(Slot, Stored);
        if (storeFeedsPhiCallTail(SI))
          return;
        if (ForwardedFieldArgs.count(Slot)) {
          auto Imm = foldImmediate(Stored);
          if (!Imm || *Imm != "0")
            return;
        }
        emitIndent(Indent);
        OS << getName(Slot) << " = " << enumStoredText(Slot, Stored) << ";\n";
        return;
      }
    }
  }
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
      Load && !Load->isSimple() && Load->getPointerAddressSpace() == 0) {
    const std::string Type = typeToCLLVM(Load->getType());
    const llvm::Value *Address = Load->getPointerOperand();
    std::string AddressText;
    // An object the unit declares has the alignment of its type.
    bool Declared = true;
    if (std::string Image = imageDataCName(Address); !Image.empty())
      AddressText = "&" + Image;
    else if (const auto *Slot = asAllocaPointer(Address))
      AddressText = "&" + getName(Slot);
    else {
      AddressText = accessPointerStr(Address);
      Declared = false;
    }
    if (!OnlyFunction && !Load->isAtomic())
      if (const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(
              llvm::getUnderlyingObject(Address));
          Global && Global->hasInitializer() &&
          parseNdCodePtrSymbol(Global->getName())) {
        EmitObservedRead(*Load, AddressText);
        return;
      }
    const uint64_t Bytes =
        CurMod->getDataLayout().getTypeStoreSize(Load->getType());
    if (!Load->isAtomic() && !Declared && c_memory::assumesAlignment(Bytes) &&
        !holdsAlignment(*Address, Bytes, Load->getAlign())) {
      emitIndent(Indent);
      if (isDiscardedRead(*Load))
        OS << "(void)";
      else
        OS << getName(Load) << " = ";
      OS << c_memory::packedObject(Type, "const volatile",
                                   "(" + AddressText + ")")
         << ";\n";
      return;
    }
    if (!Load->isAtomic())
      NoteRegister(Address, Load->getType(), AddressText);
    const std::string Pointer = "(" + Type +
                                (Load->isVolatile() ? " volatile" : "") +
                                "*)(" + AddressText + ")";
    emitIndent(Indent);
    if (Load->isAtomic()) {
      const char *Ordering = "__ATOMIC_RELAXED";
      if (Load->getOrdering() == llvm::AtomicOrdering::Acquire)
        Ordering = "__ATOMIC_ACQUIRE";
      else if (Load->getOrdering() ==
               llvm::AtomicOrdering::SequentiallyConsistent)
        Ordering = "__ATOMIC_SEQ_CST";
      OS << "__atomic_load(" << Pointer << ", &" << getName(Load) << ", "
         << Ordering << ");\n";
    } else if (isDiscardedRead(*Load)) {
      OS << "(void)*(" << Pointer << ");\n";
    } else if (RegistrationReads.contains(Load)) {
      OS << getName(Load) << " = __neverd_seh_load32(" << Pointer << ");\n";
    } else {
      OS << getName(Load) << " = *(" << Pointer << ");\n";
    }
    return;
  }
  if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
      Load && isLLVMX86SegmentedAddressSpace(Load->getPointerAddressSpace())) {
    auto Segment = renderX86SegmentedLoad(
        Opts.TheArch, Opts.Format, *Load, freshVar("segment_value"),
        [this](const llvm::Value *Value) {
          return integerPointerOperandStr(Value);
        });
    if (Load->getType()->isPointerTy())
      Segment =
          "(" + typeToCLLVM(Load->getType()) + ")(uintptr_t)(" + Segment + ")";
    // Segmented loads receive a materialized ValueTexts name. That name is
    // their future use, not a replacement for the effect defining it.
    emitIndent(Indent);
    OS << getName(Load) << " = " << Segment << ";\n";
    HasCIntrinsics = true;
    return;
  }
  if (Analysis.Inlinable.count(&Inst))
    return;
  if (!Inst.getType()->isVoidTy()) {
    if (auto Imm = foldImmediate(&Inst)) {
      KnownImmediates[&Inst] = *Imm;
      if (!Inst.use_empty())
        return;
      // Leftover after composing `.rdata` scalars / image addresses into
      // calls. Unused junk arithmetic still prints.
      if (imageDataVA(&Inst))
        return;
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
        if (imageDataVA(LI->getPointerOperand()) || foldImmediate(LI))
          return;
      }
    }
  }
  if (Analysis.DeadFrameStores.count(&Inst))
    return;
  if (isUnusedCallClobber(Inst))
    return;
  if ((llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::PHINode>(&Inst) ||
       isUnknownCopyInst(Inst)) &&
      usersAreDeadCopies(&Inst))
    return;
  if (AfterCxxThrow && (llvm::isa<llvm::ReturnInst>(&Inst) ||
                        llvm::isa<llvm::UnreachableInst>(&Inst)))
    return;

  auto Name = Inst.getType()->isVoidTy() ? "" : getName(&Inst);

  if (Inst.isBinaryOp()) {
    if (auto Text =
            unknownBitwiseText(llvm::cast<llvm::BinaryOperator>(Inst))) {
      emitIndent(Indent);
      OS << Name << " = " << *Text << ";\n";
      return;
    }
    if (auto Identity =
            targetPointerMaskIdentity(llvm::cast<llvm::BinaryOperator>(Inst))) {
      emitIndent(Indent);
      OS << Name << " = " << *Identity << ";\n";
      return;
    }
    if (auto Cast = lowBitsMaskCast(llvm::cast<llvm::BinaryOperator>(Inst))) {
      emitIndent(Indent);
      OS << Name << " = " << *Cast << ";\n";
      return;
    }
    if (Inst.getOpcode() == llvm::Instruction::URem ||
        Inst.getOpcode() == llvm::Instruction::SRem) {
      if (std::string Rem = indexExprStr(&Inst); !Rem.empty()) {
        emitIndent(Indent);
        OS << Name << " = " << Rem << ";\n";
        return;
      }
    }
    const bool NeedsIntegerPointerOperand = Inst.getType()->isIntegerTy();
    auto LHS =
        logicalShiftLhs(Inst, NeedsIntegerPointerOperand
                                  ? argumentOperand(Inst, Inst.getOperand(0))
                                  : valueStr(Inst.getOperand(0)));
    auto RHS = NeedsIntegerPointerOperand
                   ? argumentOperand(Inst, Inst.getOperand(1))
                   : valueStr(Inst.getOperand(1));
    emitIndent(Indent);
    OS << Name << " = "
       << binopStr(Inst.getOpcode(), LHS, RHS, Inst.getType(),
                   Inst.getOperand(1))
       << ";\n";
    return;
  }

  if (auto *CI = llvm::dyn_cast<llvm::ICmpInst>(&Inst)) {
    emitIndent(Indent);
    OS << Name << " = " << icmpInlineText(*CI) << ";\n";
    return;
  }

  if (auto *FCI = llvm::dyn_cast<llvm::FCmpInst>(&Inst)) {
    emitIndent(Indent);
    OS << Name << " = " << fcmpInlineText(*FCI) << ";\n";
    return;
  }

  if (Inst.getOpcode() == llvm::Instruction::FNeg) {
    emitIndent(Indent);
    OS << Name << " = " << renderInline(Inst) << ";\n";
    return;
  }

  if (auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
    if (computedAllocaLoadIsForwarded(LI) || !valueFeedsPrintedUse(LI) ||
        isJoinCallArgAlloca(asAllocaPointer(LI->getPointerOperand())) ||
        joinFieldDefaultText(asAllocaPointer(LI->getPointerOperand())))
      return;
    if (auto Text = ValueTexts.find(LI);
        Text != ValueTexts.end() && !Text->second.empty())
      return;
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(LI->getPointerOperand())) {
      // Opaque LLVM pointers can read a floating view of integer storage (or
      // the reverse). Assignment would numerically convert the value in C.
      if (Slot->getAllocatedType() != LI->getType() &&
          (Slot->getAllocatedType()->isFloatingPointTy() ||
           LI->getType()->isFloatingPointTy()) &&
          writeRawMemoryCopy(Inst, Indent))
        return;
      if (auto It = AllocaTypes.find(Slot); It != AllocaTypes.end())
        ValueTypes[&Inst] = It->second;
      if (isTypedRecordCursorSlot(Slot))
        return;
      emitIndent(Indent);
      OS << Name << " = " << getName(Slot) << ";\n";
      if (auto Text = AllocaTexts.find(Slot); Text != AllocaTexts.end())
        ValueTexts[&Inst] = Text->second;
      return;
    }
    if (auto Member = typedLoadAccess(*LI)) {
      ValueTypes[&Inst] = Member->Type;
      // A store to the member follows before a use: read it here.
      if (readCrossesItsStore(*LI)) {
        MaterializedExpressions.insert(LI);
        emitIndent(Indent);
        OS << Name << " = " << memberAsAccessed(*LI, Member->Text, Member->Type)
           << ";\n";
        return;
      }
      ValueTexts[&Inst] = Member->Text;
      return;
    }
    if (auto Member = frameSlotAccess(LI->getPointerOperand(),
                                      llvmAccessSize(LI->getType()),
                                      /*AddressOf=*/false,
                                      /*Synthesize=*/false,
                                      /*Overlay=*/false, LI->getType())) {
      ValueTypes[&Inst] = Member->Type;
      // Memory may change before a use: read the slot here.
      if (!slotReadAtUses(*LI)) {
        // A pointer member read into an integer temporary converts, as the
        // read deferred to its uses does.
        emitIndent(Indent);
        OS << Name << " = " << memberAsAccessed(*LI, Member->Text, Member->Type)
           << ";\n";
        return;
      }
      ValueTexts[&Inst] = Member->Text;
      return;
    }
    if (auto Index = typedIndexAccess(LI->getPointerOperand())) {
      ValueTypes[&Inst] = Index->Type;
      if (readCrossesItsStore(*LI)) {
        emitIndent(Indent);
        OS << Name << " = " << memberAsAccessed(*LI, Index->Text, Index->Type)
           << ";\n";
        return;
      }
      ValueTexts[&Inst] = Index->Text;
      return;
    }
    if (writeRawMemoryCopy(Inst, Indent))
      return;
    emitIndent(Indent);
    if (auto VA = imageDataVA(LI->getPointerOperand())) {
      const auto *LoadTy = LI->getType();
      const uint16_t Size =
          LoadTy && LoadTy->isIntegerTy()
              ? static_cast<uint16_t>(LoadTy->getIntegerBitWidth() / 8)
              : 0;
      if (auto Imm = foldReadonlyScalar(*VA, Size)) {
        const std::string Hex = "0x" + llvm::utohexstr(*Imm);
        KnownImmediates[&Inst] = Hex;
        OS << Name << " = " << Hex << ";\n";
        return;
      }
      if (auto Text = ValueTexts.find(LI);
          Text != ValueTexts.end() && !Text->second.empty())
        return;
      // An object the unit declares as wide as the load reads by its name;
      // a header's object, of the header's type, through its address.
      if (std::string Image = imageDataCName(LI->getPointerOperand());
          !Image.empty() && !headerDeclaresObject(Image))
        OS << Name << " = " << Image << ";\n";
      else
        OS << Name << " = *(" << typeToCLLVM(LI->getType()) << "*)"
           << accessPointerStr(LI->getPointerOperand()) << ";\n";
    } else
      OS << Name << " = *(" << typeToCLLVM(LI->getType()) << "*)"
         << accessPointerStr(LI->getPointerOperand()) << ";\n";
    return;
  }

  if (auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
    if (const std::string Segment =
            renderX86SegmentedStore(Opts.TheArch, *SI,
                                    [this](const llvm::Value *Value) {
                                      return integerPointerOperandStr(Value);
                                    });
        !Segment.empty()) {
      emitIndent(Indent);
      OS << Segment << "\n";
      return;
    }
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(SI->getPointerOperand())) {
      const llvm::Value *Stored = SI->getValueOperand();
      if (Slot->getAllocatedType() != Stored->getType() &&
          (Slot->getAllocatedType()->isFloatingPointTy() ||
           Stored->getType()->isFloatingPointTy()) &&
          writeRawMemoryCopy(Inst, Indent))
        return;
      noteAllocaStore(Slot, Stored);
      if (isKilledEntryZeroStore(SI, Slot))
        return;
      if (storeFeedsPhiCallTail(SI))
        return;
      if (!isJoinArmStore(SI) &&
          (OmittedInlined.count(SI) || allocaStoreIsHidden(Slot, Stored)))
        return;
      if (ForwardedFieldArgs.count(Slot)) {
        auto Imm = foldImmediate(Stored);
        if (!Imm || *Imm != "0")
          return;
      }
      emitIndent(Indent);
      if (isTypedRecordCursorSlot(Slot)) {
        std::string Text = ultimateComposedText(Stored);
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Stored)) {
          if (const llvm::AllocaInst *Src =
                  asAllocaPointer(LI->getPointerOperand());
              Src && Src != Slot) {
            auto SrcTyped = [&] {
              if (isTypedRecordCursorSlot(Src))
                return true;
              auto Ty = AllocaTypes.find(Src);
              return Ty != AllocaTypes.end() && Ty->second &&
                     Ty->second->Kind == NdTypeKind::Ptr &&
                     Ty->second->Pointee &&
                     Ty->second->Pointee->Kind == NdTypeKind::Struct &&
                     !Ty->second->Pointee->SourceName.empty() &&
                     !Ty->second->Pointee->IsEnum;
            };
            if (SrcTyped()) {
              auto SameText = [&](const llvm::Value *Value) {
                if (!Value || Text.empty())
                  return false;
                auto Cached = ValueTexts.find(Value);
                return Cached != ValueTexts.end() && Cached->second == Text;
              };
              bool UseName =
                  Text.empty() || Text.find("m_ppBins[") != std::string::npos;
              if (!UseName) {
                if (auto Cached = AllocaTexts.find(Src);
                    Cached != AllocaTexts.end() && Cached->second == Text)
                  UseName = true;
                if (!UseName) {
                  if (auto Home = AllocaHomeValues.find(Src);
                      Home != AllocaHomeValues.end())
                    UseName = SameText(Home->second);
                }
              }
              const llvm::AllocaInst *Named = nullptr;
              if (UseName) {
                const llvm::AllocaInst *Cur = Src;
                llvm::SmallPtrSet<const llvm::AllocaInst *, 8> Seen;
                while (Cur && Seen.insert(Cur).second) {
                  const llvm::Value *HomeVal = nullptr;
                  if (auto Home = AllocaHomeValues.find(Cur);
                      Home != AllocaHomeValues.end())
                    HomeVal = Home->second;
                  if (HomeVal && !allocaStoreIsHidden(Cur, HomeVal)) {
                    Named = Cur;
                    break;
                  }
                  const auto *HomeLoad =
                      llvm::dyn_cast_or_null<llvm::LoadInst>(HomeVal);
                  const llvm::AllocaInst *Next =
                      HomeLoad ? asAllocaPointer(HomeLoad->getPointerOperand())
                               : nullptr;
                  if (!Next || Next == Slot)
                    break;
                  Cur = Next;
                }
              }
              if (Named) {
                std::string SrcName;
                if (auto Name = ValNames.find(Named);
                    Name != ValNames.end() && !Name->second.empty())
                  SrcName = Name->second;
                else
                  SrcName = getName(const_cast<llvm::AllocaInst *>(Named));
                if (!SrcName.empty() && SrcName != getName(Slot))
                  Text = std::move(SrcName);
              }
            }
          }
        }
        if (!Text.empty()) {
          OS << getName(Slot) << " = " << Text << ";\n";
          return;
        }
      }
      OS << getName(Slot) << " = " << enumStoredText(Slot, Stored) << ";\n";
    } else {
      const llvm::CallBase *Fill = nullptr;
      if (auto Packed = LeftoverSiblingFill.find(SI);
          Packed != LeftoverSiblingFill.end())
        Fill = Packed->second;
      else
        Fill = leftoverPackedSiblingFill(*SI);
      if (Fill) {
        const uint16_t FillSize = llvmAccessSize(Fill->getType());
        if (auto Member = frameSlotAccess(SI->getPointerOperand(),
                                          FillSize ? FillSize : 4,
                                          /*AddressOf=*/false,
                                          /*Synthesize=*/false,
                                          /*Overlay=*/true, Fill->getType())) {
          emitIndent(Indent);
          OS << Member->Text << " = " << valueStr(Fill) << ";\n";
          return;
        }
      }
      if (OmittedLeftoverNarrow.count(SI) || storeIsLeftoverHomeUndef(*SI))
        return;
      if (auto Member = typedStoreAccess(*SI)) {
        emitIndent(Indent);
        if (const auto Number = storedNumber(*Member, SI->getValueOperand()))
          OS << *Number << ";\n";
        else if (std::string Up = inplaceIntegerUpdate(*SI, Member->Text,
                                                       SI->getValueOperand());
                 !Up.empty())
          OS << Up << ";\n";
        else {
          // A pointer parameter stored whole is the address it holds.
          const auto *Param =
              llvm::dyn_cast<llvm::Argument>(SI->getValueOperand());
          const auto ParamName = Param && PointerParams.count(Param)
                                     ? ValNames.find(Param)
                                     : ValNames.end();
          std::string Value =
              ParamName != ValNames.end()
                  ? ParamName->second
                  : integerCallStoredText(SI->getValueOperand(),
                                          Member->Type && Member->Type->Kind ==
                                                              NdTypeKind::Int);
          // A constant stored to an enumeration names its enumerator.
          if (const auto *Constant =
                  llvm::dyn_cast<llvm::ConstantInt>(SI->getValueOperand());
              Constant && Member->Type &&
              Member->Type->Kind == NdTypeKind::Struct &&
              Member->Type->IsEnum && Constant->getBitWidth() <= 64)
            if (auto Name =
                    enumeratorDisplay(Member->Type, Constant->getZExtValue()))
              Value = *Name;
          // A member the unit's definitions declare takes their type, which
          // C converts an integer or another pointer to only by a cast; a
          // pointer parameter's name is a pointer, whatever the machine
          // value it carries.
          const llvm::Type *Stored = SI->getValueOperand()->getType();
          const bool StoredPointer =
              Stored->isPointerTy() || ParamName != ValNames.end();
          if (Opts.RecordDefinitions && Member->Type &&
              !llvm::isa<llvm::ConstantPointerNull>(SI->getValueOperand()) &&
              !(llvm::isa<llvm::ConstantInt>(SI->getValueOperand()) &&
                llvm::cast<llvm::ConstantInt>(SI->getValueOperand())
                    ->isZero()) &&
              ((Member->Type->Kind == NdTypeKind::Ptr &&
                (Stored->isIntegerTy() || StoredPointer)) ||
               (Member->Type->Kind == NdTypeKind::Int && StoredPointer)))
            Value = "(__typeof__(" + Member->Text + "))(" +
                    (StoredPointer && Member->Type->Kind == NdTypeKind::Int
                         ? "(uintptr_t)"
                         : "") +
                    Value + ")";
          OS << Member->Text << " = " << Value << ";\n";
        }
        return;
      }
      const llvm::Value *Stored = SI->getValueOperand();
      const uint16_t Size = llvmAccessSize(Stored->getType());
      const bool OverlayInt =
          Stored->getType()->isIntegerTy() &&
          !llvm::isa<llvm::ConstantPointerNull>(Stored) &&
          !(llvm::isa<llvm::ConstantInt>(Stored) &&
            llvm::cast<llvm::ConstantInt>(Stored)->isZero());
      auto integerReturnCall = [&](const llvm::Value *V) {
        std::set<const llvm::Value *> Seen;
        while (V && Seen.insert(V).second) {
          if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
            if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(
                    Cast)) {
              V = Cast->getOperand(0);
              continue;
            }
          }
          if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(V)) {
            llvm::Type *Ty = CB->getType();
            return Ty && Ty->isIntegerTy() && !Ty->isIntegerTy(1);
          }
          if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
            if (const llvm::AllocaInst *Home =
                    asAllocaPointer(LI->getPointerOperand())) {
              if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
                  Prev && Prev != V) {
                V = Prev;
                continue;
              }
            }
          }
          return false;
        }
        return false;
      };
      auto zeroPastAddressTakenByteObject = [&]() {
        // Bytes past a frame record member belong to the same object: a
        // callee given the member's address may read them.
        auto Imm = foldImmediate(Stored);
        if (!Imm || *Imm != "0" || !SyntheticFrame || FrameRecord)
          return false;
        const auto Peeled = peelPointerOffset(SI->getPointerOperand());
        if (!Peeled || Peeled->first != SyntheticFrame)
          return false;
        if (FrameSlots.count(Peeled->second))
          return false;
        for (const auto &[SlotOff, Slot] : FrameSlots) {
          const TypeRef Ty = Slot.Type ? Slot.Type : Slot.CallType;
          if (Slot.Name.empty() || !Slot.AddressTaken || !Ty || !Ty->Size ||
              Ty->Size > 8)
            continue;
          if (SlotOff + static_cast<uint64_t>(Ty->Size) == Peeled->second)
            return true;
        }
        return false;
      };
      if (auto Member =
              frameSlotAccess(SI->getPointerOperand(), Size,
                              /*AddressOf=*/false,
                              /*Synthesize=*/false,
                              /*Overlay=*/OverlayInt, Stored->getType())) {
        if (OverlayInt && !integerReturnCall(Stored) &&
            (llvm::StringRef(Member->Text).ends_with(".values_") ||
             llvm::StringRef(Member->Text).ends_with("->values_"))) {
          if (auto Typed =
                  frameSlotAccess(SI->getPointerOperand(), Size,
                                  /*AddressOf=*/false,
                                  /*Synthesize=*/false,
                                  /*Overlay=*/false, Stored->getType()))
            Member = std::move(Typed);
        }
        if (llvm::StringRef(Member->Text).ends_with(".m_pszData") &&
            isResultParamValue(Stored))
          return;
        std::string StoredText = integerCallStoredText(
            Stored, FrameRecord || (Member->Type &&
                                    Member->Type->Kind == NdTypeKind::Int));
        const std::string IntegerText = StoredText;
        // The printed call prototype can be narrower or a pointer even when
        // the lifted store carries i64 machine bits. Keep the call expression
        // readable, but make the field assignment's conversion explicit.
        const llvm::StringRef MemberText(Member->Text);
        const bool ArgListField = MemberText.ends_with(".types_") ||
                                  MemberText.ends_with("->types_") ||
                                  MemberText.ends_with(".values_") ||
                                  MemberText.ends_with("->values_");
        if (ArgListField && Size == 8 && Member->Type &&
            Member->Type->Size == Size) {
          const llvm::Value *Root = Stored;
          std::set<const llvm::Value *> Seen;
          for (
              unsigned Depth = 0;
              Root &&
              Depth <
                  ::neverd::limits::backend::
                      kLLVMCStmtWriterLLVMCWriterWriteInstructionImplDepthLimit &&
              Seen.insert(Root).second;
              ++Depth) {
            if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Root)) {
              if (llvm::isa<llvm::SExtInst, llvm::ZExtInst, llvm::TruncInst,
                            llvm::PtrToIntInst, llvm::IntToPtrInst,
                            llvm::BitCastInst>(Cast)) {
                Root = Cast->getOperand(0);
                continue;
              }
            }
            if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Root)) {
              if (const auto *Home =
                      asAllocaPointer(Load->getPointerOperand())) {
                if (const llvm::Value *Prev = allocaStoredValueBefore(Load);
                    Prev && Prev != Root) {
                  Root = Prev;
                  continue;
                }
              }
            }
            break;
          }
          if (const auto *Call = llvm::dyn_cast_or_null<llvm::CallBase>(Root)) {
            TypeRef ReturnType;
            if (auto FS = debugCallee(*Call))
              ReturnType = FS->ReturnType;
            if (!ReturnType)
              if (const MsvcCallee *Msvc =
                      msvcMember(printedCalleeName(*Call))) {
                if (Msvc->ReturnKind == MsvcReturnKind::WCharPtr)
                  ReturnType = NdType::makePtr(NdType::makeInt(2, false));
                else if (Msvc->ReturnKind == MsvcReturnKind::VoidPtr)
                  ReturnType = NdType::makePtr();
                else if (Msvc->ReturnKind == MsvcReturnKind::Int32)
                  ReturnType = NdType::makeInt(4, true);
              }
            if (!ReturnType && Call->getType()->isPointerTy())
              ReturnType = NdType::makePtr();
            if (!ReturnType && Call->getType()->isIntegerTy())
              ReturnType =
                  NdType::makeInt(llvmAccessSize(Call->getType()), false);
            if (Member->Type->Kind == NdTypeKind::Ptr &&
                Stored->getType()->isIntegerTy()) {
              // Preserve all LLVM truncation and extension in StoredText;
              // the final field conversion must not bypass those operations.
              StoredText = "(" + castTypeOf(*Member) + ")(uintptr_t)(" +
                           StoredText + ")";
            } else if (ReturnType) {
              if (Member->Type->Kind == NdTypeKind::Int &&
                  ReturnType->Kind == NdTypeKind::Ptr &&
                  ReturnType->Size == Size && StoredText == valueStr(Call)) {
                StoredText = "(uintptr_t)(" + StoredText + ")";
              }
            }
          }
        } else if (Member->Type && Member->Type->Size == Size) {
          // C converts between a field the debug information declares and
          // the other kind of word the lifted store carries only explicitly:
          // an integer into a pointer field, as `g.name` of a guard takes a
          // string's address the code computed, and a pointer into an
          // integer.
          if (Member->Type->Kind == NdTypeKind::Ptr &&
              Stored->getType()->isIntegerTy())
            StoredText =
                "(" + castTypeOf(*Member) + ")(uintptr_t)(" + StoredText + ")";
          else if (Member->Type->Kind == NdTypeKind::Int &&
                   Stored->getType()->isPointerTy())
            StoredText = "(uintptr_t)(" + StoredText + ")";
          // A record the store writes whole from an integer, as the two
          // words a 16-byte move carries into Go's funcInfo, takes its bits.
          else if (StoredText == IntegerText)
            StoredText =
                storedInRecord(*Member, *Stored, std::move(StoredText));
        }
        emitIndent(Indent);
        if (const auto Number = storedNumber(*Member, Stored))
          OS << *Number << ";\n";
        else if (std::string Up =
                     inplaceIntegerUpdate(*SI, Member->Text, Stored);
                 !Up.empty())
          OS << Up << ";\n";
        else
          OS << Member->Text << " = " << StoredText << ";\n";
      } else if (std::string Image = imageDataCName(SI->getPointerOperand());
                 !Image.empty() && !headerDeclaresObject(Image)) {
        // The object has the integer type of its storage: an integer value
        // the pointer-offset printer spells as an address is converted, as
        // the stores below convert it.
        emitIndent(Indent);
        OS << Image << " = " << integerPointerOperandStr(SI->getValueOperand())
           << ";\n";
      } else if (Size && Size <= 4) {
        if (auto Member =
                frameSlotAccess(SI->getPointerOperand(), Size,
                                /*AddressOf=*/false,
                                /*Synthesize=*/true,
                                /*Overlay=*/false, Stored->getType())) {
          emitIndent(Indent);
          OS << storedNumber(*Member, Stored)
                    .value_or(Member->Text + " = " +
                              integerCallStoredText(Stored,
                                                    /*AsInteger=*/FrameRecord))
             << ";\n";
          return;
        }
        const auto *Init =
            llvm::dyn_cast<llvm::ConstantInt>(SI->getValueOperand());
        if (Init && Init->getBitWidth() <= 64 && Init->getSExtValue() == -2 &&
            SyntheticFrame &&
            functionNeedsAnalysisOnlyEHWrap(*SI->getFunction())) {
          if (const auto Peeled = peelPointerOffset(SI->getPointerOperand());
              Peeled && Peeled->first == SyntheticFrame)
            return;
        }
        if (zeroPastAddressTakenByteObject())
          return;
        if (writeRawMemoryCopy(Inst, Indent))
          return;
        emitIndent(Indent);
        OS << "*(" << typeToCLLVM(SI->getValueOperand()->getType()) << "*)"
           << accessPointerStr(SI->getPointerOperand()) << " = "
           << integerPointerOperandStr(SI->getValueOperand()) << ";\n";
        if (DeferredUnknownFlags.count(Stored) &&
            !ObservedKnownBits.count(Stored) && !ReadingDeferredPayload)
          LastObservedStore = SI;
      } else {
        const auto *Init =
            llvm::dyn_cast<llvm::ConstantInt>(SI->getValueOperand());
        if (Init && Init->getBitWidth() <= 64 && Init->getSExtValue() == -2 &&
            SyntheticFrame &&
            functionNeedsAnalysisOnlyEHWrap(*SI->getFunction())) {
          if (const auto Peeled = peelPointerOffset(SI->getPointerOperand());
              Peeled && Peeled->first == SyntheticFrame)
            return;
        }
        if (zeroPastAddressTakenByteObject())
          return;
        if (writeRawMemoryCopy(Inst, Indent))
          return;
        const std::string Type = typeToCLLVM(Stored->getType());
        const std::string Pointer = accessPointerStr(SI->getPointerOperand());
        const uint64_t Bytes =
            CurMod->getDataLayout().getTypeStoreSize(Stored->getType());
        emitIndent(Indent);
        if (SI->isVolatile() && c_memory::assumesAlignment(Bytes) &&
            !holdsAlignment(*SI->getPointerOperand(), Bytes, SI->getAlign()))
          OS << c_memory::packedObject(Type, "volatile", "(" + Pointer + ")");
        else
          OS << "*(" << Type << "*)" << Pointer;
        OS << " = " << integerPointerOperandStr(Stored) << ";\n";
        if (DeferredUnknownFlags.count(Stored) &&
            !ObservedKnownBits.count(Stored) && !ReadingDeferredPayload)
          LastObservedStore = SI;
      }
    }
    return;
  }

  if (llvm::isa<llvm::AllocaInst>(&Inst))
    return;

  if (auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(&Inst)) {
    writeGEP(*GEP, Name, Indent);
    return;
  }

  if (Inst.isCast()) {
    const auto *Operand = Inst.getOperand(0);
    auto Src = Operand->getType()->isIntegerTy()
                   ? integerPointerOperandStr(Operand)
                   : valueStr(Operand);
    if (isFloatingPointBitcast(Inst)) {
      const auto *Cast = llvm::cast<llvm::BitCastInst>(&Inst);
      const unsigned Bytes = Cast->getSrcTy()->getPrimitiveSizeInBits() / 8;
      const std::string Source = freshVar("bitcast_source");
      emitIndent(Indent);
      OS << Name << " = 0;\n";
      emitIndent(Indent);
      OS << "{ " << typeToCLLVM(Cast->getSrcTy()) << " " << Source << " = "
         << Src << ";\n";
      emitIndent(Indent + 1);
      OS << "__builtin_memcpy(&" << Name << ", &" << Source << ", " << Bytes
         << ");\n";
      emitIndent(Indent);
      OS << "}\n";
      return;
    }
    emitIndent(Indent);
    OS << Name << " = "
       << castStr(Inst.getOpcode(), Src, Inst.getOperand(0)->getType(),
                  Inst.getType())
       << ";\n";
    return;
  }

  if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst)) {
    writeCall(*Call, Name, Indent);
    return;
  }

  if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(&Inst)) {
    writeInvoke(*Invoke, Name, Indent);
    return;
  }

  if (auto *CS = llvm::dyn_cast<llvm::CatchSwitchInst>(&Inst)) {
    writeCatchSwitch(*CS, Indent);
    return;
  }

  if (llvm::isa<llvm::CatchPadInst, llvm::CleanupPadInst>(&Inst))
    return;

  if (auto *CR = llvm::dyn_cast<llvm::CatchReturnInst>(&Inst)) {
    writeGoto(Inst.getParent(), CR->getSuccessor(), Indent);
    return;
  }

  if (auto *Clean = llvm::dyn_cast<llvm::CleanupReturnInst>(&Inst)) {
    writeCleanupRet(*Clean, Indent);
    return;
  }

  if (auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(&Inst)) {
    const llvm::BasicBlock *Target = Br->getSuccessor(0);
    if (!edgePrintsPhiCopy(Inst.getParent(), Target) &&
        uncondBranchFallsIntoEHBoundary(Inst.getParent(), Target)) {
      writePhiCopies(Inst.getParent(), Target, Indent);
      if (!EHSkippedMainBlocks.empty())
        EHFallthroughLabelCandidates.insert(Target);
      return;
    }
    const bool FallsThrough = joinPrintsNext(Inst.getParent(), Target);
    writeGoto(Inst.getParent(), Target, Indent, !FallsThrough);
    return;
  }

  if (auto *Br = llvm::dyn_cast<llvm::CondBrInst>(&Inst)) {
    const llvm::BasicBlock *From = Inst.getParent();
    const llvm::BasicBlock *Then = Br->getSuccessor(0);
    const llvm::BasicBlock *Else = Br->getSuccessor(1);
    if (const llvm::BasicBlock *Taken = impliedPointerSuccessor(Br)) {
      const llvm::BasicBlock *Body = Taken == Then
                                         ? straightLineTrueArm(From, Then, true)
                                         : straightLineFalseSkip(From, Else);
      const llvm::BasicBlock *Other = Taken == Then ? Else : Then;
      llvm::SmallVector<const llvm::BasicBlock *, 4> DeadNull;
      if (deadNullAssignBlocks(Br, Taken, DeadNull)) {
        for (const llvm::BasicBlock *BB : DeadNull)
          InlinedFallthroughBlocks.insert(BB);
      }
      if (Body) {
        for (llvm::Instruction &BodyInst :
             *const_cast<llvm::BasicBlock *>(Body)) {
          if (BodyInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&BodyInst))
            continue;
          writeInstruction(BodyInst, Indent);
        }
        if (const auto *Go =
                llvm::dyn_cast<llvm::UncondBrInst>(Body->getTerminator())) {
          const llvm::BasicBlock *Succ = Go->getSuccessor(0);
          // Both edges already meet, so the continuation prints after this if.
          if (Succ && printBranchTarget(Succ) != printBranchTarget(Other)) {
            const bool Falls =
                joinPrintsNext(From, Succ) && !cursorForExitsAt(Succ);
            writeGoto(Body, Succ, Indent, !Falls);
          }
        } else if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(
                       Body->getTerminator())) {
          writeInstruction(*const_cast<llvm::ReturnInst *>(Ret), Indent);
        }
        InlinedFallthroughBlocks.insert(Body);
      } else {
        writeGoto(From, Taken, Indent);
      }
      return;
    }
    std::vector<const llvm::BasicBlock *> ChainConds;
    const llvm::BasicBlock *ChainArm = nullptr;
    const llvm::BasicBlock *ChainDef = nullptr;
    const llvm::BasicBlock *ChainJoin = nullptr;
    bool ChainInvert = false;
    if (conditionChainElse(From, ChainConds, ChainArm, ChainDef, ChainJoin,
                           ChainInvert)) {
      auto Group = [](const std::string &S) {
        if (S.find("&&") != std::string::npos ||
            S.find("||") != std::string::npos)
          return "(" + S + ")";
        return S;
      };
      auto InvertText = [](std::string Cond) {
        auto Wrapped = [](const std::string &S) {
          if (S.size() < 2 || S.front() != '(' || S.back() != ')')
            return false;
          int Depth = 0;
          for (size_t I = 0; I < S.size(); ++I) {
            if (S[I] == '(')
              ++Depth;
            else if (S[I] == ')') {
              --Depth;
              if (Depth == 0 && I + 1 != S.size())
                return false;
            }
          }
          return Depth == 0;
        };
        if (Cond.size() >= 2 && Cond[0] == '!' && Wrapped(Cond.substr(1)))
          return Cond.substr(2, Cond.size() - 3);
        return "!(" + Cond + ")";
      };
      std::string Cond;
      bool CondOk = true;
      for (const llvm::BasicBlock *PieceBB : ChainConds) {
        const auto *PieceBr =
            llvm::cast<llvm::CondBrInst>(PieceBB->getTerminator());
        const auto SavedLast = AllocaLastValues;
        AllocaLastValues.clear();
        for (const llvm::Instruction &Local : *PieceBB) {
          const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
          if (!SI)
            continue;
          if (const llvm::AllocaInst *Slot =
                  asAllocaPointer(SI->getPointerOperand()))
            AllocaLastValues[Slot] = SI->getValueOperand();
        }
        std::string Piece = condStr(PieceBr->getCondition());
        std::optional<std::string> Swapped;
        if (ChainInvert)
          Swapped = invertedRelationalText(PieceBr->getCondition());
        AllocaLastValues = SavedLast;
        if (ChainInvert)
          Piece = Swapped ? std::move(*Swapped) : InvertText(std::move(Piece));
        Piece = Group(Piece);
        if (Piece.empty()) {
          CondOk = false;
          break;
        }
        for (const llvm::Instruction &Local : *PieceBB) {
          const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Local);
          if (!Call)
            continue;
          const std::string Callee = printedCalleeName(*Call);
          if (!Callee.empty() && Piece.find(Callee) == std::string::npos) {
            CondOk = false;
            break;
          }
        }
        if (!CondOk)
          break;
        if (!Cond.empty())
          Cond += " && ";
        Cond += Piece;
      }
      if (CondOk) {
        for (size_t I = 1; I < ChainConds.size(); ++I)
          ConditionChainBodies.insert(ChainConds[I]);
        ConditionChainBodies.insert(ChainArm);
        ConditionChainBodies.insert(ChainDef);
        const bool Falls = joinPrintsNext(From, ChainJoin);
        emitIndent(Indent);
        OS << "if (" << Cond << ") {\n";
        for (llvm::Instruction &ArmInst :
             *const_cast<llvm::BasicBlock *>(ChainArm)) {
          if (ArmInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&ArmInst))
            continue;
          writeInstruction(ArmInst, Indent + 1);
        }
        if (!Falls)
          writeGoto(ChainArm, ChainJoin, Indent + 1);
        emitIndent(Indent);
        OS << "} else {\n";
        for (llvm::Instruction &DefInst :
             *const_cast<llvm::BasicBlock *>(ChainDef)) {
          if (DefInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&DefInst))
            continue;
          writeInstruction(DefInst, Indent + 1);
        }
        if (!Falls)
          writeGoto(ChainDef, ChainJoin, Indent + 1);
        emitIndent(Indent);
        OS << "}\n";
        return;
      }
    }
    const llvm::BasicBlock *ThenJoin = straightAssignArmJoin(Then);
    const llvm::BasicBlock *ElseJoin = straightAssignArmJoin(Else);
    if (Then && Else && Then != Else && ThenJoin && ThenJoin == ElseJoin) {
      auto PrintedStore =
          [&](const llvm::BasicBlock *Arm) -> const llvm::StoreInst * {
        const llvm::StoreInst *Store = nullptr;
        for (const llvm::Instruction &Local : *Arm) {
          if (Local.isTerminator())
            break;
          const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
          if (!SI) {
            // A ternary replaces the entire arm. A materialized load or
            // expression still needs its assignment in that arm, so retain
            // the if/else when any such statement would be discarded.
            if (instructionIsPrinted(Local))
              return nullptr;
            continue;
          }
          if (!SI->isSimple())
            return nullptr;
          if (!asAllocaPointer(SI->getPointerOperand()))
            return nullptr;
          if (!instructionIsPrinted(*SI))
            continue;
          if (Store)
            return nullptr;
          Store = SI;
        }
        return Store;
      };
      const llvm::StoreInst *ThenStore = PrintedStore(Then);
      const llvm::StoreInst *ElseStore = PrintedStore(Else);
      const llvm::AllocaInst *ThenSlot =
          ThenStore ? asAllocaPointer(ThenStore->getPointerOperand()) : nullptr;
      const llvm::AllocaInst *ElseSlot =
          ElseStore ? asAllocaPointer(ElseStore->getPointerOperand()) : nullptr;
      const bool OneImm =
          ThenStore && ElseStore &&
          (foldImmediate(ThenStore->getValueOperand()).has_value() !=
           foldImmediate(ElseStore->getValueOperand()).has_value());
      if (ThenSlot && ThenSlot == ElseSlot && !allocaAddressTaken(ThenSlot) &&
          OneImm && !edgePrintsPhiCopy(Then, ThenJoin) &&
          !edgePrintsPhiCopy(Else, ElseJoin)) {
        auto LastStore =
            [&](const llvm::BasicBlock *BB) -> const llvm::StoreInst * {
          const llvm::StoreInst *Last = nullptr;
          for (const llvm::Instruction &Local : *BB) {
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (SI && asAllocaPointer(SI->getPointerOperand()) == ThenSlot)
              Last = SI;
          }
          return Last;
        };
        llvm::DenseMap<const llvm::BasicBlock *, char> Reach;
        std::function<char(const llvm::BasicBlock *)> Carry =
            [&](const llvm::BasicBlock *BB) -> char {
          if (!BB)
            return 2;
          if (BB == Then || BB == Else)
            return 1;
          if (auto It = Reach.find(BB); It != Reach.end())
            return It->second;
          Reach[BB] = 2;
          if (llvm::pred_empty(BB))
            return 2;
          for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
            if (const llvm::StoreInst *Last = LastStore(Pred)) {
              if (Last != ThenStore && Last != ElseStore)
                return 2;
            } else if (Carry(Pred) != 1) {
              return 2;
            }
          }
          Reach[BB] = 1;
          return 1;
        };
        const llvm::LoadInst *UseLoad = nullptr;
        int Observed = 0;
        for (const llvm::User *U : ThenSlot->users()) {
          const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U);
          if (!LI || LI->getParent() == Then || LI->getParent() == Else)
            continue;
          bool Killed = false;
          for (const llvm::Instruction &Local : *LI->getParent()) {
            if (&Local == LI)
              break;
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (SI && asAllocaPointer(SI->getPointerOperand()) == ThenSlot)
              Killed = true;
          }
          if (Killed || Carry(LI->getParent()) != 1)
            continue;
          std::function<int(const llvm::Value *)> LiveUsers =
              [&](const llvm::Value *V) -> int {
            int Count = 0;
            for (const llvm::User *LU : V->users()) {
              const auto *UserSI = llvm::dyn_cast<llvm::StoreInst>(LU);
              if (UserSI && UserSI->getValueOperand() == V &&
                  !instructionIsPrinted(*UserSI))
                continue;
              if (llvm::isa<llvm::CastInst, llvm::FreezeInst>(LU)) {
                Count += LiveUsers(llvm::cast<llvm::Value>(LU));
                continue;
              }
              ++Count;
            }
            return Count;
          };
          if (LiveUsers(LI) != 1)
            continue;
          ++Observed;
          UseLoad = LI;
        }
        auto ArmText = [&](const llvm::BasicBlock *Arm,
                           const llvm::StoreInst *Store) {
          const auto Saved = AllocaLastValues;
          AllocaLastValues.clear();
          for (const llvm::Instruction &Local : *Arm) {
            if (&Local == Store)
              break;
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (!SI)
              continue;
            if (const llvm::AllocaInst *Slot =
                    asAllocaPointer(SI->getPointerOperand()))
              AllocaLastValues[Slot] = SI->getValueOperand();
          }
          std::string Text = valueStr(Store->getValueOperand());
          AllocaLastValues = Saved;
          return Text;
        };
        const std::string Cond = condStr(Br->getCondition());
        const std::string ThenText = ArmText(Then, ThenStore);
        const std::string ElseText = ArmText(Else, ElseStore);
        if (!Cond.empty() && !ThenText.empty() && !ElseText.empty()) {
          const std::string Ternary =
              "(" + Cond + " ? " + ThenText + " : " + ElseText + ")";
          auto NoteLocal = [&](const llvm::Instruction &Local) {
            if (auto It = ValNames.find(&Local); It != ValNames.end())
              FoldedLocalNames.push_back(It->second);
          };
          for (const llvm::Instruction &Local : *Then)
            NoteLocal(Local);
          for (const llvm::Instruction &Local : *Else)
            NoteLocal(Local);
          if (Observed == 1 && UseLoad)
            SelectUseText[UseLoad] = Ternary;
          else {
            emitIndent(Indent);
            OS << getName(ThenSlot) << " = " << Ternary << ";\n";
          }
          if (Observed == 1)
            FoldedLocalNames.push_back(getName(ThenSlot));
          FoldedJoinArms.insert(Then);
          FoldedJoinArms.insert(Else);
          if (!joinPrintsNext(From, ThenJoin))
            writeGoto(From, ThenJoin, Indent);
          return;
        }
      }
      auto WriteArm = [&](const llvm::BasicBlock *Arm) {
        for (llvm::Instruction &ArmInst :
             *const_cast<llvm::BasicBlock *>(Arm)) {
          if (ArmInst.isTerminator())
            break;
          writeInstruction(ArmInst, Indent + 1);
        }
        // Folding the jump into an if/else does not remove its SSA edge.
        // Publish each arm's incoming values before the shared join runs.
        writePhiCopies(Arm, ThenJoin, Indent + 1);
      };
      emitIndent(Indent);
      OS << "if (" << condStr(Br->getCondition()) << ") {\n";
      WriteArm(Then);
      emitIndent(Indent);
      OS << "} else {\n";
      WriteArm(Else);
      emitIndent(Indent);
      OS << "}\n";
      FoldedJoinArms.insert(Then);
      FoldedJoinArms.insert(Else);
      if (!joinPrintsNext(From, ThenJoin))
        writeGoto(From, ThenJoin, Indent);
      else if (isPrintPassthrough(ThenJoin))
        // The arm copies reached the common block. Its own edge still
        // selects the incoming values at the first printed successor.
        writeGoto(ThenJoin, ThenJoin->getTerminator()->getSuccessor(0), Indent,
                  /*EmitGoto=*/false);
      return;
    }
    {
      llvm::SmallVector<const llvm::BasicBlock *, 4> SkipHeaders;
      llvm::SmallVector<const llvm::BasicBlock *, 4> SkipArms;
      llvm::SmallVector<char, 4> SkipOnTrue;
      llvm::SmallVector<const llvm::BasicBlock *, 32> SkipOwned;
      llvm::SmallVector<const llvm::BasicBlock *, 8> SkipConds;
      llvm::SmallVector<char, 8> SkipTaken;
      llvm::SmallVector<unsigned, 4> SkipCounts;
      llvm::SmallVector<const llvm::BasicBlock *, 4> SkipElided;
      const llvm::BasicBlock *SkipTail = nullptr;
      if (exclusiveSkipElseIf(From, SkipHeaders, SkipArms, SkipOnTrue, SkipTail,
                              SkipOwned, SkipConds, SkipTaken, SkipCounts,
                              SkipElided) &&
          writeExclusiveSkip(SkipHeaders, SkipArms, SkipOnTrue, SkipTail,
                             SkipOwned, SkipConds, SkipTaken, SkipCounts,
                             SkipElided, Indent))
        return;
    }
    // The false edge is the next printed block and carries no phi copy.
    if (Else && Then != Else && joinPrintsNext(From, Else) &&
        !edgePrintsPhiCopy(From, Else)) {
      if (straightLineFalseSkip(From, Else)) {
        writeInvertedFalseSkip(From, Else, Indent);
        return;
      }
      std::string Cond = condStr(Br->getCondition());
      std::set<std::string> SeenConds;
      SeenConds.insert(Cond);
      const llvm::BasicBlock *TrueTarget = printBranchTarget(Then);
      const llvm::BasicBlock *SelectHead = Else;
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> OrSkips;
      if (!straightLineTrueArm(From, Then, true) && TrueTarget) {
        const llvm::BasicBlock *Pred = From;
        const llvm::BasicBlock *Next = Else;
        while (pureSameTargetSkip(Next, TrueTarget, Pred)) {
          const auto *NextBr =
              llvm::cast<llvm::CondBrInst>(Next->getTerminator());
          // This block has not been printed, so AllocaLastValues still
          // holds the previous block. Preview the condition after only
          // this block's alloca stores, then restore the map.
          const auto SavedLast = AllocaLastValues;
          AllocaLastValues.clear();
          for (const llvm::Instruction &Local : *Next) {
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (!SI)
              continue;
            if (const llvm::AllocaInst *Slot =
                    asAllocaPointer(SI->getPointerOperand()))
              AllocaLastValues[Slot] = SI->getValueOperand();
          }
          std::string NextCond = condStr(NextBr->getCondition());
          AllocaLastValues = SavedLast;
          if (NextCond.empty() || !SeenConds.insert(NextCond).second)
            break;
          bool MentionsLocal = false;
          for (const llvm::Instruction &Local : *Next) {
            if (Local.getType()->isVoidTy())
              continue;
            const std::string Name =
                getName(const_cast<llvm::Instruction *>(&Local));
            if (Name.empty())
              continue;
            size_t Pos = 0;
            while ((Pos = NextCond.find(Name, Pos)) != std::string::npos) {
              const bool Left =
                  Pos == 0 || (!std::isalnum(static_cast<unsigned char>(
                                   NextCond[Pos - 1])) &&
                               NextCond[Pos - 1] != '_');
              const size_t End = Pos + Name.size();
              const bool Right =
                  End == NextCond.size() ||
                  (!std::isalnum(static_cast<unsigned char>(NextCond[End])) &&
                   NextCond[End] != '_');
              if (Left && Right) {
                MentionsLocal = true;
                break;
              }
              Pos = End;
            }
            if (MentionsLocal)
              break;
          }
          if (MentionsLocal)
            break;
          Cond = orSkipConds(std::move(Cond), std::move(NextCond));
          InlinedFallthroughBlocks.insert(Next);
          OrSkips.insert(Next);
          Pred = Next;
          Next = NextBr->getSuccessor(1);
        }
        SelectHead = Next;
      }
      if (!InlinedFallthroughBlocks.count(Else)) {
        if (const llvm::BasicBlock *And = andRejoinTest(From, Else)) {
          const auto *AndBr =
              llvm::cast<llvm::CondBrInst>(And->getTerminator());
          std::string Inv;
          if (std::optional<std::string> Swapped =
                  invertedRelationalText(Br->getCondition()))
            Inv = std::move(*Swapped);
          else if (Cond.size() >= 3 && Cond[0] == '!' && Cond[1] == '(' &&
                   Cond.back() == ')')
            Inv = Cond.substr(2, Cond.size() - 3);
          else
            Inv = "!(" + Cond + ")";
          const auto SavedLast = AllocaLastValues;
          AllocaLastValues.clear();
          for (const llvm::Instruction &Local : *And) {
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (!SI)
              continue;
            if (const llvm::AllocaInst *Slot =
                    asAllocaPointer(SI->getPointerOperand()))
              AllocaLastValues[Slot] = SI->getValueOperand();
          }
          const std::string AndCond = condStr(AndBr->getCondition());
          AllocaLastValues = SavedLast;
          bool MentionsLocal = false;
          for (const llvm::Instruction &Local : *And) {
            if (Local.getType()->isVoidTy())
              continue;
            const std::string Name =
                getName(const_cast<llvm::Instruction *>(&Local));
            if (Name.empty())
              continue;
            size_t Pos = 0;
            while ((Pos = AndCond.find(Name, Pos)) != std::string::npos) {
              const bool Left =
                  Pos == 0 || (!std::isalnum(static_cast<unsigned char>(
                                   AndCond[Pos - 1])) &&
                               AndCond[Pos - 1] != '_');
              const size_t End = Pos + Name.size();
              const bool Right =
                  End == AndCond.size() ||
                  (!std::isalnum(static_cast<unsigned char>(AndCond[End])) &&
                   AndCond[End] != '_');
              if (Left && Right) {
                MentionsLocal = true;
                break;
              }
              Pos = End;
            }
            if (MentionsLocal)
              break;
          }
          if (!Inv.empty() && !AndCond.empty() && !MentionsLocal) {
            auto Group = [](const std::string &S) {
              if (S.find("||") != std::string::npos ||
                  S.find("&&") != std::string::npos)
                return "(" + S + ")";
              return S;
            };
            InlinedFallthroughBlocks.insert(And);
            emitIndent(Indent);
            OS << "if (" << Group(Inv) << " && " << Group(AndCond) << ") {\n";
            writeCondTrueEdge(And, AndBr->getSuccessor(0), Indent + 1);
            emitIndent(Indent);
            OS << "}\n";
            return;
          }
        }
      }
      llvm::SmallVector<const llvm::BasicBlock *, 8> ReleaseRegion;
      const llvm::BasicBlock *ReleaseJoin = nullptr;
      if (sameTargetReleaseRegion(From, Else, ReleaseRegion, ReleaseJoin)) {
        std::string Shown = condStr(Br->getCondition());
        if (std::optional<std::string> Swapped =
                invertedRelationalText(Br->getCondition()))
          Shown = std::move(*Swapped);
        else if (std::optional<std::string> Peeled = peelWrappedNot(Shown))
          Shown = std::move(*Peeled);
        else if (!Shown.empty())
          Shown = "!(" + Shown + ")";
        if (!Shown.empty()) {
          llvm::SmallPtrSet<const llvm::BasicBlock *, 16> ReleaseSet(
              ReleaseRegion.begin(), ReleaseRegion.end());
          emitIndent(Indent);
          OS << "if (" << Shown << ") {\n";
          for (const llvm::BasicBlock &RegionBB : *From->getParent()) {
            if (!ReleaseSet.count(&RegionBB) ||
                InlinedFallthroughBlocks.count(&RegionBB) ||
                FoldedJoinArms.count(&RegionBB) ||
                ConditionChainBodies.count(&RegionBB) ||
                DuplicatedAssignBlocks.count(&RegionBB) ||
                isPrintPassthrough(&RegionBB))
              continue;
            const auto *TermBr =
                llvm::dyn_cast<llvm::UncondBrInst>(RegionBB.getTerminator());
            const bool ExitsToJoin =
                TermBr &&
                printBranchTarget(TermBr->getSuccessor(0)) == ReleaseJoin;
            if (!ExitsToJoin) {
              // Only nested block emission uses the inner layout. Once
              // the braces close, the join must be tested against the
              // enclosing region, which can still have a late side arm.
              llvm::SaveAndRestore<BracedLayout> InRelease(BracedRegion,
                                                           {&ReleaseSet});
              writeBasicBlock(RegionBB, Indent + 1);
              continue;
            }
            AfterCxxThrow = false;
            {
              decltype(KnownImmediates) Keep;
              for (const llvm::Instruction &RegionInst : RegionBB) {
                const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&RegionInst);
                if (!Phi)
                  break;
                if (auto It = KnownImmediates.find(Phi);
                    It != KnownImmediates.end())
                  Keep[Phi] = It->second;
              }
              KnownImmediates.swap(Keep);
              AllocaImmediates.clear();
              AllocaLastValues.clear();
            }
            // This block still owns incoming edges when its final jump is
            // replaced by the structured region's fallthrough. Later nested
            // regions can discover a goto that the reference scan predicted
            // would inline, so retain its position just like a full block.
            writeBlockLabel(RegionBB, Indent + 1);
            for (llvm::Instruction &RegionInst :
                 *const_cast<llvm::BasicBlock *>(&RegionBB)) {
              if (&RegionInst == RegionBB.getTerminator() ||
                  llvm::isa<llvm::AllocaInst>(&RegionInst))
                continue;
              writeInstruction(RegionInst, Indent + 1);
            }
          }
          emitIndent(Indent);
          OS << "}\n";
          for (const llvm::BasicBlock *RegionBB : ReleaseRegion)
            InlinedFallthroughBlocks.insert(RegionBB);
          if (!joinPrintsNext(From, ReleaseJoin))
            writeGoto(From, Then, Indent);
          return;
        }
      }
      llvm::SmallVector<const llvm::BasicBlock *, 4> JoinConds;
      llvm::SmallVector<const llvm::BasicBlock *, 4> JoinEdges;
      llvm::SmallVector<const llvm::BasicBlock *, 8> JoinSkip;
      const llvm::BasicBlock *JoinElse = nullptr;
      const llvm::BasicBlock *JoinTail = nullptr;
      if (privateJoinElseIf(From, JoinConds, JoinEdges, JoinElse, JoinTail,
                            JoinSkip)) {
        auto CondOf = [&](const llvm::BasicBlock *Header) {
          const auto *HeaderBr =
              llvm::cast<llvm::CondBrInst>(Header->getTerminator());
          if (Header == From)
            return condStr(HeaderBr->getCondition());
          const auto SavedLast = AllocaLastValues;
          const auto SavedImm = AllocaImmediates;
          AllocaLastValues.clear();
          AllocaImmediates.clear();
          for (const llvm::Instruction &Local : *Header) {
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (!SI)
              continue;
            if (const llvm::AllocaInst *Slot =
                    asAllocaPointer(SI->getPointerOperand()))
              AllocaLastValues[Slot] = SI->getValueOperand();
          }
          std::string Text = condStr(HeaderBr->getCondition());
          AllocaLastValues = SavedLast;
          AllocaImmediates = SavedImm;
          return Text;
        };
        auto WriteOpen = [&](const llvm::BasicBlock *Header, int Depth) {
          AfterCxxThrow = false;
          {
            decltype(KnownImmediates) Keep;
            for (const llvm::Instruction &Local : *Header) {
              const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Local);
              if (!Phi)
                break;
              if (auto It = KnownImmediates.find(Phi);
                  It != KnownImmediates.end())
                Keep[Phi] = It->second;
            }
            KnownImmediates.swap(Keep);
            AllocaImmediates.clear();
            AllocaLastValues.clear();
          }
          for (llvm::Instruction &Local :
               *const_cast<llvm::BasicBlock *>(Header)) {
            if (&Local == Header->getTerminator() ||
                llvm::isa<llvm::AllocaInst>(&Local))
              continue;
            writeInstruction(Local, Depth);
          }
        };
        std::string TopCond = CondOf(JoinConds[0]);
        llvm::SmallVector<std::string, 4> LaterCond;
        bool CondOk = !TopCond.empty();
        for (size_t I = 1; I < JoinConds.size() && CondOk; ++I) {
          LaterCond.push_back(CondOf(JoinConds[I]));
          CondOk = !LaterCond.back().empty();
        }
        if (CondOk) {
          for (const llvm::BasicBlock *Block : JoinSkip)
            InlinedFallthroughBlocks.insert(Block);
          emitIndent(Indent);
          OS << "if (" << TopCond << ") {\n";
          writeCondTrueEdge(JoinConds[0], JoinEdges[0], Indent + 1);
          emitIndent(Indent);
          OS << "} else {\n";
          int Depth = Indent + 1;
          for (size_t I = 1; I < JoinConds.size(); ++I) {
            const auto *PrevBr =
                llvm::cast<llvm::CondBrInst>(JoinConds[I - 1]->getTerminator());
            const llvm::BasicBlock *Hop = PrevBr->getSuccessor(1);
            llvm::SmallPtrSet<const llvm::BasicBlock *, 8> HopSeen;
            while (Hop && Hop != JoinConds[I] && HopSeen.insert(Hop).second) {
              for (llvm::Instruction &Local :
                   *const_cast<llvm::BasicBlock *>(Hop)) {
                if (Local.isTerminator() || llvm::isa<llvm::AllocaInst>(&Local))
                  continue;
                writeInstruction(Local, Depth);
              }
              const auto *HopBr =
                  llvm::dyn_cast<llvm::UncondBrInst>(Hop->getTerminator());
              if (!HopBr)
                break;
              Hop = HopBr->getSuccessor(0);
            }
            WriteOpen(JoinConds[I], Depth);
            emitIndent(Depth);
            OS << "if (" << LaterCond[I - 1] << ") {\n";
            writeCondTrueEdge(JoinConds[I], JoinEdges[I], Depth + 1);
            emitIndent(Depth);
            OS << "} else {\n";
            ++Depth;
          }
          llvm::SmallVector<const llvm::BasicBlock *, 4> ElseChain;
          if (singleEntryUncondTail(JoinConds.back(), JoinConds.back(),
                                    JoinElse, ElseChain)) {
            for (const llvm::BasicBlock *Block : ElseChain) {
              const auto SavedLast = AllocaLastValues;
              AllocaLastValues.clear();
              for (llvm::Instruction &Local :
                   *const_cast<llvm::BasicBlock *>(Block)) {
                if (Local.isTerminator() || llvm::isa<llvm::AllocaInst>(&Local))
                  continue;
                writeInstruction(Local, Depth);
              }
              AllocaLastValues = SavedLast;
            }
          }
          while (Depth > Indent) {
            --Depth;
            emitIndent(Depth);
            OS << "}\n";
          }
          if (joinPrintsNext(From, JoinTail))
            ReferencedBlocks.erase(JoinTail);
          else
            writeGoto(From, JoinTail, Indent);
          return;
        }
      }
      llvm::SmallVector<const llvm::BasicBlock *, 32> SkipRegion;
      const llvm::BasicBlock *SkipTarget = nullptr;
      if (regionBeforeSkipTarget(From, Else, SkipRegion, SkipTarget)) {
        std::string Shown = Cond;
        if (std::optional<std::string> Peeled = peelWrappedNot(Shown))
          Shown = std::move(*Peeled);
        else if (!Shown.empty())
          Shown = "!(" + Shown + ")";
        if (!Shown.empty()) {
          llvm::SmallPtrSet<const llvm::BasicBlock *, 32> SkipSet(
              SkipRegion.begin(), SkipRegion.end());
          llvm::SmallVector<const llvm::BasicBlock *, 8> RestoreInline;
          llvm::SmallVector<const llvm::BasicBlock *, 8> RestoreDup;
          llvm::SmallVector<const llvm::BasicBlock *, 8> RestoreChain;
          llvm::SmallVector<const llvm::BasicBlock *, 8> RestoreFolded;
          for (const llvm::BasicBlock *Block : SkipRegion) {
            if (InlinedFallthroughBlocks.erase(Block))
              RestoreInline.push_back(Block);
            if (DuplicatedAssignBlocks.erase(Block))
              RestoreDup.push_back(Block);
            if (ConditionChainBodies.erase(Block))
              RestoreChain.push_back(Block);
            if (FoldedJoinArms.erase(Block))
              RestoreFolded.push_back(Block);
          }
          emitIndent(Indent);
          OS << "if (" << Shown << ") {\n";
          for (const llvm::BasicBlock *Block : SkipRegion) {
            const llvm::BasicBlock *PhiLatch = nullptr;
            const llvm::BasicBlock *PhiStep = nullptr;
            const llvm::AllocaInst *PhiSlot = nullptr;
            if (!splitPhiCursorLoop(Block, PhiLatch, PhiStep, PhiSlot))
              continue;
            if (PhiLatch && SkipSet.count(PhiLatch))
              InlinedFallthroughBlocks.insert(PhiLatch);
            if (PhiStep && SkipSet.count(PhiStep))
              InlinedFallthroughBlocks.insert(PhiStep);
          }
          {
            llvm::SaveAndRestore<BracedLayout> InSkip(BracedRegion,
                                                      {&SkipSet, SkipTarget});
            for (const llvm::BasicBlock &RegionBB : *From->getParent()) {
              if (SkipSet.count(&RegionBB))
                writeBasicBlock(RegionBB, Indent + 1);
            }
          }
          emitIndent(Indent);
          OS << "}\n";
          for (const llvm::BasicBlock *Block : SkipRegion)
            InlinedFallthroughBlocks.insert(Block);
          for (const llvm::BasicBlock *Block : RestoreDup)
            DuplicatedAssignBlocks.insert(Block);
          for (const llvm::BasicBlock *Block : RestoreChain)
            ConditionChainBodies.insert(Block);
          for (const llvm::BasicBlock *Block : RestoreFolded)
            FoldedJoinArms.insert(Block);
          (void)RestoreInline;
          const bool PrintedInside =
              InlinedFallthroughBlocks.count(SkipTarget) ||
              FoldedJoinArms.count(SkipTarget) ||
              DuplicatedAssignBlocks.count(SkipTarget) ||
              ConditionChainBodies.count(SkipTarget) ||
              SkipSet.count(SkipTarget);
          if (!PrintedInside && joinPrintsNext(From, SkipTarget))
            ReferencedBlocks.erase(SkipTarget);
          else if (!PrintedInside)
            writeGoto(From, SkipTarget, Indent);
          else if (InlinedFallthroughBlocks.count(SkipTarget) &&
                   !SkipSet.count(SkipTarget) && duplicatedCallTail(SkipTarget))
            // The inner exits each printed their own copy of the call
            // and its continuation. None runs on the outer skip edge.
            writeGoto(From, Then, Indent);
          return;
        }
      }
      llvm::SmallVector<const llvm::BasicBlock *, 16> JoinRegion;
      const llvm::BasicBlock *JoinArm = nullptr;
      const llvm::BasicBlock *JoinTarget = nullptr;
      if (!Cond.empty() && laterTrueArmJoinsFallthrough(From, Else, JoinRegion,
                                                        JoinArm, JoinTarget)) {
        llvm::SmallPtrSet<const llvm::BasicBlock *, 16> JoinSet(
            JoinRegion.begin(), JoinRegion.end());
        for (const llvm::BasicBlock *Block : JoinRegion)
          InlinedFallthroughBlocks.erase(Block);
        emitIndent(Indent);
        OS << "if (" << Cond << ") {\n";
        for (llvm::Instruction &ArmInst :
             *const_cast<llvm::BasicBlock *>(JoinArm)) {
          if (ArmInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&ArmInst))
            continue;
          writeInstruction(ArmInst, Indent + 1);
        }
        emitIndent(Indent);
        OS << "} else {\n";
        {
          llvm::SaveAndRestore<BracedLayout> InJoin(BracedRegion,
                                                    {&JoinSet, JoinTarget});
          for (const llvm::BasicBlock &RegionBB : *From->getParent()) {
            if (JoinSet.count(&RegionBB))
              writeBasicBlock(RegionBB, Indent + 1);
          }
        }
        emitIndent(Indent);
        OS << "}\n";
        // An arm of the region laid out behind the join is done only if its
        // branch printed it, which records it. Otherwise the branch jumps to
        // it, and it prints at its own place.
        for (const llvm::BasicBlock *Block : JoinRegion)
          InlinedFallthroughBlocks.insert(Block);
        InlinedFallthroughBlocks.insert(JoinArm);
        if (joinPrintsNext(From, JoinTarget))
          ReferencedBlocks.erase(JoinTarget);
        else
          writeGoto(From, JoinTarget, Indent);
        return;
      }
      // A one-line default assign that the skip and the else-if both reach
      // prints on each of those edges. An outside entry keeps the goto.
      if (!straightLineTrueArm(From, Then, true) && SelectHead && TrueTarget &&
          !InlinedFallthroughBlocks.count(SelectHead)) {
        // The select is printed later with a cleared store map. Matching it
        // here has to use that same map, or a copy store looks live and the
        // default arm is rejected.
        const auto SavedLast = AllocaLastValues;
        const auto SavedImm = AllocaImmediates;
        AllocaLastValues.clear();
        AllocaImmediates.clear();
        const auto *HeadBr =
            llvm::dyn_cast<llvm::CondBrInst>(SelectHead->getTerminator());
        const llvm::BasicBlock *HeadElse =
            HeadBr ? HeadBr->getSuccessor(1) : nullptr;
        const llvm::BasicBlock *HeadBody =
            HeadElse ? straightLineFalseSkip(SelectHead, HeadElse) : nullptr;
        llvm::SmallVector<const llvm::BasicBlock *, 4> SelConds;
        llvm::SmallVector<const llvm::BasicBlock *, 4> SelArms;
        const llvm::BasicBlock *SelDef = nullptr;
        const llvm::BasicBlock *SelJoin = nullptr;
        auto OneAssign = [&](const llvm::BasicBlock *BB) {
          if (!BB)
            return false;
          const auto *Go =
              llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
          if (!Go || !Go->getSuccessor(0) || Go->getSuccessor(0) == BB)
            return false;
          unsigned Printed = 0;
          bool Store = false;
          for (const llvm::Instruction &Inst : *BB) {
            if (&Inst == Go)
              break;
            if (!instructionIsPrinted(Inst))
              continue;
            ++Printed;
            Store = llvm::isa<llvm::StoreInst>(Inst);
          }
          return Printed == 1 && Store;
        };
        auto OriginOk = [&](const llvm::BasicBlock *Pred) {
          llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
          std::function<bool(const llvm::BasicBlock *)> Walk =
              [&](const llvm::BasicBlock *Cur) -> bool {
            if (!Cur || !Seen.insert(Cur).second)
              return false;
            if (isPrintPassthrough(Cur)) {
              if (Cur->getSinglePredecessor())
                return Walk(Cur->getSinglePredecessor());
              if (llvm::pred_empty(Cur))
                return false;
              for (const llvm::BasicBlock *P : llvm::predecessors(Cur))
                if (!Walk(P))
                  return false;
              return true;
            }
            auto InChain = [&](const llvm::BasicBlock *Edge) {
              return Edge == From || Edge == SelectHead ||
                     OrSkips.count(Edge) || llvm::is_contained(SelConds, Edge);
            };
            if (const auto *Br =
                    llvm::dyn_cast<llvm::CondBrInst>(Cur->getTerminator())) {
              const llvm::BasicBlock *TrueT =
                  printBranchTarget(Br->getSuccessor(0));
              const llvm::BasicBlock *FalseT =
                  printBranchTarget(Br->getSuccessor(1));
              // An earlier test of this same default, whose other edge is
              // the chain, is not a third entry.
              if ((TrueT == SelDef && InChain(FalseT)) ||
                  (FalseT == SelDef && InChain(TrueT)))
                return true;
            }
            return InChain(Cur);
          };
          return Walk(Pred);
        };
        bool PredsOk = false;
        if (HeadBody &&
            assignSelectElseIf(SelectHead, HeadBody, SelConds, SelArms, SelDef,
                               SelJoin) &&
            SelDef == TrueTarget && OneAssign(SelDef)) {
          PredsOk = !llvm::pred_empty(SelDef);
          for (const llvm::BasicBlock *Pred : llvm::predecessors(SelDef)) {
            if (!OriginOk(Pred)) {
              PredsOk = false;
              break;
            }
          }
        }
        if (PredsOk) {
          ReferencedBlocks.erase(SelDef);
          emitIndent(Indent);
          OS << "if (" << Cond << ") {\n";
          for (llvm::Instruction &DefInst :
               *const_cast<llvm::BasicBlock *>(SelDef)) {
            if (DefInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&DefInst))
              continue;
            writeInstruction(DefInst, Indent + 1);
          }
          emitIndent(Indent);
          OS << "} else {\n";
          writeInvertedFalseSkip(SelectHead, HeadElse, Indent + 1);
          emitIndent(Indent);
          OS << "}\n";
          InlinedFallthroughBlocks.insert(SelectHead);
          AllocaLastValues = SavedLast;
          AllocaImmediates = SavedImm;
          return;
        }
        AllocaLastValues = SavedLast;
        AllocaImmediates = SavedImm;
      }
      emitIndent(Indent);
      OS << "if (" << Cond << ") {\n";
      writeCondTrueEdge(From, Then, Indent + 1);
      emitIndent(Indent);
      OS << "}\n";
      return;
    }
    if (const llvm::BasicBlock *Body = elseBodyFallsIntoNext(From, Else)) {
      emitIndent(Indent);
      OS << "if (" << condStr(Br->getCondition()) << ") {\n";
      // The false body's statements will be moved before the layout's next
      // block. The true edge must jump past them even when its join was that
      // next block in the original layout.
      writeCondTrueEdge(From, Then, Indent + 1, false);
      emitIndent(Indent);
      OS << "}\n";
      for (llvm::Instruction &BodyInst :
           *const_cast<llvm::BasicBlock *>(Body)) {
        if (BodyInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&BodyInst))
          continue;
        writeInstruction(BodyInst, Indent);
      }
      // Moving the false arm next to its join removes only the printed jump.
      // Its outgoing edge must still publish PHI values, including loop seeds.
      const auto *Go = llvm::cast<llvm::UncondBrInst>(Body->getTerminator());
      writeGoto(Body, Go->getSuccessor(0), Indent, false);
      InlinedFallthroughBlocks.insert(Body);
      return;
    }
    // A conditional block laid out after the shared exit can still be the
    // false edge: one arm is that exit, and the other is the next statement,
    // which itself falls into the exit. Print it here, with that statement
    // inside the arm that reaches it.
    if (Else && Else->getSinglePredecessor() == From &&
        !edgePrintsPhiCopy(From, Else)) {
      const auto *LateBr =
          llvm::dyn_cast<llvm::CondBrInst>(Else->getTerminator());
      // An earlier block has already printed its own branch and may have
      // consumed an arm. Reprinting only its conditional here can jump to
      // that consumed arm without a label. This fold owns later blocks only.
      const llvm::BasicBlock *Later = From->getNextNode();
      while (Later && Later != Else)
        Later = Later->getNextNode();
      if (Later && LateBr &&
          !edgePrintsPhiCopy(Else, LateBr->getSuccessor(0)) &&
          !edgePrintsPhiCopy(Else, LateBr->getSuccessor(1))) {
        const llvm::BasicBlock *TrueT =
            printBranchTarget(LateBr->getSuccessor(0));
        const llvm::BasicBlock *FalseT =
            printBranchTarget(LateBr->getSuccessor(1));
        const llvm::BasicBlock *WorkBB = nullptr;
        bool WorkOnFalse = false;
        auto IsWork = [&](const llvm::BasicBlock *Edge, bool OnFalse) {
          if (!Edge || Edge->getSinglePredecessor() != Else ||
              !joinPrintsNext(From, Edge))
            return false;
          const auto *WorkBr =
              llvm::dyn_cast<llvm::UncondBrInst>(Edge->getTerminator());
          if (!WorkBr || edgePrintsPhiCopy(Else, Edge) ||
              edgePrintsPhiCopy(Edge, WorkBr->getSuccessor(0)))
            return false;
          const llvm::BasicBlock *Tail =
              printBranchTarget(WorkBr->getSuccessor(0));
          const llvm::BasicBlock *Other = OnFalse ? TrueT : FalseT;
          return Tail && Other == Tail;
        };
        if (IsWork(FalseT, true)) {
          WorkBB = LateBr->getSuccessor(1);
          WorkOnFalse = true;
        } else if (IsWork(TrueT, false)) {
          WorkBB = LateBr->getSuccessor(0);
        }
        if (WorkBB) {
          auto InvertCond = [](std::string Cond) {
            if (Cond.size() >= 3 && Cond[0] == '!' && Cond[1] == '(' &&
                Cond.back() == ')')
              return Cond.substr(2, Cond.size() - 3);
            return "!(" + Cond + ")";
          };
          std::string LateCond = condStr(LateBr->getCondition());
          if (WorkOnFalse)
            LateCond = InvertCond(std::move(LateCond));
          if (!LateCond.empty()) {
            emitIndent(Indent);
            OS << "if (" << condStr(Br->getCondition()) << ") {\n";
            writeCondTrueEdge(From, Then, Indent + 1, false);
            emitIndent(Indent);
            OS << "}\n";
            for (llvm::Instruction &LateInst :
                 *const_cast<llvm::BasicBlock *>(Else)) {
              if (LateInst.isTerminator() ||
                  llvm::isa<llvm::AllocaInst>(&LateInst))
                continue;
              writeInstruction(LateInst, Indent);
            }
            emitIndent(Indent);
            OS << "if (" << LateCond << ") {\n";
            for (llvm::Instruction &WorkInst :
                 *const_cast<llvm::BasicBlock *>(WorkBB)) {
              if (WorkInst.isTerminator() ||
                  llvm::isa<llvm::AllocaInst>(&WorkInst))
                continue;
              writeInstruction(WorkInst, Indent + 1);
            }
            emitIndent(Indent);
            OS << "}\n";
            InlinedFallthroughBlocks.insert(Else);
            InlinedFallthroughBlocks.insert(WorkBB);
            // Both late arms continue at the same join. Check the printed
            // order only after moving the arms: inside a braced guard the
            // late test itself may have been the last block of the region.
            const auto *Join = WorkBB->getTerminator()->getSuccessor(0);
            if (!joinPrintsNext(From, Join) || cursorForExitsAt(Join))
              writeGoto(WorkBB, Join, Indent);
            return;
          }
        }
        // One arm is the next printed block. Print this block, branch to
        // the other arm, and let that next block follow.
        const llvm::BasicBlock *FallEdge = nullptr;
        const llvm::BasicBlock *OtherEdge = nullptr;
        bool FallIsTrue = false;
        auto IsFall = [&](const llvm::BasicBlock *Edge) {
          if (!Edge || Edge == Else || Edge->getSinglePredecessor() != Else ||
              edgePrintsPhiCopy(Else, Edge))
            return false;
          return joinPrintsNext(From, Edge);
        };
        if (IsFall(LateBr->getSuccessor(1)) &&
            !IsFall(LateBr->getSuccessor(0))) {
          FallEdge = LateBr->getSuccessor(1);
          OtherEdge = LateBr->getSuccessor(0);
        } else if (IsFall(LateBr->getSuccessor(0)) &&
                   !IsFall(LateBr->getSuccessor(1))) {
          FallEdge = LateBr->getSuccessor(0);
          OtherEdge = LateBr->getSuccessor(1);
          FallIsTrue = true;
        }
        bool TrueExits = true;
        if (const llvm::BasicBlock *Arm =
                straightLineTrueArm(From, Then, true)) {
          const llvm::Instruction *Term = Arm->getTerminator();
          if (const auto *ArmBr = llvm::dyn_cast<llvm::UncondBrInst>(Term))
            TrueExits = !joinPrintsNext(From, ArmBr->getSuccessor(0));
          else
            TrueExits = llvm::isa<llvm::ReturnInst>(Term) ||
                        llvm::isa<llvm::UnreachableInst>(Term);
        }
        if (FallEdge && OtherEdge && TrueExits) {
          auto InvertCond = [](std::string Text) {
            if (Text.size() >= 3 && Text[0] == '!' && Text[1] == '(' &&
                Text.back() == ')')
              return Text.substr(2, Text.size() - 3);
            return "!(" + Text + ")";
          };
          const auto SavedLast = AllocaLastValues;
          AllocaLastValues.clear();
          for (const llvm::Instruction &Local : *Else) {
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local);
            if (!SI)
              continue;
            if (const llvm::AllocaInst *Slot =
                    asAllocaPointer(SI->getPointerOperand()))
              AllocaLastValues[Slot] = SI->getValueOperand();
          }
          std::string LateCond = condStr(LateBr->getCondition());
          AllocaLastValues = SavedLast;
          if (FallIsTrue)
            LateCond = InvertCond(std::move(LateCond));
          if (!LateCond.empty()) {
            emitIndent(Indent);
            OS << "if (" << condStr(Br->getCondition()) << ") {\n";
            // The late block's statements follow the brace, not the next one.
            writeCondTrueEdge(From, Then, Indent + 1, false);
            emitIndent(Indent);
            OS << "}\n";
            for (llvm::Instruction &LateInst :
                 *const_cast<llvm::BasicBlock *>(Else)) {
              if (LateInst.isTerminator() ||
                  llvm::isa<llvm::AllocaInst>(&LateInst))
                continue;
              writeInstruction(LateInst, Indent);
            }
            const llvm::BasicBlock *LoopLatch = nullptr;
            const llvm::BasicBlock *LoopStep = nullptr;
            const llvm::AllocaInst *LoopSlot = nullptr;
            const llvm::BasicBlock *LoopHead = printBranchTarget(FallEdge);
            auto EntersLoop = [&](const llvm::BasicBlock *BB) {
              if (!BB)
                return false;
              if (splitPhiCursorLoop(BB, LoopLatch, LoopStep, LoopSlot))
                return true;
              const auto *Hop =
                  llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
              return Hop && Hop->getSuccessor(0) &&
                     splitPhiCursorLoop(printBranchTarget(Hop->getSuccessor(0)),
                                        LoopLatch, LoopStep, LoopSlot);
            };
            const bool LoopOwnsNull =
                EntersLoop(LoopHead) || EntersLoop(FallEdge);
            if (!LoopOwnsNull) {
              emitIndent(Indent);
              OS << "if (" << LateCond << ") {\n";
              writeGoto(Else, OtherEdge, Indent + 1);
              emitIndent(Indent);
              OS << "}\n";
            } else {
              ReferencedBlocks.erase(FallEdge);
            }
            InlinedFallthroughBlocks.insert(Else);
            return;
          }
        }
      }
    }
    emitIndent(Indent);
    OS << "if (" << condStr(Br->getCondition()) << ") {\n";
    writeCondTrueEdge(From, Then, Indent + 1);
    if (redundantLoopElseContinue(From, Else)) {
      emitIndent(Indent);
      OS << "}\n";
      return;
    }
    emitIndent(Indent);
    OS << "} else {\n";
    writeGoto(From, Else, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    return;
  }

  if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(&Inst)) {
    writeReturn(*Ret, Indent);
    return;
  }

  if (auto *SW = llvm::dyn_cast<llvm::SwitchInst>(&Inst)) {
    const llvm::BasicBlock *From = Inst.getParent();
    const std::string Selector = switchSelector(*SW);
    emitIndent(Indent);
    OS << "switch (" << Selector << ") {\n";
    for (auto &C : SW->cases()) {
      const auto *Value = C.getCaseValue();
      const std::string Label = switchLabel(*SW, Value, /*Normalize=*/true);
      emitIndent(Indent);
      OS << "case " << Label << ": {\n";
      writeGoto(From, C.getCaseSuccessor(), Indent + 1);
      emitIndent(Indent);
      OS << "}\n";
    }
    emitIndent(Indent);
    OS << "default: {\n";
    writeGoto(From, SW->getDefaultDest(), Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    emitIndent(Indent);
    OS << "}\n";
    return;
  }

  if (auto *Extract = llvm::dyn_cast<llvm::ExtractElementInst>(&Inst)) {
    emitIndent(Indent);
    OS << Name << " = (" << valueStr(Extract->getVectorOperand()) << ")["
       << valueStr(Extract->getIndexOperand()) << "];\n";
    return;
  }

  if (auto *Insert = llvm::dyn_cast<llvm::InsertElementInst>(&Inst)) {
    emitIndent(Indent);
    OS << Name << " = " << valueStr(Insert->getOperand(0)) << ";\n";
    emitIndent(Indent);
    OS << Name << "[" << valueStr(Insert->getOperand(2))
       << "] = " << valueStr(Insert->getOperand(1)) << ";\n";
    return;
  }

  if (auto *EV = llvm::dyn_cast<llvm::ExtractValueInst>(&Inst)) {
    auto *Agg = EV->getAggregateOperand();
    auto It = Analysis.IntrinsicStructNames.find(Agg);
    if (It != Analysis.IntrinsicStructNames.end())
      return;
    emitIndent(Indent);
    OS << Name << " = (" << valueStr(Agg) << ")"
       << aggregateMemberPath(Agg->getType(), EV->getIndices()) << ";\n";
    return;
  }

  if (auto *Insert = llvm::dyn_cast<llvm::InsertValueInst>(&Inst)) {
    emitIndent(Indent);
    OS << Name << " = " << valueStr(Insert->getAggregateOperand()) << ";\n";
    const llvm::Value *Member = Insert->getInsertedValueOperand();
    bool PointerSpelling = false;
    std::string Value = valueStr(Member, &PointerSpelling);
    // An integer member takes the integer an address converts to, as C
    // assigns no pointer to it (a frame address an outlined routine returns).
    if (PointerSpelling && Member->getType()->isIntegerTy())
      Value =
          "(" + typeToCLLVM(Member->getType()) + ")(uintptr_t)(" + Value + ")";
    emitIndent(Indent);
    OS << Name << aggregateMemberPath(Insert->getType(), Insert->getIndices())
       << " = " << Value << ";\n";
    return;
  }

  if (llvm::isa<llvm::PHINode>(&Inst))
    return;

  if (auto *Sel = llvm::dyn_cast<llvm::SelectInst>(&Inst)) {
    emitIndent(Indent);
    OS << Name << " = " << selectExpr(*Sel) << ";\n";
    return;
  }

  if (auto *FI = llvm::dyn_cast<llvm::FenceInst>(&Inst)) {
    emitIndent(Indent);
    // A fence that stands for a DMB prints that barrier, with its own option
    // (`dmb ishld` is `__dmb(0x9)`); the fence orders at least as much.
    std::string Fence = renderFence(Opts.TheArch, FI->getOrdering());
    const std::string Instruction = machine_instruction_text::get(*FI);
    if (llvm::StringRef Option = Instruction; Option.consume_front("dmb "))
      if (const std::optional<uint64_t> CRm = armBarrierOptionValue(Option))
        Fence = "__dmb(0x" + llvm::utohexstr(*CRm) + ");" +
                instructionComment(*FI) + "\n";
    OS << Fence;
    HasCIntrinsics = true;
    return;
  }

  if (auto *Exchange = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&Inst)) {
    auto *ValueType = Exchange->getCompareOperand()->getType();
    const auto &Layout = CurMod->getDataLayout();
    auto *PointerType = llvm::dyn_cast<llvm::PointerType>(ValueType);
    const unsigned Bits =
        ValueType->isIntegerTy() ? ValueType->getIntegerBitWidth()
        : PointerType            ? Layout.getPointerTypeSizeInBits(ValueType)
                                 : 0;
    const auto Success = Exchange->getSuccessOrdering();
    const auto Failure = Exchange->getFailureOrdering();
    // MC68020 word and long CAS use an explicitly byte-aligned type.
    const bool ByteAligned =
        !PointerType &&
        c_memory::byteAlignedCompareExchange(Opts.TheArch, Bits / 8) &&
        Exchange->getAlign().value() < Bits / 8;
    // Otherwise the builtin requires native, naturally aligned objects in
    // ordinary memory: 1, 2, 4 or 8 bytes, or 16 where C has a native 128-bit
    // integer, as on the 64-bit targets whose pair compare-exchange (CASP,
    // CMPXCHG16B) lifts to one. Atomic min/max already carries that width
    // through the same builtin. Do not discard an address space or approximate
    // a wider CAS.
    const bool NativeWidth =
        Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64 ||
        (Bits == 128 && !PointerType && Layout.getPointerSizeInBits() == 64);
    if (!NativeWidth || Exchange->getNewValOperand()->getType() != ValueType ||
        Exchange->getPointerAddressSpace() != 0 ||
        (PointerType && (PointerType->getAddressSpace() != 0 ||
                         Layout.isNonIntegralPointerType(PointerType))) ||
        (!ByteAligned && Exchange->getAlign().value() < Bits / 8) ||
        Exchange->getSyncScopeID() != llvm::SyncScope::System)
      throw std::runtime_error("unsupported LLVM C cmpxchg shape");
    // LLVM allows some failure orders that the C builtin cannot express.
    // Retain its exact pair or reject it instead of weakening an ordering.
    if (!llvm::isAtLeastOrStrongerThan(Success,
                                       llvm::AtomicOrdering::Monotonic) ||
        (Failure != llvm::AtomicOrdering::Monotonic &&
         Failure != llvm::AtomicOrdering::Acquire &&
         Failure != llvm::AtomicOrdering::SequentiallyConsistent) ||
        !llvm::isAtLeastOrStrongerThan(Success, Failure))
      throw std::runtime_error("unsupported LLVM C cmpxchg ordering pair");
    const std::string Type = typeToCLLVM(ValueType);
    const auto Expected =
        integerPointerOperandStr(Exchange->getCompareOperand());
    std::string Succeeded, Slot;
    if (SuccessOnly) {
      // A retry that only tests success needs a private expected word,
      // not an aggregate followed by a separate read of its second field.
      FoldedLocalNames.push_back(Name);
      Succeeded = getName(SuccessOnly);
      // The extract used to be its own statement. Keep that instruction
      // on the result name as well as the exchange on the whole assignment.
      if (SourceRecorder)
        if (auto Event = SourceRecorder->instruction(*SuccessOnly))
          Succeeded = SourceRecorder->begin(*Event) + Succeeded +
                      SourceRecorder->end(*Event);
      Slot = "&(" + Type + "){" + Expected + "}";
    } else {
      // On failure the builtin replaces expected with the observed old
      // value; on success expected already equals it. Both result fields
      // therefore describe this one operation even across a later observer.
      const auto Old = Name + aggregateMemberPath(Exchange->getType(), {0});
      Succeeded = Name + aggregateMemberPath(Exchange->getType(), {1});
      emitIndent(Indent);
      OS << Old << " = (" << Type << ")(" << Expected << ");\n";
      Slot = "&" + Old;
    }
    emitIndent(Indent);
    const auto Pointer = accessPointerStr(Exchange->getPointerOperand());
    OS << Succeeded << " = __atomic_compare_exchange_n(";
    if (ByteAligned)
      OS << c_memory::byteAlignedAtomicPointer(Type, Pointer,
                                               Exchange->isVolatile());
    else
      OS << "(" << Type << (Exchange->isVolatile() ? " volatile" : "") << " *)("
         << Pointer << ")";
    OS << ", " << Slot << ", (" << Type << ")("
       << integerPointerOperandStr(Exchange->getNewValOperand()) << "), "
       << (Exchange->isWeak() ? 1 : 0) << ", "
       << llvmCAtomicOrderingToken(Success) << ", "
       << llvmCAtomicOrderingToken(Failure) << ");\n";
    HasCIntrinsics = true;
    return;
  }

  if (auto *RMW = llvm::dyn_cast<llvm::AtomicRMWInst>(&Inst)) {
    emitIndent(Indent);
    if (!RMW->getType()->isVoidTy())
      OS << Name << " = ";
    OS << atomicRMWText(*RMW) << ";\n";
    return;
  }

  if (llvm::isa<llvm::UnreachableInst>(&Inst)) {
    emitIndent(Indent);
    OS << "__builtin_unreachable();\n";
    return;
  }

  emitIndent(Indent);
  OS << "/* unhandled: ";
  std::string OpName;
  llvm::raw_string_ostream RSO(OpName);
  Inst.print(RSO);
  OS << OpName << " */\n";
}

bool LLVMCWriter::writeRawMemoryCopy(llvm::Instruction &Inst, int Indent) {
  auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
  auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst);
  if ((!Load || !Load->isSimple() || Load->getPointerAddressSpace() != 0) &&
      (!Store || !Store->isSimple() || Store->getPointerAddressSpace() != 0))
    return false;
  auto *Type = Load ? Load->getType() : Store->getValueOperand()->getType();
  // Native carriers have exact C object representations. Wider _BitInt
  // carriers can contain padding: transfer the LLVM store size and byte
  // order, never the C object's representation. The x87 memory image has
  // its own exact-byte path.
  const bool WideInteger =
      Type->isIntegerTy() && Type->getIntegerBitWidth() > 128 &&
      Type->getIntegerBitWidth() <= limits::kMaxCSourceIntegerBytes * 8;
  const bool Integer = Type->isIntegerTy(8) || Type->isIntegerTy(16) ||
                       Type->isIntegerTy(32) || Type->isIntegerTy(64) ||
                       Type->isIntegerTy(128) || WideInteger;
  if (!Integer && !Type->isFloatTy() && !Type->isDoubleTy() &&
      !Type->isHalfTy() && !Type->isBFloatTy() && !Type->isPointerTy())
    return false;
  const auto &Layout = CurMod->getDataLayout();
  const auto Size = Layout.getTypeStoreSize(Type);
  const auto *Address =
      Load ? Load->getPointerOperand() : Store->getPointerOperand();
  // Proven source objects are projected before reaching this fallback.
  // LLVM alignment alone does not establish a C effective type, even for an
  // aligned inttoptr address or overlapping views of a byte array.
  if (Size.isScalable())
    return false;
  // Immutable image values have their own projection below. A folded image
  // address need not have a runtime object in the recompiled program.
  if (Load && Integer)
    if (auto VA = imageDataVA(Address))
      if (foldReadonlyScalar(*VA, Size.getFixedValue()))
        return false;
  std::string Pointer = accessPointerStr(Address);
  const std::string Image = imageDataCName(Address);
  if (!Image.empty())
    Pointer = "&" + Image;
  else if (const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(Address)) {
    // Named globals denote C objects, not addresses. An exact type match
    // permits direct access; differently typed views still copy object bytes.
    if (Global->getValueType() == Type &&
        !ExternalDataIdentifiers.count(Global)) {
      const std::string Object = globalNameStr(Global);
      emitIndent(Indent);
      if (Load)
        OS << getName(Load) << " = " << Object << ";\n";
      else
        OS << Object << " = "
           << (Integer ? integerPointerOperandStr(Store->getValueOperand())
                       : valueStr(Store->getValueOperand()))
           << ";\n";
      return true;
    }
  }
  emitIndent(Indent);
  if (WideInteger) {
    const auto Carrier = typeToCLLVM(Type);
    const auto AddressName = freshVar("wide_address");
    const auto Index = freshVar("wide_byte");
    const auto Value = Load ? getName(Load) : freshVar("wide_value");
    OS << "{ " << (Load ? "const " : "") << "uint8_t *" << AddressName << " = ("
       << (Load ? "const " : "") << "uint8_t *)(" << Pointer << ");\n";
    emitIndent(Indent + 1);
    if (Load)
      OS << Value << " = 0;\n";
    else
      OS << Carrier << " " << Value << " = "
         << integerPointerOperandStr(Store->getValueOperand()) << ";\n";
    emitIndent(Indent + 1);
    OS << "for (unsigned " << Index << " = 0; " << Index << " < "
       << Size.getFixedValue() << "; ++" << Index << ")\n";
    const std::string ByteIndex =
        Layout.isLittleEndian()
            ? Index
            : "(" + std::to_string(Size.getFixedValue() - 1) + " - " + Index +
                  ")";
    emitIndent(Indent + 2);
    if (Load)
      OS << Value << " |= (" << Carrier << ")" << AddressName << "[" << Index
         << "] << (8 * " << ByteIndex << ");\n";
    else
      OS << AddressName << "[" << Index << "] = (uint8_t)(" << Value
         << " >> (8 * " << ByteIndex << "));\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  if (UnalignedTypesWritten) {
    const auto View = PrintfLoadTypes.find(Load);
    const auto Scalar = View == PrintfLoadTypes.end() ? typeToCLLVM(Type)
                                                      : typeToC(View->second);
    if (auto Alias = c_memory::alias(Scalar, Opts.ScalarPointers);
        !Alias.empty()) {
      const auto Access = c_memory::access(
          Alias, Pointer,
          Image.empty() && llvm::isa<llvm::ConstantPointerNull>(Address));
      if (Load)
        OS << getName(Load) << " = " << Access << ";\n";
      else
        OS << Access << " = "
           << (Integer ? integerPointerOperandStr(Store->getValueOperand())
                       : valueStr(Store->getValueOperand()))
           << ";\n";
      return true;
    }
  }
  if (Load) {
    OS << c_memory::loadCopy(getName(Load), Pointer,
                             std::to_string(Size.getFixedValue()))
       << ";\n";
  } else {
    const std::string Value = freshVar("memory_value");
    OS << "{ " << typeToCLLVM(Type) << " " << Value << " = "
       << (Integer ? integerPointerOperandStr(Store->getValueOperand())
                   : valueStr(Store->getValueOperand()))
       << ";\n";
    emitIndent(Indent + 1);
    std::string CopyAddress = Pointer;
    if (const auto *ConstantAddress =
            llvm::dyn_cast<llvm::ConstantExpr>(Address);
        ConstantAddress &&
        ConstantAddress->getOpcode() == llvm::Instruction::IntToPtr) {
      // An absolute guest address names memory in the invocation environment,
      // not a host C object. Keep its integer carrier explicit: a literal
      // high-half pointer inside memcpy triggers a false zero-object bound.
      CopyAddress = freshVar("memory_address");
      OS << "uintptr_t " << CopyAddress << " = "
         << c_memory::integerOperand(Pointer) << ";\n";
      emitIndent(Indent + 1);
    }
    OS << c_memory::storeCopy(CopyAddress, Value,
                              std::to_string(Size.getFixedValue()))
       << ";\n";
    emitIndent(Indent);
    OS << "}\n";
  }
  return true;
}

void LLVMCWriter::writeGEP(llvm::GetElementPtrInst &GEP,
                           const std::string &Name, int Indent) {
  if (SyntheticFrame && GEP.getFunction() &&
      functionNeedsAnalysisOnlyEHWrap(*GEP.getFunction())) {
    bool OnlyState = !GEP.use_empty();
    for (const llvm::User *U : GEP.users()) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
      const auto *Init =
          SI ? llvm::dyn_cast<llvm::ConstantInt>(SI->getValueOperand())
             : nullptr;
      if (!SI || SI->getPointerOperand() != &GEP || !Init ||
          Init->getBitWidth() > 64 || Init->getSExtValue() != -2)
        OnlyState = false;
    }
    if (OnlyState) {
      if (const auto Peeled = peelPointerOffset(&GEP);
          Peeled && Peeled->first == SyntheticFrame)
        return;
    }
  }
  emitIndent(Indent);
  OS << Name << " = " << gepExpr(*llvm::cast<llvm::GEPOperator>(&GEP)) << ";\n";
}

/// The builtin that makes an LLVM overflow-reporting addition, subtraction
/// or multiplication: the wrapped result, and whether the exact one fits.
static const char *overflowArithmeticBuiltin(llvm::Intrinsic::ID Kind) {
  switch (Kind) {
  case llvm::Intrinsic::uadd_with_overflow:
  case llvm::Intrinsic::sadd_with_overflow:
    return "__builtin_add_overflow";
  case llvm::Intrinsic::usub_with_overflow:
  case llvm::Intrinsic::ssub_with_overflow:
    return "__builtin_sub_overflow";
  case llvm::Intrinsic::umul_with_overflow:
  case llvm::Intrinsic::smul_with_overflow:
    return "__builtin_mul_overflow";
  default:
    return nullptr;
  }
}

// LLVM can merge adjacent frame stores into llvm.memset. Recompiling
// "memset" in a freestanding kernel would introduce an out-of-line call,
// even at -O0. Only use the inline builtin for a fixed, in-bounds part of
// an automatic object. A call to the kernel's actual memset isn't an
// intrinsic and doesn't come through here.
bool LLVMCWriter::isInlineFrameFill(const llvm::CallBase &Call) const {
  const auto *Fill = llvm::dyn_cast<llvm::MemSetInst>(&Call);
  if (!Opts.Image || !Opts.Image->X86LinuxSites || !Fill || Fill->isVolatile())
    return false;
  const auto *Count = llvm::dyn_cast<llvm::ConstantInt>(Fill->getLength());
  if (!Count || Count->getBitWidth() > 64)
    return false;
  const auto &Layout = Call.getModule()->getDataLayout();
  int64_t Offset = 0;
  const auto *Slot =
      llvm::dyn_cast<llvm::AllocaInst>(llvm::GetPointerBaseWithConstantOffset(
          Fill->getRawDest(), Offset, Layout));
  if (!Slot || !Slot->isStaticAlloca() || Offset < 0)
    return false;
  const auto Size = Slot->getAllocationSize(Layout);
  return Size && !Size->isScalable() &&
         uint64_t(Offset) <= Size->getFixedValue() &&
         Count->getZExtValue() <= Size->getFixedValue() - uint64_t(Offset);
}

llvm::StringRef LLVMCWriter::memoryRoutine(const llvm::CallBase &Call) const {
  switch (Call.getIntrinsicID()) {
  case llvm::Intrinsic::memcpy:
    return "memcpy";
  case llvm::Intrinsic::memmove:
    return "memmove";
  case llvm::Intrinsic::memset:
    return isInlineFrameFill(Call) ? "__builtin_memset_inline" : "memset";
  default:
    return {};
  }
}

bool LLVMCWriter::writeIntrinsicCall(llvm::CallBase &Call, int Indent) {
  if (const auto UD0 = renderX86UD0Call(Opts.TheArch, Call)) {
    emitIndent(Indent);
    OS << *UD0 << ";\n";
    return true;
  }
  if (const auto BitTest = classifyX86BitTestNative(Call, Opts.TheArch)) {
    emitIndent(Indent);
    OS << renderX86BitTestCall(
        *BitTest,
        {valueStr(Call.getArgOperand(0)), valueStr(Call.getArgOperand(1))},
        valueFeedsPrintedUse(&Call) ? getName(&Call) : "",
        {freshVar("bit_base"), freshVar("bit_index"), freshVar("bit_carry")});
    return true;
  }
  if (const auto Divide = classifyX86DivRemNative(Call, Opts.TheArch)) {
    emitIndent(Indent);
    OS << renderX86DivRemCall(
        *Divide,
        {valueStr(Call.getArgOperand(0)), valueStr(Call.getArgOperand(1)),
         valueStr(Call.getArgOperand(2))},
        valueFeedsPrintedUse(&Call) ? getName(&Call) : "",
        {freshVar("divide_quotient"), freshVar("divide_remainder"),
         freshVar("divide_divisor"), freshVar("divide_ax")});
    return true;
  }
  const llvm::Function *Callee = Call.getCalledFunction();
  if (!Callee)
    return false;
  if (Callee->getName() == "llvm.x86.hle.context") {
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    emitIndent(Indent);
    OS << renderX86HleNativeCall(Opts.TheArch, Call, !Call.use_empty(),
                                 Arguments);
    return true;
  }
  if (Callee->getName() == "llvm.x86.rsm.context" ||
      Callee->getName() == "llvm.x86.enclu.transfer.at.context" ||
      Callee->getName() == "llvm.x86.vmrun.context" ||
      Callee->getName() == "llvm.x86.hyperv.call" ||
      isX86KvmHypercallNativeName(Callee->getName()) ||
      isX86SnpNativeName(Callee->getName())) {
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool ResultLive =
        !Call.getType()->isVoidTy() && valueFeedsPrintedUse(&Call);
    const auto Code = renderX86VirtualizationNativeCall(
        Opts.TheArch, Call, ResultLive ? getName(&Call) : "", ResultLive,
        Arguments);
    if (!Code)
      throw std::invalid_argument(
          "native virtualization context has an unsupported source contract");
    emitIndent(Indent);
    OS << *Code;
    return true;
  }
  if (const auto *State = classifyX87NativeState(Call, Opts.TheArch)) {
    emitIndent(Indent);
    OS << renderX87NativeState(
        *State, State->HasPointer ? valueStr(Call.getArgOperand(0)) : "",
        State->ReturnsStatus && valueFeedsPrintedUse(&Call) ? getName(&Call)
                                                            : "");
    return true;
  }
  if (!Callee->isIntrinsic())
    return false;

  if (Callee->getName() == "llvm.x86.rdtscp") {
    const bool Live = valueFeedsPrintedUse(&Call);
    const auto Timestamp = renderX86TimestampCall(
        Opts.TheArch, Call, Live ? getName(&Call) : "", Live);
    emitIndent(Indent);
    OS << Timestamp->Code;
    return true;
  }

  if (x86FourSourceNativeName(Callee->getName())) {
    const auto *I = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!I)
      throw std::invalid_argument(X86FourSourceMalformed);
    std::vector<std::string> Args;
    for (const auto &V : Call.args())
      Args.push_back(valueStr(V.get()));
    const bool Live =
        !Call.getType()->isVoidTy() && valueFeedsPrintedUse(&Call);
    emitIndent(Indent);
    OS << *renderX86FourSourceCall(Opts.TheArch, *I, Args,
                                   Live ? getName(&Call) : "", Live,
                                   typeToCLLVM(Call.getType()));
    return true;
  }
  if (x86CompactNativeName(Callee->getName())) {
    const auto *I = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!I)
      throw std::invalid_argument(X86CompactMalformed);
    std::vector<std::string> Args;
    for (const auto &V : Call.args())
      Args.push_back(valueStr(V.get()));
    const bool Live =
        !Call.getType()->isVoidTy() && valueFeedsPrintedUse(&Call);
    emitIndent(Indent);
    OS << *renderX86CompactCall(Opts.TheArch, *I, Args,
                                Live ? getName(&Call) : "", Live,
                                typeToCLLVM(Call.getType()));
    return true;
  }
  if (x86APXAtomicName(Callee->getName().str())) {
    const auto *Instruction = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!Instruction)
      throw std::invalid_argument(
          "APX native intrinsic requires a direct call");
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool Live = valueFeedsPrintedUse(&Call);
    emitIndent(Indent);
    OS << *renderX86APXAtomicCall(Opts.TheArch, *Instruction,
                                  Live ? getName(&Call) : "", Live, Arguments);
    return true;
  }

  if (Callee->getName().starts_with("llvm.x86.rep.")) {
    const auto *Instruction = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!Instruction)
      throw std::invalid_argument(
          "REP native intrinsic requires a direct call");
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool ResultLive = valueFeedsPrintedUse(&Call);
    const auto Code = renderX86RepCall(Opts.TheArch, *Instruction,
                                       ResultLive ? getName(&Call) : "",
                                       ResultLive, Arguments);
    if (!Code)
      throw std::invalid_argument("invalid REP native intrinsic");
    emitIndent(Indent);
    OS << *Code;
    return true;
  }

  if ((Callee->getName().starts_with("llvm.x86.enclu.bounded.state") ||
       Callee->getName().starts_with("llvm.x86.getsec.bounded.state"))) {
    const auto *Instruction = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!Instruction)
      throw std::invalid_argument(
          "bounded leaf native intrinsic requires a direct call");
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool ResultLive = valueFeedsPrintedUse(&Call);
    const auto Code = renderX86BoundedLeafCall(Opts.TheArch, *Instruction,
                                               ResultLive ? getName(&Call) : "",
                                               ResultLive, Arguments);
    if (!Code)
      throw std::invalid_argument("invalid bounded leaf native intrinsic");
    emitIndent(Indent);
    OS << *Code;
    return true;
  }

  if (isX86SgxNativeName(Callee->getName().str())) {
    const auto *Instruction = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!Instruction)
      throw std::invalid_argument(
          "SGX native intrinsic requires a direct call");
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool ResultLive = valueFeedsPrintedUse(&Call);
    const auto Code = renderX86SgxCall(Opts.TheArch, *Instruction,
                                       ResultLive ? getName(&Call) : "",
                                       ResultLive, Arguments);
    if (!Code)
      throw std::invalid_argument("invalid SGX native intrinsic");
    emitIndent(Indent);
    OS << *Code;
    return true;
  }

  if (x86AmxNativeDescriptor(Callee->getName())) {
    const auto *Instruction = llvm::dyn_cast<llvm::CallInst>(&Call);
    if (!Instruction)
      throw std::invalid_argument(
          "AMX native intrinsic requires a direct call");
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool ResultLive =
        !Call.getType()->isVoidTy() && valueFeedsPrintedUse(&Call);
    const auto Code = renderX86AmxCall(Opts.TheArch, *Instruction, Arguments,
                                       ResultLive ? getName(&Call) : "",
                                       ResultLive, typeToCLLVM(Call.getType()));
    if (!Code)
      throw std::invalid_argument("invalid AMX native intrinsic");
    emitIndent(Indent);
    OS << *Code;
    return true;
  }

  if (isX86BoundNativeName(Callee->getName())) {
    const auto P = x86BoundCallPlan(Opts.TheArch, Call);
    emitIndent(Indent);
    OS << renderX86Bound(*P, valueStr(Call.getArgOperand(0)),
                         valueStr(Call.getArgOperand(1)))
       << ";\n";
    return true;
  }
  if (x86FlagsNative(Callee->getName()) ||
      isX86VirtualizationNativeName(Callee->getName()) ||
      isX86SystemStateNativeName(Callee->getName()) ||
      isX86SystemRegisterNativeName(Callee->getName()) ||
      isX86ScalarSystemNativeName(Callee->getName()) ||
      isX86SegmentMoveNativeName(Callee->getName()) ||
      isX86DescriptorStateNativeName(Callee->getName())) {
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const bool ResultLive =
        !Call.getType()->isVoidTy() && valueFeedsPrintedUse(&Call);
    if (const auto Code = renderX86FlagsCall(Opts.TheArch, Call,
                                             ResultLive ? getName(&Call) : "",
                                             ResultLive, Arguments)) {
      emitIndent(Indent);
      OS << Code->Code;
      return true;
    }
    if (const auto Code = renderX86SegmentMoveCall(
            Opts.TheArch, Call, ResultLive ? getName(&Call) : "", ResultLive,
            Arguments)) {
      emitIndent(Indent);
      OS << *Code;
      return true;
    }
    if (const auto Code = renderX86DescriptorStateCall(
            Opts.TheArch, Opts.Format, Call, ResultLive ? getName(&Call) : "",
            ResultLive, Arguments)) {
      emitIndent(Indent);
      OS << Code->Code;
      return true;
    }
    if (const auto Code = renderX86ScalarSystemCall(
            Opts.TheArch, Opts.Format, Call, ResultLive ? getName(&Call) : "",
            ResultLive, Arguments)) {
      emitIndent(Indent);
      OS << Code->Code;
      return true;
    }
    if (const auto Code = renderX86SystemRegisterCall(
            Opts.TheArch, Opts.Format, Call, ResultLive ? getName(&Call) : "",
            ResultLive, Arguments)) {
      emitIndent(Indent);
      OS << Code->Code;
      return true;
    }
    if (const auto Code = renderX86VirtualizationNativeCall(
            Opts.TheArch, Call, ResultLive ? getName(&Call) : "", ResultLive,
            Arguments)) {
      emitIndent(Indent);
      OS << *Code;
      return true;
    }
    if (const auto Code = renderX86SystemStateNativeCall(
            Opts.TheArch, Call, ResultLive ? getName(&Call) : "", ResultLive,
            Arguments)) {
      emitIndent(Indent);
      OS << *Code;
      return true;
    }
  }

  auto IID = Callee->getIntrinsicID();
  // LLVM carries the requested state bitmap as (EDX, EAX), in that
  // order. Keep it on the single hardware snapshot, not a second access.
  const bool MaskedSnapshot = IID == llvm::Intrinsic::x86_xsave ||
                              IID == llvm::Intrinsic::x86_xsave64 ||
                              IID == llvm::Intrinsic::x86_xsavec ||
                              IID == llvm::Intrinsic::x86_xsavec64 ||
                              IID == llvm::Intrinsic::x86_xsaveopt ||
                              IID == llvm::Intrinsic::x86_xsaveopt64 ||
                              IID == llvm::Intrinsic::x86_xsaves ||
                              IID == llvm::Intrinsic::x86_xsaves64 ||
                              IID == llvm::Intrinsic::x86_xrstor ||
                              IID == llvm::Intrinsic::x86_xrstor64 ||
                              IID == llvm::Intrinsic::x86_xrstors ||
                              IID == llvm::Intrinsic::x86_xrstors64;
  if (MaskedSnapshot || IID == llvm::Intrinsic::x86_fxsave ||
      IID == llvm::Intrinsic::x86_fxsave64 ||
      IID == llvm::Intrinsic::x86_fxrstor ||
      IID == llvm::Intrinsic::x86_fxrstor64) {
    // Only the closed set of non-overloaded intrinsic IDs above has a
    // suffix equal to the assembler mnemonic.
    const auto Mnemonic = llvm::Intrinsic::getName(IID).drop_front(
        llvm::StringRef("llvm.x86.").size());
    if ((Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64) ||
        Call.arg_size() != (MaskedSnapshot ? 3u : 1u) ||
        !Call.getType()->isVoidTy() ||
        !Call.getArgOperand(0)->getType()->isPointerTy() ||
        Call.getArgOperand(0)->getType()->getPointerAddressSpace() != 0 ||
        (MaskedSnapshot &&
         (!Call.getArgOperand(1)->getType()->isIntegerTy(32) ||
          !Call.getArgOperand(2)->getType()->isIntegerTy(32))) ||
        (Mnemonic.ends_with("64") && Opts.TheArch != Arch::X64))
      throw std::runtime_error("invalid x86 FP snapshot C contract");
    const bool Restore = Mnemonic.contains("rstor");
    emitIndent(Indent);
    OS << "__asm__ volatile(\"" << Mnemonic << " (%0)\" :: \"r\"((uintptr_t)("
       << valueStr(Call.getArgOperand(0)) << "))";
    if (MaskedSnapshot)
      OS << ", \"a\"((uint32_t)(" << valueStr(Call.getArgOperand(2))
         << ")), \"d\"((uint32_t)(" << valueStr(Call.getArgOperand(1)) << "))";
    OS << " : \"memory\"";
    if (Restore) {
      OS << ", \"st\", \"st(1)\", \"st(2)\", \"st(3)\", \"st(4)\", \"st(5)\", "
            "\"st(6)\", \"st(7)\"";
      for (unsigned I = 0; I < (Opts.TheArch == Arch::X64 ? 16U : 8U); ++I)
        OS << ", \"xmm" << I << "\"";
    }
    OS << ");\n";
    return true;
  }
  if (const char *Builtin = overflowArithmeticBuiltin(IID)) {
    const auto *Result = llvm::dyn_cast<llvm::StructType>(Call.getType());
    const auto *Integer =
        Result && Result->getNumElements() == 2
            ? llvm::dyn_cast<llvm::IntegerType>(Result->getElementType(0))
            : nullptr;
    const unsigned Bits = Integer ? Integer->getBitWidth() : 0;
    if (!llvm::isa<llvm::CallInst>(Call) || Call.arg_size() != 2 ||
        (Bits != 8 && Bits != 16 && Bits != 32 && Bits != 64) ||
        !Result->getElementType(1)->isIntegerTy(1) ||
        Call.getArgOperand(0)->getType() != Integer ||
        Call.getArgOperand(1)->getType() != Integer)
      throw std::runtime_error("unsupported LLVM overflow arithmetic shape");
    if (Call.use_empty())
      return true;
    const bool Signed = IID == llvm::Intrinsic::sadd_with_overflow ||
                        IID == llvm::Intrinsic::ssub_with_overflow ||
                        IID == llvm::Intrinsic::smul_with_overflow;
    // The builtin computes the exact result of its operands' own C values and
    // reports whether the result's type holds it: each operand and the result
    // have exactly the LLVM width and signedness here, whatever C's integer
    // promotions made of the operand text.
    const std::string Carrier = "uint" + std::to_string(Bits) + "_t";
    const std::string Type =
        Signed ? "int" + std::to_string(Bits) + "_t" : Carrier;
    auto Operand = [&](unsigned Index) {
      const std::string Text =
          "(" + Carrier + ")(" + valueStr(Call.getArgOperand(Index)) + ")";
      return Signed ? "(" + Type + ")" + Text : Text;
    };
    const std::string Exact = freshVar("overflow_result");
    const std::string Name = getName(&Call);
    emitIndent(Indent);
    OS << "{ " << Type << " " << Exact << ";\n";
    emitIndent(Indent + 1);
    OS << Name << ".field_1 = " << Builtin << "(" << Operand(0) << ", "
       << Operand(1) << ", &" << Exact << ");\n";
    emitIndent(Indent + 1);
    OS << Name << ".field_0 = (" << Carrier << ")" << Exact << ";\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  if (IID == llvm::Intrinsic::abs && Call.getType()->isIntegerTy() &&
      Call.getType()->getIntegerBitWidth() <= 64) {
    const unsigned Bits = Call.getType()->getIntegerBitWidth();
    const std::string Source = freshVar("abs_bits");
    emitIndent(Indent);
    OS << "{ uint64_t " << Source << " = (uint64_t)("
       << valueStr(Call.getArgOperand(0)) << ")";
    if (Bits < 64)
      OS << " & UINT64_C(" << ((uint64_t(1) << Bits) - 1) << ")";
    OS << ";\n";
    emitIndent(Indent + 1);
    // Unsigned subtraction also handles the signed minimum when
    // is_int_min_poison is false. With true that input is poison, so this is a
    // valid refinement.
    OS << getName(&Call) << " = ((" << Source << " & UINT64_C("
       << (uint64_t(1) << (Bits - 1)) << ")) ? UINT64_C(0) - " << Source
       << " : " << Source << ")";
    if (Bits < 64)
      OS << " & UINT64_C(" << ((uint64_t(1) << Bits) - 1) << ")";
    OS << ";\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  if ((IID == llvm::Intrinsic::ctpop || IID == llvm::Intrinsic::ctlz ||
       IID == llvm::Intrinsic::cttz) &&
      Call.getType()->isIntegerTy() &&
      Call.getType()->getIntegerBitWidth() <= 64) {
    const unsigned Bits = Call.getType()->getIntegerBitWidth();
    const std::string Source = freshVar("count_bits");
    emitIndent(Indent);
    OS << "{ uint64_t " << Source << " = (uint64_t)("
       << valueStr(Call.getArgOperand(0)) << ")";
    if (Bits < 64)
      OS << " & UINT64_C(" << ((uint64_t(1) << Bits) - 1) << ")";
    OS << ";\n";
    emitIndent(Indent + 1);
    OS << getName(&Call) << " = ";
    if (IID != llvm::Intrinsic::ctpop)
      OS << Source << " == 0 ? " << Bits << " : ";
    OS << (IID == llvm::Intrinsic::ctpop  ? "__builtin_popcountll("
           : IID == llvm::Intrinsic::ctlz ? "__builtin_clzll("
                                          : "__builtin_ctzll(")
       << Source << ")";
    if (IID == llvm::Intrinsic::ctlz && Bits < 64)
      OS << " - " << 64 - Bits;
    OS << ";\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  if (IID == llvm::Intrinsic::ptrauth_sign_generic) {
    if (Opts.TheArch != Arch::AArch64)
      throw std::runtime_error(kAArch64PAuthRequiresAArch64);
    if (Call.arg_size() != 2 || !Call.getType()->isIntegerTy(64) ||
        !Call.getArgOperand(0)->getType()->isIntegerTy(64) ||
        !Call.getArgOperand(1)->getType()->isIntegerTy(64))
      throw std::runtime_error(kAArch64PAuthMalformedOperation);
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << getName(&Call) << " = ";
    OS << aarch64PAuthGenericSignC(valueStr(Call.getArgOperand(0)),
                                   valueStr(Call.getArgOperand(1)))
       << ";\n";
    return true;
  }
  if (IID == llvm::Intrinsic::ptrauth_strip) {
    if (Opts.TheArch != Arch::AArch64)
      throw std::runtime_error(kAArch64PAuthRequiresAArch64);
    const auto *Key =
        Call.arg_size() == 2
            ? llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(1))
            : nullptr;
    if (!Key || Key->getZExtValue() > kAArch64PAuthKeyDB ||
        !Call.getType()->isIntegerTy(kAArch64PAuthPointerBytes * CHAR_BIT) ||
        Call.getArgOperand(0)->getType() != Call.getType())
      throw std::runtime_error(kAArch64PAuthMalformedOperation);
    const auto Operation = aarch64PAuthOperation(
        aarch64PAuthCodeKeyIsValid(Key->getZExtValue()) ? Intrinsic::Xpaci
                                                        : Intrinsic::Xpacd);
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << getName(&Call) << " = ";
    OS << aarch64PAuthMachineC(*Operation, valueStr(Call.getArgOperand(0)))
       << ";\n";
    return true;
  }
  if (IID == llvm::Intrinsic::ptrauth_auth) {
    if (Opts.TheArch != Arch::AArch64 || Call.arg_size() != 3)
      throw std::runtime_error(kAArch64PAuthRequiresAArch64);
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << getName(&Call) << " = ";
    OS << aarch64PAuthAuthenticateC(valueStr(Call.getArgOperand(0)),
                                    valueStr(Call.getArgOperand(1)),
                                    valueStr(Call.getArgOperand(2)))
       << ";\n";
    return true;
  }
  if (const char *Name = llvmX86SHA256CName(Call)) {
    if (!isNativeVectorIntrinsic(Call, Opts.TheArch))
      throw std::runtime_error("SHA-256 requires an x86 C projection");
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << getName(&Call) << " = (" << typeToCLLVM(Call.getType()) << ")";
    OS << Name << "(";
    for (unsigned I = 0; I < Call.arg_size(); ++I) {
      if (I)
        OS << ", ";
      OS << "(__m128i)(" << valueStr(Call.getArgOperand(I)) << ")";
    }
    OS << ");\n";
    return true;
  }
  if (const auto Native = nativeVectorCall(Call, Opts.TheArch)) {
    emitIndent(Indent);
    if (Native->Operands.empty()) {
      // LLVM integer lanes are signless. A bit cast preserves their bits in
      // both GCC and XL AltiVec dialects when the builtin needs signed lanes.
      const auto SignedType =
          Native->SignedLaneBytes
              ? typeToC(ppc::vmxVectorType(Native->SignedLaneBytes, true))
              : std::string{};
      const bool CastResult = !SignedType.empty() && !Call.use_empty();
      if (!Call.use_empty())
        OS << getName(&Call) << " = ";
      if (CastResult)
        OS << "__builtin_bit_cast(" << typeToCLLVM(Call.getType()) << ", ";
      OS << Native->Name << "(";
      llvm::interleaveComma(Call.args(), OS, [&](const llvm::Use &Arg) {
        if (SignedType.empty())
          OS << valueStr(Arg.get());
        else
          OS << "__builtin_bit_cast(" << SignedType << ", "
             << bitCastSourceStr(Arg.get()) << ")";
      });
      OS << (CastResult ? "));\n" : ");\n");
      return true;
    }
    if (!Call.use_empty())
      OS << getName(&Call) << " = (" << typeToCLLVM(Call.getType()) << ")";
    if (Native->ResultThrough)
      OS << Native->ResultThrough << "(";
    OS << Native->Name << "(";
    bool First = true;
    for (const auto &Operand : Native->Operands) {
      if (!First)
        OS << ", ";
      First = false;
      if (Operand.Type.empty())
        OS << Operand.Immediate;
      else
        OS << "(" << Operand.Type << ")("
           << valueStr(Call.getArgOperand(Operand.Argument)) << ")";
    }
    OS << (Native->ResultThrough ? "));\n" : ");\n");
    return true;
  }
  if (IID == llvm::Intrinsic::aarch64_neon_bfmmla) {
    if (!isNativeVectorIntrinsic(Call, Opts.TheArch))
      throw std::runtime_error("BFMMLA requires an AArch64 C projection");
    emitIndent(Indent);
    OS << getName(&Call) << " = vbfmmlaq_f32("
       << valueStr(Call.getArgOperand(0)) << ", "
       << valueStr(Call.getArgOperand(1)) << ", "
       << valueStr(Call.getArgOperand(2)) << ");\n";
    return true;
  }
  if (const auto Helper = llvmX87PrecisionConversion(Call, Opts.TheArch)) {
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << getName(&Call) << " = ";
    OS << x87CHelperName(*Helper) << "(" << valueStr(Call.getArgOperand(0))
       << ");\n";
    return true;
  }
  if (IID == llvm::Intrinsic::experimental_constrained_sitofp &&
      Call.getType()->isX86_FP80Ty()) {
    if (Call.arg_size() != 3)
      throw std::runtime_error("invalid constrained x87 integer conversion");
    const auto *Input = dynamicIntegerOperand(Call);
    if (!Input || (Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64))
      throw std::runtime_error(
          "unsupported constrained x87 integer conversion");
    const unsigned Bits = Input->getType()->getIntegerBitWidth();
    const std::string IntegerType = "int" + std::to_string(Bits) + "_t";
    const std::string Source = freshVar("x87_integer");
    emitIndent(Indent);
    OS << "{ " << IntegerType << " " << Source << " = (" << IntegerType << ")("
       << valueStr(Input) << ");\n";
    emitIndent(Indent + 1);
    OS << "__asm__ volatile(\"" << (Bits == 32 ? "fildl" : "fildq")
       << " %1\" : \"=t\"(" << getName(&Call) << ") : \"m\"(" << Source
       << "));\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  // An integer converted to a float of C's as the rounding mode the program
  // runs in says: C's own conversion, which rounds as the current mode does.
  // x86's CVTSI2SD of a function that leaves its environment alone is one.
  if ((IID == llvm::Intrinsic::experimental_constrained_sitofp ||
       IID == llvm::Intrinsic::experimental_constrained_uitofp) &&
      (Call.getType()->isFloatTy() || Call.getType()->isDoubleTy())) {
    const auto *Input = dynamicIntegerOperand(Call);
    if (!Input)
      throw std::runtime_error("unsupported constrained integer conversion");
    const bool Signed = IID == llvm::Intrinsic::experimental_constrained_sitofp;
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << getName(&Call) << " = ";
    OS << "(" << (Call.getType()->isFloatTy() ? "float" : "double") << ")("
       << (Signed ? "int" : "uint") << Input->getType()->getIntegerBitWidth()
       << "_t)(" << valueStr(Input) << ");\n";
    return true;
  }
  if (IID == llvm::Intrinsic::sqrt && Call.getType()->isX86_FP80Ty()) {
    if (Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64)
      throw std::runtime_error("x87 square root requires an x86 C projection");
    emitIndent(Indent);
    OS << "__asm__ volatile(\"fsqrt\" : \"=t\"(" << getName(&Call)
       << ") : \"0\"(" << valueStr(Call.getArgOperand(0)) << "));\n";
    return true;
  }
  if (IID == llvm::Intrinsic::fptosi_sat &&
      Call.getArgOperand(0)->getType()->isX86_FP80Ty()) {
    if (!Call.getType()->isIntegerTy(32) && !Call.getType()->isIntegerTy(64))
      throw std::runtime_error("unsupported saturating x87 integer width");
    const unsigned Bits = Call.getType()->getIntegerBitWidth();
    const std::string Source = freshVar("fp_source");
    const std::string Bound = "0x1p" + std::to_string(Bits - 1) + "L";
    const std::string Suffix = Bits == 64 ? "ULL" : "U";
    const std::string Minimum =
        "0x" + llvm::toString(llvm::APInt::getSignedMinValue(Bits), 16, false) +
        Suffix;
    const std::string Maximum =
        "0x" + llvm::toString(llvm::APInt::getSignedMaxValue(Bits), 16, false) +
        Suffix;
    const std::string Name = getName(&Call);
    emitIndent(Indent);
    OS << "{ long double " << Source << " = " << valueStr(Call.getArgOperand(0))
       << ";\n";
    emitIndent(Indent + 1);
    OS << Name << " = __builtin_isnan(" << Source << ") ? 0 : " << Source
       << " >= " << Bound << " ? " << Maximum << " : " << Source << " < -"
       << Bound << " ? " << Minimum << " : (" << typeToCLLVM(Call.getType())
       << ")(int" << Bits << "_t)" << Source << ";\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  // A frame escape states nothing C does. A recovery names storage of
  // another function's frame, which C reaches only through a pointer
  // (projectX86RegistrationFrames): it is no statement to drop.
  if (IID == llvm::Intrinsic::sideeffect || IID == llvm::Intrinsic::donothing ||
      IID == llvm::Intrinsic::seh_try_begin ||
      IID == llvm::Intrinsic::seh_try_end ||
      IID == llvm::Intrinsic::localescape)
    return true;
  if (IID == llvm::Intrinsic::returnaddress ||
      IID == llvm::Intrinsic::frameaddress) {
    const auto *Depth =
        Call.arg_size() == 1
            ? llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(0))
            : nullptr;
    // Depth one reads back the frame pointer the function was entered with,
    // which the frame its use gives the function saves (MedLLVMEmitter).
    const bool SavedFrame = Opts.TheArch == Arch::AArch64 ||
                            Opts.TheArch == Arch::X86 ||
                            Opts.TheArch == Arch::X64;
    if (!Depth || (!Depth->isZero() &&
                   !(SavedFrame && IID == llvm::Intrinsic::frameaddress &&
                     Depth->isOne())))
      throw std::runtime_error("unsupported frame/return-address depth");
    emitIndent(Indent);
    OS << getName(&Call) << " = "
       << (IID == llvm::Intrinsic::returnaddress ? "__builtin_return_address"
                                                 : "__builtin_frame_address")
       << "(" << Depth->getZExtValue() << ");\n";
    return true;
  }
  if (IID == llvm::Intrinsic::addressofreturnaddress) {
    if ((Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64) ||
        !Call.getType()->isPointerTy() || Call.arg_size() != 0 ||
        Call.getType()->getPointerAddressSpace() != 0)
      throw std::invalid_argument("unsupported return-slot address intrinsic");
    emitIndent(Indent);
    OS << getName(&Call) << " = "
       << renderX86ReturnSlotAddress(freshVar("llvm_return_slot")) << ";\n";
    return true;
  }
  if (IID == llvm::Intrinsic::localaddress ||
      IID == llvm::Intrinsic::sponentry) {
    if (IID == llvm::Intrinsic::localaddress && !SEHParentFrameName.empty()) {
      emitIndent(Indent);
      OS << getName(&Call) << " = " << SEHParentFrameName << ";\n";
      return true;
    }
    // Both addresses depend on the target's frame lowering. Let Clang lower
    // the same intrinsic when compiling the generated C.
    const std::string IntrinsicName = freshVar(
        (IID == llvm::Intrinsic::sponentry ? kEntrySPName : kLocalAddressName)
            .str());
    emitIndent(Indent);
    OS << llvm::formatv(kStackIntrinsicDecl.data(), IntrinsicName,
                        Callee->getName());
    emitIndent(Indent);
    OS << getName(&Call) << " = " << IntrinsicName << "();\n";
    return true;
  }
  if (IID == llvm::Intrinsic::eh_exceptioncode) {
    if (!Call.getType()->isVoidTy()) {
      emitIndent(Indent);
      OS << getName(&Call) << " = GetExceptionCode();\n";
    }
    return true;
  }
  if (const auto Routine = memoryRoutine(Call); !Routine.empty()) {
    emitIndent(Indent);
    // Spelling the destination can materialize the containing frame
    // member on its first use. Record that slot, not an earlier guess.
    const auto Destination = valueStr(Call.getArgOperand(0));
    // The two C spellings of a real call and of a synthesized fill can
    // be identical. Only the intrinsic can supply reading-view evidence.
    std::optional<size_t> Zero;
    if (Routine == "memset" && SourceRecorder && FunctionEntry && FrameRecord &&
        !IndirectFrameRecord && SyntheticFrame) {
      const auto &Fill = llvm::cast<llvm::MemSetInst>(Call);
      const auto *Length = llvm::dyn_cast<llvm::ConstantInt>(Fill.getLength());
      const auto *Value = llvm::dyn_cast<llvm::ConstantInt>(Fill.getValue());
      if (!Fill.isVolatile() && Value && Value->isZero() && Length &&
          !Length->isZero() && Length->getBitWidth() <= 64) {
        int64_t At = 0;
        const auto *Base = llvm::GetPointerBaseWithConstantOffset(
            Fill.getRawDest(), At, Call.getModule()->getDataLayout());
        const auto Begin = frameRecordBegin();
        const auto End =
            FrameRecordBounds ? FrameRecordBounds->second : frameBytesFrom(0);
        const auto Bytes = Length->getZExtValue();
        if (Base == SyntheticFrame && At >= 0 && uint64_t(At) >= Begin &&
            uint64_t(At) < End && Bytes <= End - At &&
            Bytes <= frameBytesFrom(At)) {
          CSourceFrameZero Proof{
              *FunctionEntry, {}, End - Begin, At - Begin, Bytes};
          if (const auto After = FrameSlots.upper_bound(At);
              After != FrameSlots.begin()) {
            const auto &[Start, Slot] = *std::prev(After);
            const auto &T = Slot.MemberType;
            if (Start >= Begin && T && T->Kind == NdTypeKind::Struct &&
                !T->IsUnion && !T->SourceName.empty() && !Slot.Name.empty() &&
                T->Size <= End - Start &&
                uint64_t(At) - Start + Bytes <= T->Size)
              Proof.Owner = CSourceFrameZero::Subrecord{
                  Slot.Name, T->SourceName, Start - Begin, T->Size};
          }
          Zero = SourceRecorder->frameZero(std::move(Proof));
        }
      }
    }
    if (Zero)
      OS << SourceRecorder->begin(*Zero);
    OS << Routine << "(" << Destination << ", "
       << valueStr(Call.getArgOperand(1)) << ", "
       << valueStr(Call.getArgOperand(2)) << ");";
    if (Zero)
      OS << SourceRecorder->end(*Zero);
    OS << "\n";
    return true;
  }
  if ((Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) &&
      Opts.Format == BinaryFormat::ELF &&
      (IID == llvm::Intrinsic::vastart || IID == llvm::Intrinsic::vaend)) {
    const auto *Owner = Call.getFunction();
    if (!Owner->isVarArg() || Owner->arg_empty() || Call.arg_size() != 1 ||
        !Call.getArgOperand(0)->getType()->isPointerTy())
      throw std::invalid_argument("invalid x86 va_list lifetime");
    emitIndent(Indent);
    OS << x86_linux::vaListC(
              valueStr(Call.getArgOperand(0)),
              IID == llvm::Intrinsic::vastart
                  ? valueStr(Owner->getArg(Owner->arg_size() - 1))
                  : "")
       << ";\n";
    return true;
  }
  if (IID == llvm::Intrinsic::lifetime_start ||
      IID == llvm::Intrinsic::lifetime_end)
    return true;
  std::optional<uint64_t> BreakCode;
  if (IID == llvm::Intrinsic::aarch64_break) {
    const auto *Imm = llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(0));
    if (Opts.TheArch != Arch::AArch64 || !Imm)
      throw std::invalid_argument("AArch64 BRK requires an imm16");
    BreakCode = Imm->getZExtValue();
  } else if (Opts.TheArch == Arch::AArch64 &&
             (IID == llvm::Intrinsic::trap ||
              IID == llvm::Intrinsic::debugtrap)) {
    // Older lifted IR carried the payload only on a generic trap. Parse the
    // immediate before using it in assembly. Synthetic failure sites keep
    // their own reason and address.
    const std::string Text = machine_instruction_text::get(Call);
    if (IID == llvm::Intrinsic::trap && !llvm_control_flow_failure::get(Call) &&
        Text == intrinsicInstructionText(Intrinsic::Udf_A64,
                                         kAArch64LegacyBugWord)) {
      if (!AfterCxxThrow) {
        emitIndent(Indent);
        OS << aarch64LegacyBugC() << ";\n";
      }
      return true;
    }
    llvm::StringRef Operand(Text);
    if (Operand.consume_front("brk #") &&
        !llvm_control_flow_failure::get(Call)) {
      uint16_t Code;
      if (Operand.getAsInteger(0, Code))
        throw std::invalid_argument("AArch64 BRK requires an imm16");
      BreakCode = Code;
    }
  }
  if (BreakCode) {
    if (!AfterCxxThrow) {
      emitIndent(Indent);
      OS << arm64BreakAtEntryC(Img, FunctionEntry.value_or(0), *BreakCode,
                               false)
         << ";\n";
      if (IID != llvm::Intrinsic::debugtrap &&
          !llvm::isa_and_nonnull<llvm::UnreachableInst>(Call.getNextNode())) {
        emitIndent(Indent);
        OS << "__builtin_unreachable();\n";
      }
    }
    return true;
  }
  if (IID == llvm::Intrinsic::debugtrap) {
    if (AfterCxxThrow)
      return true;
    emitIndent(Indent);
    const std::string Text = renderDebugBreak(Opts.TheArch, Opts.Format);
    OS << llvm::StringRef(Text).rtrim("\n") << instructionComment(Call) << "\n";
    AfterCxxThrow = false;
    return true;
  }
  if (IID == llvm::Intrinsic::trap) {
    if (AfterCxxThrow)
      return true;
    emitIndent(Indent);
    OS << "__builtin_trap();";
    if (const auto Site = llvm_control_flow_failure::get(Call)) {
      if (Site->ResumeAt)
        OS << " /* 0x" << llvm::utohexstr(Site->Address) << " resumes at 0x"
           << llvm::utohexstr(*Site->ResumeAt) << ", outside this function */";
      else
        OS << " /* "
           << (Site->Why == llvm_control_flow_failure::Reason::IndirectTargets
                   ? "indirect targets not proved"
                   : "jump-table default outside proved cases")
           << " at 0x" << llvm::utohexstr(Site->Address) << " */";
    } else
      // Preserve the listing for other machine traps with an encoded operand.
      OS << instructionComment(Call);
    OS << "\n";
    AfterCxxThrow = false;
    return true;
  }
  if (IID == llvm::Intrinsic::prefetch) {
    emitIndent(Indent);
    OS << "__builtin_prefetch((void*)" << valueStr(Call.getArgOperand(0))
       << ");\n";
    return true;
  }
  if (IID == llvm::Intrinsic::aarch64_clrex) {
    emitIndent(Indent);
    OS << "__builtin_arm_clrex();\n";
    HasCIntrinsics = true;
    return true;
  }
  if (IID == llvm::Intrinsic::aarch64_stg ||
      IID == llvm::Intrinsic::aarch64_ldg ||
      IID == llvm::Intrinsic::aarch64_irg) {
    if (Opts.TheArch != Arch::AArch64 || Call.arg_size() != 2)
      throw std::invalid_argument(aarch64_mte::BadAccess);
    const auto Id = IID == llvm::Intrinsic::aarch64_irg   ? Intrinsic::Irg
                    : IID == llvm::Intrinsic::aarch64_ldg ? Intrinsic::Ldg
                                                          : Intrinsic::Stg;
    const auto Value = aarch64MemoryTagC(
        Id, {valueStr(Call.getArgOperand(0)), valueStr(Call.getArgOperand(1))});
    emitIndent(Indent);
    if (Id != Intrinsic::Stg)
      OS << (Call.use_empty()
                 ? "(void)"
                 : getName(&Call) + " = (" + typeToCLLVM(Call.getType()) +
                       ")(uintptr_t)");
    OS << Value << ";\n";
    HasCIntrinsics = true;
    return true;
  }
  // An exclusive load or store is the builtin HighC writes for it. A load
  // still sets the monitor, and a store's status still reports, where
  // nothing reads the result.
  const bool ArmLoad =
      IID == llvm::Intrinsic::arm_ldrex || IID == llvm::Intrinsic::arm_ldaex;
  const bool ArmStore =
      IID == llvm::Intrinsic::arm_strex || IID == llvm::Intrinsic::arm_stlex;
  if (ArmLoad || ArmStore || IID == llvm::Intrinsic::aarch64_ldxr ||
      IID == llvm::Intrinsic::aarch64_ldaxr ||
      IID == llvm::Intrinsic::aarch64_stxr ||
      IID == llvm::Intrinsic::aarch64_stlxr) {
    const bool Arm = ArmLoad || ArmStore;
    const bool Load = ArmLoad || IID == llvm::Intrinsic::aarch64_ldxr ||
                      IID == llvm::Intrinsic::aarch64_ldaxr;
    const unsigned AddressArgument = Load ? 0 : 1;
    if (Opts.TheArch != (Arm ? Arch::ARM : Arch::AArch64) ||
        Call.arg_size() != AddressArgument + 1)
      throw std::runtime_error("unsupported LLVM C exclusive access shape");
    llvm::Type *Element = Call.getParamElementType(AddressArgument);
    const unsigned Bits =
        Element && Element->isIntegerTy() ? Element->getIntegerBitWidth() : 0;
    const char *Type = aarch64ExclusiveAccessType(Bits / 8, nullptr);
    if (!Type || Bits % 8 || (Arm && Bits > 32))
      throw std::runtime_error("unsupported LLVM C exclusive access shape");
    const std::string Address = valueStr(Call.getArgOperand(AddressArgument));
    const bool Acquire = IID == llvm::Intrinsic::arm_ldaex ||
                         IID == llvm::Intrinsic::aarch64_ldaxr;
    const bool Release = IID == llvm::Intrinsic::arm_stlex ||
                         IID == llvm::Intrinsic::aarch64_stlxr;
    emitIndent(Indent);
    OS << (Call.use_empty()
               ? "(void)"
               : getName(&Call) + " = (" + typeToCLLVM(Call.getType()) + ")")
       << (Load ? aarch64ExclusiveLoadC(Acquire, Type, Address)
                : aarch64ExclusiveStoreC(
                      Release, Type, valueStr(Call.getArgOperand(0)), Address))
       << ";\n";
    HasCIntrinsics = true;
    return true;
  }
  // A pair travels as one 128-bit access, as the builtin of that width
  // selects LDXP or STXP: the low word at the lower address.
  if (IID == llvm::Intrinsic::aarch64_ldxp ||
      IID == llvm::Intrinsic::aarch64_ldaxp) {
    if (Opts.TheArch != Arch::AArch64 || Call.arg_size() != 1)
      throw std::runtime_error("unsupported LLVM C exclusive access shape");
    const std::string Pair = freshVar("exclusive_pair");
    emitIndent(Indent);
    OS << "{ __uint128_t " << Pair << " = "
       << aarch64ExclusiveLoadC(IID == llvm::Intrinsic::aarch64_ldaxp,
                                "__uint128_t", valueStr(Call.getArgOperand(0)))
       << ";\n";
    emitIndent(Indent + 1);
    if (Call.use_empty()) {
      OS << "(void)" << Pair << ";\n";
    } else {
      OS << getName(&Call) << aggregateMemberPath(Call.getType(), {0})
         << " = (uint64_t)" << Pair << ";\n";
      emitIndent(Indent + 1);
      OS << getName(&Call) << aggregateMemberPath(Call.getType(), {1})
         << " = (uint64_t)(" << Pair << " >> 64);\n";
    }
    emitIndent(Indent);
    OS << "}\n";
    HasCIntrinsics = true;
    return true;
  }
  if (IID == llvm::Intrinsic::aarch64_stxp ||
      IID == llvm::Intrinsic::aarch64_stlxp) {
    if (Opts.TheArch != Arch::AArch64 || Call.arg_size() != 3)
      throw std::runtime_error("unsupported LLVM C exclusive access shape");
    const std::string Value =
        "((__uint128_t)(uint64_t)(" + valueStr(Call.getArgOperand(1)) +
        ") << 64 | (uint64_t)(" + valueStr(Call.getArgOperand(0)) + "))";
    emitIndent(Indent);
    OS << (Call.use_empty()
               ? "(void)"
               : getName(&Call) + " = (" + typeToCLLVM(Call.getType()) + ")")
       << aarch64ExclusiveStoreC(IID == llvm::Intrinsic::aarch64_stlxp,
                                 "__uint128_t", Value,
                                 valueStr(Call.getArgOperand(2)))
       << ";\n";
    HasCIntrinsics = true;
    return true;
  }
  return false;
}

bool LLVMCWriter::writeInlineAsmCall(llvm::CallInst &Call,
                                     const std::string &Name, int Indent) {
  auto *IA = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!IA)
    return false;
  if (const auto *Native = isPowerPC(Opts.TheArch)
                               ? ppc::vmxStatusAssembly(IA->getAsmString())
                               : nullptr) {
    auto *Lane =
        llvm::IntegerType::get(Call.getContext(), Native->LaneBytes * 8);
    auto *Vector =
        llvm::FixedVectorType::get(Lane, ppc::VectorBytes / Native->LaneBytes);
    if (!IA->hasSideEffects() ||
        IA->getConstraintString() != Native->Constraints ||
        Call.getType() != Vector || Call.arg_size() != 2 ||
        Call.getArgOperand(0)->getType() != Vector ||
        Call.getArgOperand(1)->getType() != Vector)
      throw std::invalid_argument(
          "invalid PowerPC saturating vector operation");
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << Name << " = ";
    OS << Native->source(typeToCLLVM(Vector), valueStr(Call.getArgOperand(0)),
                         valueStr(Call.getArgOperand(1)), !Call.use_empty())
       << ";\n";
    return true;
  }
  if (Opts.TheArch == Arch::PPC32 || Opts.TheArch == Arch::PPC32LE)
    for (auto Id : {Intrinsic::PPCFAdd, Intrinsic::PPCFMul}) {
      const char *Mnemonic = ppc::doubleMnemonic(Id);
      if (IA->getAsmString() != ppc::doubleAssembly(Mnemonic))
        continue;
      if (!IA->hasSideEffects() || IA->getConstraintString() != "=d,d,d" ||
          !Call.getType()->isDoubleTy() || Call.arg_size() != 2 ||
          !Call.getArgOperand(0)->getType()->isDoubleTy() ||
          !Call.getArgOperand(1)->getType()->isDoubleTy())
        throw std::invalid_argument("invalid PowerPC scalar FP assembly");
      emitIndent(Indent);
      if (!Call.use_empty())
        OS << Name << " = ";
      OS << ppc::doubleSource(Mnemonic, valueStr(Call.getArgOperand(0)),
                              valueStr(Call.getArgOperand(1)))
         << ";\n";
      return true;
    }
  if (isRISCV(Opts.TheArch)) {
    if (const auto *Tag = Call.getMetadata("neverd.riscv.fp")) {
      const auto Number = [&](unsigned I) -> const llvm::ConstantInt * {
        return I < Tag->getNumOperands()
                   ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(
                         Tag->getOperand(I))
                   : nullptr;
      };
      if (Tag->getNumOperands() != 2 || !Number(0) || !Number(1) ||
          !Number(0)->getType()->isIntegerTy(32) ||
          !Number(1)->getType()->isIntegerTy(32))
        throw std::invalid_argument("invalid RISC-V FP assembly tag");
      const unsigned XLen = getTargetRegInfo(Opts.TheArch).PointerSize;
      const auto Id = static_cast<Intrinsic>(Number(0)->getZExtValue());
      const auto Selector = Number(1)->getZExtValue();
      auto Asm = riscv::fpAssembly(Id, Selector, XLen, '$');
      auto Matches = [&](llvm::Type *T, riscv::FPValue V) {
        if (V == riscv::FPValue::S)
          return T->isFloatTy();
        if (V == riscv::FPValue::D)
          return T->isDoubleTy();
        return T->isIntegerTy(8 * riscv::fpBytes(V, XLen));
      };
      if (!Asm || !IA->hasSideEffects() || IA->getAsmString() != Asm->Text ||
          IA->getConstraintString() != Asm->Constraints ||
          Call.arg_size() != Asm->Count ||
          !Matches(Call.getType(), Asm->Result))
        throw std::invalid_argument("invalid RISC-V FP assembly");
      std::vector<std::string> Args;
      for (unsigned I = 0; I < Asm->Count; ++I) {
        auto *Arg = Call.getArgOperand(I);
        if (!Matches(Arg->getType(), Asm->Inputs[I]))
          throw std::invalid_argument("invalid RISC-V FP operand");
        Args.push_back(valueStr(Arg));
      }
      emitIndent(Indent);
      if (!Call.use_empty())
        OS << Name << " = ";
      OS << riscv::fpSource(*riscv::fpAssembly(Id, Selector, XLen, '%'), Args,
                            XLen)
         << ";\n";
      return true;
    }
    if (Call.arg_size() == 2) {
      for (const auto &Asm : riscv::MachineCounterForms) {
        if (IA->getAsmString() != Asm.Text)
          continue;
        const auto *Selector =
            llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(1));
        const auto *Counter =
            Selector && Selector->getType()->isIntegerTy(16)
                ? riscv::machineCounter(Selector->getZExtValue(), Opts.TheArch)
                : nullptr;
        const unsigned Bits = getTargetRegInfo(Opts.TheArch).PointerSize * 8;
        if (!Counter)
          continue;
        if (!IA->hasSideEffects() ||
            IA->getConstraintString() != Asm.Constraints ||
            !Call.getArgOperand(0)->getType()->isIntegerTy(Bits) ||
            !(Asm.readsOld() ? Call.getType()->isIntegerTy(Bits)
                             : Call.getType()->isVoidTy()))
          throw std::invalid_argument(
              "invalid RISC-V machine counter assembly");
        emitIndent(Indent);
        if (!Call.use_empty())
          OS << Name << " = ";
        OS << Asm.source(*Counter, valueStr(Call.getArgOperand(0)),
                         !Call.use_empty())
           << ";\n";
        return true;
      }
    }
    if (llvm::StringRef(IA->getAsmString()).starts_with(riscv::MISAAlign)) {
      for (const auto &Asm : riscv::MISAForms) {
        for (bool Halfword : {false, true}) {
          if (IA->getAsmString() != Asm.text(Halfword, true))
            continue;
          const unsigned Bits = getTargetRegInfo(Opts.TheArch).PointerSize * 8;
          if (!IA->hasSideEffects() ||
              IA->getConstraintString() != Asm.constraints() ||
              Call.arg_size() != 1 ||
              !Call.getArgOperand(0)->getType()->isIntegerTy(Bits) ||
              !(Asm.readsOld() ? Call.getType()->isIntegerTy(Bits)
                               : Call.getType()->isVoidTy()))
            throw std::invalid_argument("invalid RISC-V misa update assembly");
          emitIndent(Indent);
          if (!Call.use_empty())
            OS << Name << " = ";
          OS << Asm.source(Halfword, valueStr(Call.getArgOperand(0)),
                           !Call.use_empty())
             << ";\n";
          return true;
        }
      }
    }
    if (IA->getAsmString() == riscv::CSRReadAsm &&
        IA->getConstraintString() == riscv::CSRReadConstraints &&
        Call.arg_size() == 1) {
      const auto *CSR =
          llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(0));
      if (CSR && CSR->getType()->isIntegerTy(16)) {
        const uint64_t Number = CSR->getZExtValue();
        const auto Read = riscv::hpmCounter(Number, Opts.TheArch);
        const auto *MachineCSR = riscv::machineCSR(Number, Opts.TheArch);
        if (Read || MachineCSR) {
          if (!IA->hasSideEffects() ||
              !Call.getType()->isIntegerTy(
                  getTargetRegInfo(Opts.TheArch).PointerSize * 8))
            throw std::invalid_argument("invalid RISC-V CSR read assembly");
          emitIndent(Indent);
          if (!Call.use_empty())
            OS << Name << " = ";
          OS << (Read ? riscv::hpmSource(*Read, !Call.use_empty())
                      : riscv::csrSource(MachineCSR->Name, !Call.use_empty(),
                                         "__nd_csr"))
             << ";\n";
          return true;
        }
      }
    }
    const riscv::CounterRead *Read = nullptr;
#define NEVERD_RISCV_COUNTER(Id, Value, Word, Kind, High, Text)                \
  if (IA->getAsmString() == Text " $0")                                        \
    Read = riscv::counterRead(Intrinsic::Id);
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
    if (Read) {
      if (!Read->admits(Opts.TheArch) || !IA->hasSideEffects() ||
          IA->getConstraintString() != "=r" || !Call.arg_empty() ||
          !Call.getType()->isIntegerTy(
              getTargetRegInfo(Opts.TheArch).PointerSize * 8))
        throw std::invalid_argument("invalid RISC-V counter read assembly");
      emitIndent(Indent);
      if (!Call.use_empty())
        OS << Name << " = ";
      OS << riscv::counterSource(*Read) << ";\n";
      return true;
    }
  }
  auto *Divide = Call.getMetadata(ppc::DivisionMarker);
  auto *Product = Call.getMetadata(ppc::HighProductMarker);
  if (auto *MD = Divide ? Divide : Product) {
    const auto *Id =
        MD->getNumOperands() == 1
            ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(MD->getOperand(0))
            : nullptr;
    const auto D =
        Id && Id->getBitWidth() == 16
            ? ppc::fixedPoint(static_cast<Intrinsic>(Id->getZExtValue()))
            : std::nullopt;
    const unsigned Bits = getTargetRegInfo(Opts.TheArch).PointerSize * 8;
    if (!D || (Divide && Product) ||
        (D->Kind == ppc::FixedPointKind::Divide) != (Divide != nullptr) ||
        !D->admits(Opts.TheArch) || Call.arg_size() != 2 ||
        !Call.getArgOperand(0)->getType()->isIntegerTy(Bits) ||
        Call.getArgOperand(1)->getType() != Call.getArgOperand(0)->getType() ||
        !IA->hasSideEffects() ||
        IA->getAsmString() != ppc::fixedPointAssembly(*D, '$') ||
        IA->getConstraintString() != ppc::fixedPointConstraints(*D))
      throw std::invalid_argument(
          "invalid PowerPC fixed-point operation assembly");
    const auto *Pair = llvm::dyn_cast<llvm::StructType>(Call.getType());
    if (D->Record ? !Pair || Pair->getNumElements() != 2 ||
                        !Pair->getElementType(0)->isIntegerTy(Bits) ||
                        !Pair->getElementType(1)->isIntegerTy(Bits)
                  : !Call.getType()->isIntegerTy(Bits))
      throw std::invalid_argument(
          "invalid PowerPC fixed-point operation result");
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << Name << (D->Record ? ".field_0 = " : " = ");
    OS << ppc::fixedPointSource(
              *D, valueStr(Call.getArgOperand(0)),
              valueStr(Call.getArgOperand(1)),
              D->Record && !Call.use_empty() ? Name + ".field_1" : "")
       << ";\n";
    return true;
  }
  if (auto *MD = Call.getMetadata(integer_memory::SourceMarker)) {
    auto *Id =
        MD->getNumOperands() == 2
            ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(MD->getOperand(0))
            : nullptr;
    auto *Selector =
        MD->getNumOperands() == 2
            ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(MD->getOperand(1))
            : nullptr;
    if (!Id || !Selector || Id->getValue().uge(unsigned(Intrinsic::_Count)) ||
        Selector->getValue().ugt(255))
      throw std::invalid_argument("invalid native integer memory metadata");
    const unsigned Key = Selector->getZExtValue();
    auto F = integer_memory::form(
        Opts.TheArch, static_cast<Intrinsic>(Id->getZExtValue()), Key);
    const unsigned Bits = getTargetRegInfo(Opts.TheArch).PointerSize * 8;
    if (!F || Call.arg_size() != F->inputs() || !IA->hasSideEffects() ||
        IA->getAsmString() !=
            integer_memory::assembly(Opts.TheArch, *F, Key, '$') ||
        IA->getConstraintString() !=
            integer_memory::constraints(Opts.TheArch, *F) ||
        (F->hasResult() ? !Call.getType()->isIntegerTy(Bits)
                        : !Call.getType()->isVoidTy()))
      throw std::invalid_argument("invalid native integer memory assembly");
    llvm::SmallVector<std::string, 2> Args;
    for (const auto &Arg : Call.args()) {
      if (!Arg->getType()->isIntegerTy(Bits))
        throw std::invalid_argument("invalid native integer memory operand");
      Args.push_back(valueStr(Arg.get()));
    }
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << Name << " = ";
    OS << integer_memory::source(Opts.TheArch, *F, Key, Args) << ";\n";
    return true;
  }
  if (const auto Assembly = mips::nativeBarrierSource(Call)) {
    if (!isMIPS(Opts.TheArch))
      throw std::invalid_argument(mips::MalformedBarrierSource);
    emitIndent(Indent);
    OS << "__asm__ volatile(\"" << *Assembly << "\" ::: \"memory\");\n";
    return true;
  }
  const bool ScalarFP = Call.getMetadata("neverd.mips.scalar.fp");
  if (auto *MD = Call.getMetadata(ScalarFP ? "neverd.mips.scalar.fp"
                                           : "neverd.mips.msa")) {
    const auto *I =
        MD->getNumOperands() == 2
            ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(MD->getOperand(0))
            : nullptr;
    const auto *K =
        MD->getNumOperands() == 2
            ? llvm::mdconst::dyn_extract<llvm::ConstantInt>(MD->getOperand(1))
            : nullptr;
    if (!I || !K || I->getValue().uge(unsigned(Intrinsic::_Count)) ||
        K->getValue().uge(32) || !isMIPS(Opts.TheArch))
      throw std::runtime_error("invalid native MSA assembly metadata");
    const auto Id = static_cast<Intrinsic>(I->getZExtValue());
    if (ScalarFP ? (!mips::scalarFPHasSelector(Id) &&
                    (!mips::isScalarFPArithmetic(Id) || !K->isZero()))
                 : (!mips::isMSAControl(Id) &&
                    (!mips::isMSANativeVector(Id) || !K->isZero())))
      throw std::runtime_error("invalid native MSA instruction");
    const auto A =
        ScalarFP
            ? mips::scalarFPAssembly(
                  Id, K->getZExtValue(),
                  mips::instructionModeFromLLVM(*Call.getFunction()) ==
                      InstructionMode::MicroMIPS,
                  Img && Img->MIPS && Img->MIPS->hasScalarFP32ABI(Opts.TheArch))
            : mips::msaAssembly(Id, K->getZExtValue(),
                                archLittleEndian(Opts.TheArch));
    if (!IA->hasSideEffects() || IA->isAlignStack() || IA->canThrow() ||
        IA->getDialect() != llvm::InlineAsm::AD_ATT ||
        IA->getAsmString() != A.llvmText() ||
        IA->getConstraintString() != A.Constraints ||
        Call.arg_size() != (A.Pointers + unsigned(A.Write)) ||
        (A.Read ? !Call.getType()->isIntegerTy(32)
                : !Call.getType()->isVoidTy()))
      throw std::runtime_error("invalid native MSA assembly contract");
    std::vector<std::string> Args;
    for (const auto &Arg : Call.args()) {
      if (A.Write ? !Arg->getType()->isIntegerTy(32)
                  : !Arg->getType()->isPointerTy())
        throw std::runtime_error("invalid native MSA assembly operand");
      Args.push_back(valueStr(Arg.get()));
    }
    emitIndent(Indent);
    std::string Out = Name;
    if (A.Read && Call.use_empty()) {
      Out = freshVar("nd_msa_control");
      OS << "uint32_t " << Out << ";\n";
      emitIndent(Indent);
    }
    OS << A.cStatement(Args, Out) << "\n";
    return true;
  }
  for (const auto &A : mips::DSPPartialOperations) {
    if (IA->getAsmString() != A.LLVM)
      continue;
    if ((!Call.getFunction()->hasFnAttribute(mips::DSPSourceMarker) &&
         !mips::imagePreservesDSPControl(Opts.Image)) ||
        !isMIPS(Opts.TheArch) || !IA->hasSideEffects() || IA->isAlignStack() ||
        IA->canThrow() || IA->getDialect() != llvm::InlineAsm::AD_ATT ||
        IA->getConstraintString() != A.Constraints ||
        !Call.getType()->isVoidTy() || Call.arg_size() != A.Inputs)
      throw std::invalid_argument(mips::MalformedDSPSource);
    for (auto &Arg : Call.args())
      if (!Arg->getType()->isIntegerTy(32))
        throw std::invalid_argument(mips::MalformedDSPSource);
    emitIndent(Indent);
    OS << mips::dspPartialC(A, A.Inputs ? valueStr(Call.getArgOperand(0)) : "",
                            A.Inputs ? valueStr(Call.getArgOperand(1)) : "")
       << "\n";
    return true;
  }
  if (const auto Write = mips::dspControlSourceWrite(Call)) {
    if (!Call.getFunction()->hasFnAttribute(mips::DSPSourceMarker) &&
        !mips::imagePreservesDSPControl(Opts.Image))
      throw std::invalid_argument(mips::MalformedDSPSource);
    if (!isMIPS(Opts.TheArch))
      throw std::invalid_argument(mips::MalformedDSPSource);
    emitIndent(Indent);
    if (*Write) {
      OS << "__asm__ volatile(" << mips::DSPWriteCAsm << " :: \"r\"((uint32_t)("
         << valueStr(Call.getArgOperand(0)) << ")) : \"memory\");\n";
    } else {
      const std::string Output =
          Call.use_empty() ? freshVar("nd_dspcontrol") : Name;
      if (Call.use_empty()) {
        OS << "uint32_t " << Output << ";\n";
        emitIndent(Indent);
      }
      OS << "__asm__ volatile(" << mips::DSPReadCAsm << " : \"=r\"(" << Output
         << ") :: \"memory\");\n";
    }
    return true;
  }
  const bool ResultCall = Call.arg_size() == kResultCallInputCount &&
                          IA->getConstraintString() == kResultCallConstraints;
  const bool ValueCall = Call.arg_size() == kValueCallInputCount &&
                         IA->getConstraintString() == kValueCallConstraints;
  if (Opts.TheArch == Arch::AArch64 && (ResultCall || ValueCall) &&
      Call.getType()->isVoidTy() && IA->hasSideEffects() && IA->canThrow() &&
      llvm::StringRef(IA->getAsmString()).starts_with(kResultCallMarker)) {
    emitIndent(Indent);
    OS << sourceResultCallAsmC(
              IA->getAsmString(), valueStr(Call.getArgOperand(0)),
              valueStr(Call.getArgOperand(1)),
              ValueCall ? valueStr(Call.getArgOperand(2)) : std::string())
       << "\n";
    return true;
  }

  // A modeled supervisor call prints through the helper that keeps each
  // value in the register its kernel reads.
  if (const SyscallConvention *Syscall =
          modeledSyscallInlineAsm(Opts.TheArch, Call)) {
    const auto Helper = SyscallHelperNames.find(Syscall->Modeled);
    if (Helper == SyscallHelperNames.end())
      llvm::report_fatal_error("uncollected supervisor call C helper");
    std::string Expression = Helper->second + "(";
    for (unsigned I = 0; I < Call.arg_size(); ++I)
      Expression +=
          (I ? ", " : "") + integerPointerOperandStr(Call.getArgOperand(I));
    Expression += ")";
    emitIndent(Indent);
    if (!Call.use_empty())
      OS << Name << " = " << Expression << ";\n";
    else
      OS << "(void)" << Expression << ";\n";
    return true;
  }

  if (auto Width = classifyX86ShadowStackReadAsm(Call)) {
    const unsigned Word = Call.getType()->getIntegerBitWidth() / 8;
    if ((Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64) ||
        Word != (Opts.TheArch == Arch::X64 ? 8U : 4U))
      llvm::report_fatal_error("shadow stack read target/type mismatch");
    const std::string Temp = Call.use_empty() ? freshVar("nd_ssp_value") : Name;
    emitIndent(Indent);
    if (Call.use_empty())
      OS << "uint" << Word * 8 << "_t ";
    OS << Temp << " = " << integerPointerOperandStr(Call.getArgOperand(0))
       << ";\n";
    emitIndent(Indent);
    OS << "__asm__ volatile(\""
       << (*Width == 8 ? "rdsspq %0"
           : Word == 8 ? "rdsspd %k0"
                       : "rdsspd %0")
       << "\" : \"+r\"(" << Temp << ") :: \"memory\");\n";
    return true;
  }

  if (auto Context = classifyX87ContextAsm(Call)) {
    if (Opts.TheArch != Arch::X64)
      llvm::report_fatal_error(
          "complete x87 context C projection requires x64");
    std::vector<std::string> Args;
    for (const auto &Arg : Call.args())
      Args.push_back(valueStr(Arg.get()));
    emitIndent(Indent);
    OS << renderX87ContextAsm(*Context, Args) << "\n";
    return true;
  }
  if (auto Id = classifyX87GuardedValueAsm(Call)) {
    if (Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64)
      llvm::report_fatal_error("guarded x87 C projection requires x86");
    emitIndent(Indent);
    OS << renderX87GuardedValueAsm(*Id, {valueStr(Call.getArgOperand(0)),
                                         valueStr(Call.getArgOperand(1)),
                                         valueStr(Call.getArgOperand(2)),
                                         valueStr(Call.getArgOperand(3))})
       << ";\n";
    return true;
  }
  if (auto Selector = classifyX87ConstantAsm(Call)) {
    if (Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64)
      llvm::report_fatal_error(
          "x87 constant/control C projection requires x86");
    emitIndent(Indent);
    if (*Selector >= 7) {
      OS << renderX87ControlAccess(*Selector == 8,
                                   valueStr(Call.getArgOperand(0)));
    } else {
      OS << "__asm__ volatile(\"fldcw (%1)\\n\\t"
         << X87ConstantMnemonics[*Selector] << "\\n\\tfstpt (%0)\" :: \"r\"("
         << valueStr(Call.getArgOperand(0)) << "), \"r\"("
         << valueStr(Call.getArgOperand(1)) << ") : \"st\", \"memory\");\n";
    }
    return true;
  }
  if (auto Shape = classifyX86FPStateAsm(Call)) {
    if (Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64)
      llvm::report_fatal_error("x86 FP state C projection requires x86");
    const auto [Id, Bytes] = *Shape;
    emitIndent(Indent);
    if (!Bytes) {
      const std::string Pointer = valueStr(Call.getArgOperand(0));
      OS << "__asm__ volatile(\""
         << (Id == Intrinsic::X86ReadMXCSR ? "stmxcsr" : "ldmxcsr")
         << " (%0)\" :: \"r\"(" << Pointer << ") : \"memory\");\n";
      return true;
    }
    const auto BitcastInput = [&](unsigned Index) {
      return "__builtin_bit_cast(" +
             x86FPStateRawCType(x86FPStateSourceBytes(Bytes)) + ", " +
             bitCastSourceStr(Call.getArgOperand(Index)) + ")";
    };
    const auto Helper = FPStateHelperNames.find(*Shape);
    if (Helper == FPStateHelperNames.end())
      llvm::report_fatal_error("uncollected x86 FP state C helper");
    if (isX86FPApprox12Intrinsic(Id)) {
      const std::string Source =
          Id == Intrinsic::X86FPApprox12MemoryState
              ? "(void*)(uintptr_t)(" +
                    integerPointerOperandStr(Call.getArgOperand(0)) + ")"
              : BitcastInput(0);
      const std::string Expression = Helper->second + "(" + Source + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPMaskCompareStateIntrinsic(Id)) {
      const bool Memory = isX86FPStateMemoryIntrinsic(Id);
      const auto RawType = x86FPStateRawCType(x86FPStateSourceBytes(Bytes));
      const auto RawInput = [&](unsigned I) {
        return "__builtin_bit_cast(" + RawType + ", " +
               bitCastSourceStr(Call.getArgOperand(I)) + ")";
      };
      std::string Expression = Helper->second + "(";
      if (Memory)
        Expression += "(void *)(uintptr_t)(" +
                      integerPointerOperandStr(Call.getArgOperand(1)) + "), " +
                      RawInput(0);
      else
        Expression += RawInput(0) + ", " + RawInput(1);
      Expression += ", (void *)" + valueStr(Call.getArgOperand(2)) + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPComiStateIntrinsic(Id)) {
      const bool Memory = isX86FPStateMemoryIntrinsic(Id);
      const auto RawType = x86FPStateRawCType(x86FPStateSourceBytes(Bytes));
      const auto RawInput = [&](unsigned Index) {
        return "__builtin_bit_cast(" + RawType + ", " +
               bitCastSourceStr(Call.getArgOperand(Index)) + ")";
      };
      const auto Right =
          Memory ? "(void *)(uintptr_t)(" +
                       integerPointerOperandStr(Call.getArgOperand(1)) + ")"
                 : RawInput(1);
      const auto Expression = Helper->second + "(" + RawInput(0) + ", " +
                              Right + ", (void *)" +
                              valueStr(Call.getArgOperand(2)) + ")";
      if (!Call.use_empty())
        OS << Name << " = " << Expression << ";\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86F16CStateIntrinsic(Id)) {
      const bool Store = Id == Intrinsic::X86F16CStoreState,
                 Read = Id == Intrinsic::X86F16CReadState;
      std::string Expression = Helper->second + "(";
      if (Store || Read)
        Expression += "(void*)(uintptr_t)(" +
                      integerPointerOperandStr(Call.getArgOperand(0)) + "), ";
      if (!Read)
        Expression +=
            "(" + x86FPStateRawCType(x86FPStateSourceBytes(Bytes)) +
            ")__builtin_bit_cast(" +
            x86FPStateRawCType(std::max(16u, x86FPStateSourceBytes(Bytes))) +
            ", " + bitCastSourceStr(Call.getArgOperand(Store ? 1 : 0)) + "), ";
      Expression +=
          "(void*)" + valueStr(Call.getArgOperand(Store ? 2 : 1)) + ")";
      if (Store)
        OS << Expression << ";\n";
      else if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPPackedConvertStateIntrinsic(Id)) {
      const bool Memory = Id == Intrinsic::X86FPPackedConvertMemoryState;
      const std::string Source =
          Memory ? "(void*)(uintptr_t)(" +
                       integerPointerOperandStr(Call.getArgOperand(0)) + ")"
                 : "(" + x86FPStateRawCType(x86FPStateSourceBytes(Bytes)) +
                       ")__builtin_bit_cast(" +
                       x86FPStateRawCType(
                           std::max(16u, x86FPStateSourceBytes(Bytes))) +
                       ", " + bitCastSourceStr(Call.getArgOperand(0)) + ")";
      const std::string Expression = Helper->second + "(" + Source +
                                     ", (void*)" +
                                     valueStr(Call.getArgOperand(1)) + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPScalarConvertStateIntrinsic(Id)) {
      const bool Memory = Id == Intrinsic::X86FPScalarConvertMemoryState;
      const std::string Source =
          Memory ? "(void*)(uintptr_t)(" +
                       integerPointerOperandStr(Call.getArgOperand(1)) + ")"
                 : "__builtin_bit_cast(" +
                       x86FPStateRawCType(x86FPStateSourceBytes(Bytes)) + ", " +
                       bitCastSourceStr(Call.getArgOperand(1)) + ")";
      const std::string Expression = Helper->second + "(" + Source +
                                     ", (void*)" +
                                     valueStr(Call.getArgOperand(2)) + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPConversionStateIntrinsic(Id)) {
      const std::string Expression = Helper->second + "(" + BitcastInput(0) +
                                     ", (void*)" +
                                     valueStr(Call.getArgOperand(1)) + ")";
      if (!Call.use_empty())
        OS << Name << " = " << Expression << ";\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPFmaStateIntrinsic(Id)) {
      const bool Memory = isX86FPStateMemoryIntrinsic(Id);
      const std::string Third =
          Memory ? "(void*)(uintptr_t)(" +
                       integerPointerOperandStr(Call.getArgOperand(2)) + ")"
                 : BitcastInput(2);
      const std::string Expression =
          Helper->second + "(" +
          (Memory ? Third + ", " + BitcastInput(0) + ", " + BitcastInput(1)
                  : BitcastInput(0) + ", " + BitcastInput(1) + ", " + Third) +
          ", (void*)" + valueStr(Call.getArgOperand(3)) + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPArithStateIntrinsic(Id)) {
      const bool Memory = Id == Intrinsic::X86FPArithMemoryState;
      const bool Unary = x86FPArithStateIsUnary(x86FPRoundStateControl(Bytes));
      const std::string Left =
          Unary ? "(" + x86FPStateRawCType(x86FPStateSourceBytes(Bytes)) + ")0"
                : BitcastInput(0);
      const std::string Right =
          Memory ? "(void*)(uintptr_t)(" +
                       integerPointerOperandStr(
                           Call.getArgOperand(Unary ? 0 : 1)) +
                       ")"
                 : BitcastInput(Unary ? 0 : 1);
      const std::string Expression =
          Helper->second + "(" +
          (Memory ? Right + ", " + Left : Left + ", " + Right) + ", (void*)" +
          valueStr(Call.getArgOperand(Unary ? 1 : 2)) + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    if (isX86FPRoundStateIntrinsic(Id)) {
      const std::string Source =
          Id == Intrinsic::X86FPRoundMemoryState
              ? "(void*)(uintptr_t)(" + valueStr(Call.getArgOperand(0)) + ")"
              : BitcastInput(0);
      const std::string Expression = Helper->second + "(" + Source +
                                     ", (void*)" +
                                     valueStr(Call.getArgOperand(1)) + ")";
      if (!Call.use_empty())
        OS << Name << " = __builtin_bit_cast(" << typeToCLLVM(Call.getType())
           << ", " << Expression << ");\n";
      else
        OS << "(void)" << Expression << ";\n";
      return true;
    }
    std::string Expression = Helper->second + "(" + BitcastInput(0) + ", " +
                             BitcastInput(1) + ", (void*)" +
                             valueStr(Call.getArgOperand(2)) + ")";
    if (!Call.use_empty())
      OS << Name << " = __builtin_bit_cast("
         << (Bytes == 4 ? "float" : "double") << ", " << Expression << ");\n";
    else
      OS << "(void)" << Expression << ";\n";
    return true;
  }

  std::string AsmStr = IA->getAsmString().str();
  if (Opts.TheArch == Arch::ARM && IA->hasSideEffects() && Call.arg_empty() &&
      Call.getType()->isVoidTy() && Call.doesNotReturn())
    if (auto Failure =
            arm32CookieFailureC(Img, FunctionEntry.value_or(0), AsmStr)) {
      emitIndent(Indent);
      OS << *Failure << ";\n";
      return true;
    }
  if (llvm::StringRef(AsmStr).contains("rdssp"))
    llvm::report_fatal_error("unowned shadow stack read C projection");
  if (llvm::StringRef(AsmStr).contains("rcpss ") ||
      llvm::StringRef(AsmStr).contains("rcpps ") ||
      llvm::StringRef(AsmStr).contains("rsqrtss ") ||
      llvm::StringRef(AsmStr).contains("rsqrtps "))
    llvm::report_fatal_error("unowned x86 approximate reciprocal C projection");
  if (AsmStr.empty())
    return false;

  bool ResultLive = !Call.getType()->isVoidTy();
  if (ResultLive && ReturnsNoValue)
    ResultLive = isCallResultLive(Analysis, &Call);

  if (llvm::StringRef(AsmStr).starts_with(X86RepAsmMarker)) {
    std::vector<std::string> Arguments;
    for (const auto &Argument : Call.args())
      Arguments.push_back(valueStr(Argument.get()));
    const auto Code = renderX86RepCall(Opts.TheArch, Call, Name,
                                       valueFeedsPrintedUse(&Call), Arguments);
    if (!Code)
      throw std::invalid_argument("invalid owned REP completion assembly");
    emitIndent(Indent);
    OS << *Code;
    return true;
  }

  if (const llvm::Value *Divisor = x86DivideErrorDivisor(Call, Opts.TheArch)) {
    if (AfterCxxThrow)
      return true;
    if (X86DivideErrorHelper.empty())
      llvm::report_fatal_error("the divide error has no helper in this unit");
    emitIndent(Indent);
    OS << X86DivideErrorHelper << "(" << valueStr(Divisor) << ");\n";
    return true;
  }

  if (const auto Divide = classifyX86DivRemAsm(Call)) {
    if ((Opts.TheArch != Arch::X86 && Opts.TheArch != Arch::X64) ||
        (Divide->Bits == 64 && Opts.TheArch != Arch::X64))
      llvm::report_fatal_error("native x86 divide target/type mismatch");
    emitIndent(Indent);
    OS << renderX86DivRemCall(
        *Divide,
        {valueStr(Call.getArgOperand(0)), valueStr(Call.getArgOperand(1)),
         valueStr(Call.getArgOperand(2))},
        ResultLive && !Call.use_empty() ? Name : "",
        {freshVar("divide_quotient"), freshVar("divide_remainder"),
         freshVar("divide_divisor"), freshVar("divide_ax")});
    return true;
  }

  // An SMC or HVC #0 under the SMC Calling Convention takes its function
  // identifier and arguments in x0-x7 (r0-r3) and hands back x0-x3 (r0-r3),
  // which register variables pin for the instruction.
  if ((Opts.TheArch == Arch::AArch64 || Opts.TheArch == Arch::ARM) &&
      (AsmStr == "smc #0x0" || AsmStr == "hvc #0x0")) {
    const bool AArch64 = Opts.TheArch == Arch::AArch64;
    const std::string Prefix = AArch64 ? "x" : "r";
    const unsigned Arguments = Call.arg_size();
    const auto *Result = llvm::dyn_cast<llvm::StructType>(Call.getType());
    if (smcccInputCountIsValid(Opts.TheArch, Arguments) && Result &&
        Result->getNumElements() == kSmcccResultCount &&
        IA->getConstraintString() ==
            smcccInlineAsmConstraints(Opts.TheArch, Arguments)) {
      const char *Type = AArch64 ? "uint64_t" : "uint32_t";
      emitIndent(Indent);
      OS << "{\n";
      llvm::SmallVector<std::string, 8> Names;
      for (unsigned Index = 0; Index < std::max(Arguments, kSmcccResultCount);
           ++Index) {
        Names.push_back(freshVar("smccc_" + Prefix + std::to_string(Index)));
        emitIndent(Indent + 1);
        OS << "register " << Type << " " << Names[Index] << " __asm__(\""
           << Prefix << Index << "\")";
        if (Index < Arguments)
          OS << " = " << integerPointerOperandStr(Call.getArgOperand(Index));
        OS << ";\n";
      }
      emitIndent(Indent + 1);
      OS << "__asm__ volatile(\"" << AsmStr << "\" : ";
      for (unsigned Index = 0; Index < kSmcccResultCount; ++Index) {
        if (Index)
          OS << ", ";
        OS << (Index < Arguments ? "\"+r\"(" : "\"=r\"(") << Names[Index]
           << ")";
      }
      OS << " :";
      for (unsigned Index = kSmcccResultCount; Index < Arguments; ++Index)
        OS << (Index == kSmcccResultCount ? " \"r\"(" : ", \"r\"(")
           << Names[Index] << ")";
      OS << " : \"memory\");\n";
      if (ResultLive)
        for (unsigned Index = 0; Index < kSmcccResultCount; ++Index) {
          emitIndent(Indent + 1);
          OS << Name << ".field_" << Index << " = " << Names[Index] << ";\n";
        }
      emitIndent(Indent);
      OS << "}\n";
      return true;
    }
    if (!Call.getType()->isVoidTy())
      llvm::report_fatal_error("invalid SMC Calling Convention C projection");
  }

  // The native Linux x64 SYSCALL contract has seven scalar register inputs
  // and two register outputs.  Keep r10/r8/r9 and r11 fixed in C, since the
  // generic SysV call ABI would put the fourth argument in rcx instead.
  if (Opts.TheArch == Arch::X64 && AsmStr == "syscall" &&
      IA->getConstraintString() ==
          "={ax},={r11},0,{di},{si},{dx},{r10},{r8},{r9},~{rcx},~{memory},"
          "~{dirflag},~{fpsr},~{flags}") {
    if (!isLinuxX64SyscallInlineAsm(Call))
      llvm::report_fatal_error("invalid Linux x64 syscall C projection");
    if (Opts.Format != BinaryFormat::Unknown &&
        Opts.Format != BinaryFormat::ELF)
      llvm::report_fatal_error(
          "Linux x64 syscall requires an ELF C projection");
    const std::string Rax = freshVar("syscall_rax");
    const std::string Rdi = freshVar("syscall_rdi");
    const std::string Rsi = freshVar("syscall_rsi");
    const std::string Rdx = freshVar("syscall_rdx");
    const std::string R10 = freshVar("syscall_r10");
    const std::string R8 = freshVar("syscall_r8");
    const std::string R9 = freshVar("syscall_r9");
    const std::string R11 = freshVar("syscall_r11");
    OS << "#if !defined(__linux__) || !defined(__x86_64__)\n"
          "#error \"Linux x64 syscall C projection requires Linux x86-64\"\n"
          "#endif\n";
    emitIndent(Indent);
    OS << "{\n";
    // A register takes an address the code computed as the word it is:
    // `&frame.slot` is converted, as nanosleep's request in usleep.
    const std::string ScalarNames[] = {Rax, Rdi, Rsi, Rdx};
    for (unsigned Index = 0; Index < 4; ++Index) {
      emitIndent(Indent + 1);
      OS << "uint64_t " << ScalarNames[Index] << " = "
         << integerPointerOperandStr(Call.getArgOperand(Index)) << ";\n";
    }
    const std::pair<llvm::StringRef, std::string> FixedInputs[] = {
        {"r10", R10}, {"r8", R8}, {"r9", R9}};
    for (unsigned Index = 0; Index < 3; ++Index) {
      emitIndent(Indent + 1);
      OS << "register uint64_t " << FixedInputs[Index].second << " __asm__(\""
         << FixedInputs[Index].first
         << "\") = " << integerPointerOperandStr(Call.getArgOperand(Index + 4))
         << ";\n";
    }
    emitIndent(Indent + 1);
    OS << "register uint64_t " << R11 << " __asm__(\"r11\");\n";
    emitIndent(Indent + 1);
    OS << "__asm__ volatile(\"syscall\" : \"+a\"(" << Rax << "), \"=r\"(" << R11
       << ") : \"D\"(" << Rdi << "), \"S\"(" << Rsi << "), \"d\"(" << Rdx
       << "), \"r\"(" << R10 << "), \"r\"(" << R8 << "), \"r\"(" << R9
       << ") : \"rcx\", \"memory\", \"cc\");\n";
    if (ResultLive) {
      emitIndent(Indent + 1);
      OS << Name << ".field_0 = " << Rax << ";\n";
      emitIndent(Indent + 1);
      OS << Name << ".field_1 = " << R11 << ";\n";
    }
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }

  // The Windows NT x64 SYSCALL contract takes the service number in RAX and
  // the first four arguments in R10, RDX, R8 and R9, and hands back RAX, R11
  // and the volatile RDX, R8, R9 and R10.
  if (Opts.TheArch == Arch::X64 && AsmStr == "syscall" &&
      IA->getConstraintString() ==
          "={ax},={r11},={dx},={r8},={r9},={r10},0,2,3,4,5,~{rcx},~{memory},"
          "~{dirflag},~{fpsr},~{flags}") {
    if (!isWindowsX64SyscallInlineAsm(Call))
      llvm::report_fatal_error("invalid Windows x64 syscall C projection");
    if (Opts.Format != BinaryFormat::Unknown &&
        Opts.Format != BinaryFormat::COFF)
      llvm::report_fatal_error(
          "Windows x64 syscall requires a COFF C projection");
    const std::string Rax = freshVar("syscall_rax");
    const std::string Rdx = freshVar("syscall_rdx");
    const std::string R8 = freshVar("syscall_r8");
    const std::string R9 = freshVar("syscall_r9");
    const std::string R10 = freshVar("syscall_r10");
    const std::string R11 = freshVar("syscall_r11");
    OS << "#if !defined(_WIN64) || !defined(__x86_64__)\n"
          "#error \"Windows x64 syscall C projection requires Windows "
          "x86-64\"\n"
          "#endif\n";
    emitIndent(Indent);
    OS << "{\n";
    emitIndent(Indent + 1);
    OS << "uint64_t " << Rax << " = "
       << integerPointerOperandStr(Call.getArgOperand(0)) << ";\n";
    emitIndent(Indent + 1);
    OS << "uint64_t " << Rdx << " = "
       << integerPointerOperandStr(Call.getArgOperand(1)) << ";\n";
    const std::pair<llvm::StringRef, std::string> FixedInputs[] = {
        {"r8", R8}, {"r9", R9}, {"r10", R10}};
    for (unsigned Index = 0; Index < 3; ++Index) {
      emitIndent(Indent + 1);
      OS << "register uint64_t " << FixedInputs[Index].second << " __asm__(\""
         << FixedInputs[Index].first
         << "\") = " << integerPointerOperandStr(Call.getArgOperand(Index + 2))
         << ";\n";
    }
    emitIndent(Indent + 1);
    OS << "register uint64_t " << R11 << " __asm__(\"r11\");\n";
    emitIndent(Indent + 1);
    OS << "__asm__ volatile(\"syscall\" : \"+a\"(" << Rax << "), \"=r\"(" << R11
       << "), \"+d\"(" << Rdx << "), \"+r\"(" << R8 << "), \"+r\"(" << R9
       << "), \"+r\"(" << R10 << ") : : \"rcx\", \"memory\", \"cc\");\n";
    if (ResultLive) {
      const std::string *Fields[] = {&Rax, &R11, &Rdx, &R8, &R9, &R10};
      for (unsigned Index = 0; Index < std::size(Fields); ++Index) {
        emitIndent(Indent + 1);
        OS << Name << ".field_" << Index << " = " << *Fields[Index] << ";\n";
      }
    }
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }

  if (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) {
    const llvm::StringRef Constraints = IA->getConstraintString();
    if (Call.getType()->isVoidTy() && Call.arg_size() == 1 &&
        IA->hasSideEffects() && IA->getDialect() == llvm::InlineAsm::AD_ATT &&
        Call.getArgOperand(0)->getType()->isIntegerTy(
            Opts.TheArch == Arch::X86 ? 32 : 64)) {
      for (const auto &Spec : X87NativeStateSpecs) {
        if (!Spec.ImageBytes ||
            Constraints !=
                "r," + x87StateConstraints(x87NativeStateEffect(Spec)).str())
          continue;
        for (const char *Segment : {"", "fs", "gs"}) {
          const std::string Memory =
              *Segment ? "%" + std::string(Segment) + ":($0)" : "($0)";
          if (AsmStr == std::string(Spec.Mnemonic) + " " + Memory) {
            emitIndent(Indent);
            OS << renderX87NativeState(Spec, valueStr(Call.getArgOperand(0)),
                                       {}, Segment);
            return true;
          }
        }
      }
    }
    if (AsmStr == "frndint" && Call.getType()->isX86_FP80Ty() &&
        Call.arg_size() == 1 &&
        Call.getArgOperand(0)->getType()->isX86_FP80Ty() &&
        Constraints == "=&{st},0,~{dirflag},~{fpsr},~{flags}") {
      const std::string Result =
          ResultLive ? Name : freshVar("x87_unused_integer");
      if (!ResultLive) {
        emitIndent(Indent);
        OS << "long double " << Result << ";\n";
      }
      emitIndent(Indent);
      OS << "__asm__ volatile(\"frndint\" : \"=&t\"(" << Result << ") : \"0\"("
         << valueStr(Call.getArgOperand(0)) << ") : \"cc\");\n";
      return true;
    }
    auto X87Operand = [&](unsigned Index) -> std::string {
      const llvm::Value *Arg = Call.getArgOperand(Index);
      if (const auto *Cast = llvm::dyn_cast<llvm::BitCastInst>(Arg);
          Cast && Cast->getSrcTy()->isIntegerTy(80) &&
          Cast->getDestTy()->isX86_FP80Ty()) {
        const std::string Temp = freshVar("x87_operand");
        const std::string Bits = freshVar("x87_source");
        emitIndent(Indent);
        OS << "__uint128_t " << Bits << " = " << valueStr(Cast->getOperand(0))
           << ";\n";
        emitIndent(Indent);
        OS << "long double " << Temp << " = 0;\n";
        emitIndent(Indent);
        OS << "__builtin_memcpy(&" << Temp << ", &" << Bits << ", 10);\n";
        return Temp;
      }
      return valueStr(Arg);
    };
    unsigned StatusOperands =
        AsmStr == "fprem\n\tfnstsw $1" || AsmStr == "fprem1\n\tfnstsw $1" ? 2
                                                                          : 0;
    bool StatusPopsST1 = false;
#define NEVERD_X87_VALUE_HELPER(ID, CName, Asm, Operands, PopsST1,             \
                                SamplesStatus)                                 \
  if (SamplesStatus && AsmStr == Asm "\n\tfnstsw $1") {                        \
    StatusOperands = Operands;                                                 \
    StatusPopsST1 = PopsST1;                                                   \
  }
#include "neverd/ir/intrinsics/X86/X87ValueInstructions.def"
    const bool BinaryStatus = StatusOperands == 2;
    const auto *PairType = llvm::dyn_cast<llvm::StructType>(Call.getType());
    if (StatusOperands && PairType && PairType->getNumElements() == 2 &&
        PairType->getElementType(0)->isX86_FP80Ty() &&
        PairType->getElementType(1)->isIntegerTy(16) &&
        Call.arg_size() == StatusOperands &&
        Call.getArgOperand(0)->getType()->isX86_FP80Ty() &&
        (!BinaryStatus || Call.getArgOperand(1)->getType()->isX86_FP80Ty()) &&
        Constraints == x87ValueStatusConstraints(BinaryStatus, StatusPopsST1)) {
      const std::string Dividend = X87Operand(0);
      const std::string Divisor = BinaryStatus ? X87Operand(1) : "";
      const std::string Result =
          ResultLive ? Name : freshVar("x87_unused_pair");
      if (!ResultLive) {
        emitIndent(Indent);
        OS << typeToCLLVM(Call.getType()) << " " << Result << ";\n";
      }
      const llvm::StringRef Mnemonic = llvm::StringRef(AsmStr).take_front(
          llvm::StringRef(AsmStr).find('\n'));
      emitIndent(Indent);
      OS << "__asm__ volatile(\"" << Mnemonic
         << "\\n\\tfnstsw %%ax\" : \"=&t\"(" << Result << ".field_0), \"=a\"("
         << Result << ".field_1) : \"0\"(" << Dividend << ")";
      if (BinaryStatus)
        OS << ", \"u\"(" << Divisor << ")";
      OS << " : " << (StatusPopsST1 ? "\"st(1)\", " : "") << "\"cc\");\n";
      return true;
    }
    if ((AsmStr == "fprem" || AsmStr == "fprem1") &&
        Call.getType()->isX86_FP80Ty() && Call.arg_size() == 2 &&
        Call.getArgOperand(0)->getType()->isX86_FP80Ty() &&
        Call.getArgOperand(1)->getType()->isX86_FP80Ty() &&
        Constraints == "=&{st},0,{st(1)},~{dirflag},~{fpsr},~{flags}") {
      const std::string Dividend = X87Operand(0);
      const std::string Divisor = X87Operand(1);
      const std::string Result =
          ResultLive ? Name : freshVar("x87_unused_remainder");
      if (!ResultLive) {
        emitIndent(Indent);
        OS << "long double " << Result << ";\n";
      }
      const llvm::CallInst *Status = nullptr;
      const llvm::Instruction *Next = Call.getNextNode();
      while (Next && (llvm::isa<llvm::BitCastInst>(Next) ||
                      llvm::isa<llvm::DbgInfoIntrinsic>(Next)))
        Next = Next->getNextNode();
      if (const auto *Candidate =
              llvm::dyn_cast_or_null<llvm::CallInst>(Next)) {
        const auto *StatusAsm =
            llvm::dyn_cast<llvm::InlineAsm>(Candidate->getCalledOperand());
        if (StatusAsm && !Candidate->use_empty() &&
            Candidate->getType()->isIntegerTy(16) &&
            Candidate->arg_size() == 0 &&
            StatusAsm->getAsmString() == "fnstsw $0" &&
            StatusAsm->getConstraintString() ==
                "={ax},~{dirflag},~{fpsr},~{flags}")
          Status = Candidate;
      }
      emitIndent(Indent);
      OS << "__asm__ volatile(\"" << AsmStr;
      if (Status)
        OS << "\\n\\tfnstsw %%ax";
      OS << "\" : \"=&t\"(" << Result << ")";
      if (Status)
        OS << ", \"=a\"(" << getName(Status) << ")";
      OS << " : \"0\"(" << Dividend << "), \"u\"(" << Divisor
         << ") : \"cc\");\n";
      if (Status)
        CapturedX87StatusCalls.insert(Status);
      return true;
    }
    bool KnownBinaryValue = false, PopsSecondInput = false;
#define NEVERD_X87_VALUE_HELPER(ID, CName, Asm, Operands, PopsST1,             \
                                SamplesStatus)                                 \
  if (Operands == 2 && AsmStr == Asm) {                                        \
    KnownBinaryValue = true;                                                   \
    PopsSecondInput = PopsST1;                                                 \
  }
#include "neverd/ir/intrinsics/X86/X87ValueInstructions.def"
    const std::string BinaryConstraints =
        PopsSecondInput
            ? "=&{st},0,{st(1)},~{st(1)},~{dirflag},~{fpsr},~{flags}"
            : "=&{st},0,{st(1)},~{dirflag},~{fpsr},~{flags}";
    if (KnownBinaryValue && Call.getType()->isX86_FP80Ty() &&
        Call.arg_size() == 2 &&
        Call.getArgOperand(0)->getType()->isX86_FP80Ty() &&
        Call.getArgOperand(1)->getType()->isX86_FP80Ty() &&
        Constraints == BinaryConstraints) {
      const std::string Left = X87Operand(0), Right = X87Operand(1);
      const std::string Result =
          ResultLive ? Name : freshVar("x87_unused_value");
      emitIndent(Indent);
      if (!ResultLive)
        OS << "long double " << Result << ";\n";
      OS << "__asm__ volatile(\"" << AsmStr << "\" : \"=&t\"(" << Result
         << ") : \"0\"(" << Left << "), \"u\"(" << Right
         << ") : " << (PopsSecondInput ? "\"st(1)\", " : "") << "\"cc\");\n";
      return true;
    }
    if (AsmStr == "fnstsw $0" && Call.getType()->isIntegerTy(16) &&
        Call.arg_size() == 0 &&
        Constraints == "={ax},~{dirflag},~{fpsr},~{flags}") {
      if (CapturedX87StatusCalls.count(&Call))
        return true;
      emitIndent(Indent);
      if (ResultLive)
        OS << "__asm__ volatile(\"fnstsw %%ax\" : \"=a\"(" << Name
           << ") : : \"cc\");\n";
      else
        OS << "__asm__ volatile(\"fnstsw %%ax\" : : : \"ax\", "
              "\"cc\");\n";
      return true;
    }
    if (Call.getType()->isVoidTy() && Call.arg_size() == 0) {
      // x87 state instructions keep their register-stack clobbers in C, so
      // the C compiler holds no x87 value in a register across them either.
      const auto Text = llvm::StringRef(AsmStr);
      const bool FreePop = Text.starts_with("ffreep %st(");
      const unsigned RegisterOffset = FreePop ? 11 : 10;
      const bool IsFree =
          (FreePop || Text.starts_with("ffree %st(")) &&
          Text.size() == RegisterOffset + 2 && Text[RegisterOffset] >= '0' &&
          Text[RegisterOffset] <= '7' && Text[RegisterOffset + 1] == ')';
      std::optional<X87StateEffect> Effect;
      if (AsmStr == intrinsicAsmMnemonic(Intrinsic::X87Fninit))
        Effect = X87StateEffect::Reset;
      else if (IsFree ||
               AsmStr == intrinsicAsmMnemonic(Intrinsic::X87Fincstp) ||
               AsmStr == intrinsicAsmMnemonic(Intrinsic::X87Fdecstp))
        Effect = X87StateEffect::Stack;
      else if (AsmStr == intrinsicAsmMnemonic(Intrinsic::X87Wait) ||
               AsmStr == intrinsicAsmMnemonic(Intrinsic::X87Fnclex))
        Effect = X87StateEffect::Status;
      if (Effect && x87StateEffectOf(Constraints) == Effect) {
        for (Intrinsic Id :
             {Intrinsic::X87Fninit, Intrinsic::X87Fnclex, Intrinsic::X87Wait})
          if (AsmStr == intrinsicAsmMnemonic(Id)) {
            emitIndent(Indent);
            OS << renderX87NativeState(*x87NativeStateOfIntrinsic(Id));
            return true;
          }
        std::string Template = AsmStr;
        if (IsFree)
          Template.insert(FreePop ? 7 : 6, "%");
        emitIndent(Indent);
        OS << "__asm__ volatile(\"" << Template
           << "\" ::: " << x87StateCClobbers(*Effect) << ");\n";
        return true;
      }
    }
  }

  if (auto Stos = classifyX86RepStos(Opts.TheArch, Call)) {
    if (Stos->Dir == X86RepStos::Forward &&
        writeFlatStringRoutine(Call, false, Stos->ElementBytes, Indent))
      return true;
    // Unsigned address arithmetic also models the final (possibly wrapping)
    // register update without creating an out-of-bounds C pointer. Byte stores
    // preserve little-endian values and avoid alignment/aliasing assumptions.
    const std::string Dst = freshVar("stos_dst");
    const std::string Count = freshVar("stos_count");
    const std::string Value = freshVar("stos_value");
    const std::string Backward = freshVar("stos_backward");
    const std::string AddrTy =
        "uint" + std::to_string(Stos->AddressBits) + "_t";
    emitIndent(Indent);
    OS << "{\n";
    emitIndent(Indent + 1);
    OS << AddrTy << " " << Dst << " = (" << AddrTy << ")(uintptr_t)("
       << valueStr(Call.getArgOperand(0)) << ");\n";
    emitIndent(Indent + 1);
    OS << AddrTy << " " << Count << " = " << valueStr(Call.getArgOperand(1))
       << ";\n";
    emitIndent(Indent + 1);
    OS << "uint" << Stos->ElementBytes * 8 << "_t " << Value << " = "
       << valueStr(Call.getArgOperand(2)) << ";\n";
    emitIndent(Indent + 1);
    OS << "int " << Backward << " = "
       << (Stos->Dir == X86RepStos::Dynamic
               ? "(" + valueStr(Call.getArgOperand(3)) + ") != 0"
           : Stos->Dir == X86RepStos::Backward ? "1"
                                               : "0")
       << ";\n";
    emitIndent(Indent + 1);
    OS << "while (" << Count << " != 0) {\n";
    for (unsigned Byte = 0; Byte < Stos->ElementBytes; ++Byte) {
      emitIndent(Indent + 2);
      OS << "((unsigned char*)(uintptr_t)" << Dst << ")[" << Byte
         << "] = (unsigned char)(" << Value << " >> " << Byte * 8 << ");\n";
    }
    emitIndent(Indent + 2);
    OS << Dst << " = " << Backward << " ? " << Dst << " - "
       << Stos->ElementBytes << " : " << Dst << " + " << Stos->ElementBytes
       << ";\n";
    emitIndent(Indent + 2);
    OS << "--" << Count << ";\n";
    emitIndent(Indent + 1);
    OS << "}\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
      llvm::StringRef(AsmStr).contains("rep stos"))
    llvm::report_fatal_error("unsupported REP STOS inline assembly contract");

  if (auto Movs = classifyX86RepMovs(Opts.TheArch, Call)) {
    if (Movs->Dir == X86RepMovs::Forward &&
        writeFlatStringRoutine(Call, true, Movs->ElementBytes, Indent))
      return true;
    // The processor reads each element whole before it writes it, so an
    // overlapping copy repeats what it already wrote, as `rep movsb` does
    // forward over a destination one byte past its source.
    const std::string Src = freshVar("movs_src");
    const std::string Dst = freshVar("movs_dst");
    const std::string Count = freshVar("movs_count");
    const std::string Backward = freshVar("movs_backward");
    const std::string Element = freshVar("movs_element");
    const std::string AddrTy =
        "uint" + std::to_string(Movs->AddressBits) + "_t";
    emitIndent(Indent);
    OS << "{\n";
    emitIndent(Indent + 1);
    OS << AddrTy << " " << Src << " = (" << AddrTy << ")(uintptr_t)("
       << valueStr(Call.getArgOperand(0)) << ");\n";
    emitIndent(Indent + 1);
    OS << AddrTy << " " << Dst << " = (" << AddrTy << ")(uintptr_t)("
       << valueStr(Call.getArgOperand(1)) << ");\n";
    emitIndent(Indent + 1);
    OS << AddrTy << " " << Count << " = " << valueStr(Call.getArgOperand(2))
       << ";\n";
    emitIndent(Indent + 1);
    OS << "int " << Backward << " = "
       << (Movs->Dir == X86RepMovs::Dynamic
               ? "(" + valueStr(Call.getArgOperand(3)) + ") != 0"
           : Movs->Dir == X86RepMovs::Backward ? "1"
                                               : "0")
       << ";\n";
    emitIndent(Indent + 1);
    OS << "while (" << Count << " != 0) {\n";
    emitIndent(Indent + 2);
    OS << "unsigned char " << Element << "[" << Movs->ElementBytes << "];\n";
    for (unsigned Byte = 0; Byte < Movs->ElementBytes; ++Byte) {
      emitIndent(Indent + 2);
      OS << Element << "[" << Byte << "] = ((const unsigned char*)(uintptr_t)"
         << Src << ")[" << Byte << "];\n";
    }
    for (unsigned Byte = 0; Byte < Movs->ElementBytes; ++Byte) {
      emitIndent(Indent + 2);
      OS << "((unsigned char*)(uintptr_t)" << Dst << ")[" << Byte
         << "] = " << Element << "[" << Byte << "];\n";
    }
    for (const std::string *Address : {&Src, &Dst}) {
      emitIndent(Indent + 2);
      OS << *Address << " = " << Backward << " ? " << *Address << " - "
         << Movs->ElementBytes << " : " << *Address << " + "
         << Movs->ElementBytes << ";\n";
    }
    emitIndent(Indent + 2);
    OS << "--" << Count << ";\n";
    emitIndent(Indent + 1);
    OS << "}\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  // An intrinsic in place of a MOVS this contract does not prove would take
  // its operands in the constraints' order (source first), which no copy
  // intrinsic does.
  if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
      llvm::StringRef(AsmStr).contains("rep movs"))
    llvm::report_fatal_error("unsupported REP MOVS inline assembly contract");

  std::vector<std::string> ArgStrs;
  for (unsigned I = 0; I < Call.arg_size(); ++I)
    ArgStrs.push_back(valueStr(Call.getArgOperand(I)));

  if (auto Memory = renderAArch64AddressMemoryCall(
          Opts.TheArch, Call, Name, ResultLive, ArgStrs,
          [&](uint32_t Word) { return AArch64MemoryHelpers.at(Word); })) {
    emitIndent(Indent);
    OS << Memory->Code;
    return true;
  }
  if (auto Writeback = renderAArch64WritebackMemoryCall(
          Opts.TheArch, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << Writeback->Code;
    return true;
  }
  if (auto AuthenticatedLoad = renderAArch64PAuthLoadCall(
          Opts.TheArch, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << AuthenticatedLoad->Code;
    return true;
  }
  if (auto Flags =
          renderX86FlagsCall(Opts.TheArch, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << Flags->Code;
    HasCIntrinsics |= Flags->SetIntrinsics;
    return true;
  }
  if (auto Segment = renderX86SegmentMoveCall(Opts.TheArch, Call, Name,
                                              ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << *Segment;
    return true;
  }
  if (auto Descriptor = renderX86DescriptorStateCall(
          Opts.TheArch, Opts.Format, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << Descriptor->Code;
    HasCIntrinsics |= Descriptor->SetIntrinsics;
    return true;
  }
  if (auto System = renderX86ScalarSystemCall(Opts.TheArch, Opts.Format, Call,
                                              Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << System->Code;
    HasCIntrinsics |= System->SetIntrinsics;
    return true;
  }
  if (auto SystemRegister = renderX86SystemRegisterCall(
          Opts.TheArch, Opts.Format, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << SystemRegister->Code;
    HasCIntrinsics |= SystemRegister->SetIntrinsics;
    return true;
  }
  if (auto Amx = renderX86AmxCall(Opts.TheArch, Call, ArgStrs, Name, ResultLive,
                                  typeToCLLVM(Call.getType()))) {
    emitIndent(Indent);
    OS << *Amx;
    return true;
  }
  if (auto FourSource =
          renderX86FourSourceCall(Opts.TheArch, Call, ArgStrs, Name, ResultLive,
                                  typeToCLLVM(Call.getType()))) {
    emitIndent(Indent);
    OS << *FourSource;
    return true;
  }
  if (auto Compact =
          renderX86CompactCall(Opts.TheArch, Call, ArgStrs, Name, ResultLive,
                               typeToCLLVM(Call.getType()))) {
    emitIndent(Indent);
    OS << *Compact;
    return true;
  }
  if (auto Atomic = renderX86APXAtomicCall(Opts.TheArch, Call, Name, ResultLive,
                                           ArgStrs)) {
    emitIndent(Indent);
    OS << *Atomic;
    return true;
  }
  if (const auto Pair = i386SegmentPairCall(Opts.TheArch, Call)) {
    emitIndent(Indent);
    if (ResultLive)
      OS << Name << " = ";
    OS << "__extension__ ({ "
       << renderI386SegmentPair(*Pair, ArgStrs.at(0), ArgStrs.at(1),
                                ArgStrs.at(2), ArgStrs.at(3),
                                freshVar("old_pair"))
       << "; });\n";
    return true;
  }
  if (const auto Plan = x86AtomicRmwCallPlan(Opts.TheArch, Call)) {
    emitIndent(Indent);
    if (ResultLive)
      OS << Name << " = ";
    OS << renderX86AtomicRmw(*Plan, ArgStrs.at(0), ArgStrs.at(1)) << ";\n";
    return true;
  }
  if (auto NativeCall =
          renderX64CallRCX(Opts.TheArch, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << *NativeCall;
    return true;
  }
  if (const auto P = x86BoundCallPlan(Opts.TheArch, Call)) {
    emitIndent(Indent);
    OS << renderX86Bound(*P, ArgStrs.at(0), ArgStrs.at(1)) << ";\n";
    return true;
  }
  if (auto BoundedLeaf = renderX86BoundedLeafCall(Opts.TheArch, Call, Name,
                                                  ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << *BoundedLeaf;
    return true;
  }
  if (auto Sgx =
          renderX86SgxCall(Opts.TheArch, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << *Sgx;
    return true;
  }
  if (HasInterruptedEntry && Call.getParent()->isEntryBlock())
    if (const auto Reg = x86LinuxEntryRegister(Opts.TheArch, Call)) {
      if (ResultLive) {
        emitIndent(Indent);
        OS << Name << " = " << x64InterruptedValue(*Reg) << ";\n";
      }
      return true;
    }
  if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
      Opts.Format == BinaryFormat::ELF && Call.getParent()->isEntryBlock() &&
      x86LinuxEntryRegister(Opts.TheArch, Call)) {
    auto *First = &Call;
    for (unsigned N = 0; N < X86EntryWord::Registers; ++N) {
      auto *Prev = llvm::dyn_cast_or_null<llvm::CallInst>(First->getPrevNode());
      if (!Prev || !x86LinuxEntryRegister(Opts.TheArch, *Prev))
        break;
      First = Prev;
    }
    llvm::SmallVector<X86EntryWord, X86EntryWord::Registers> Words;
    for (auto *I = First; I && Words.size() <= X86EntryWord::Registers;
         I = llvm::dyn_cast_or_null<llvm::CallInst>(I->getNextNode())) {
      const auto Reg = x86LinuxEntryRegister(Opts.TheArch, *I);
      if (!Reg)
        break;
      if (ReturnsNoValue && !isCallResultLive(Analysis, I)) {
        Words.clear();
        break;
      }
      Words.push_back(
          {*Reg, I->getType()->getIntegerBitWidth() / 8, getName(I)});
    }
    if (auto Capture = renderX86EntryWords(Opts.TheArch, Words)) {
      if (First == &Call)
        writeCIndentedSnippet(OS.stream(), *Capture, Indent);
      return true;
    }
  }
  if (auto SystemState = renderX86SystemStateCall(Opts.TheArch, Call, Name,
                                                  ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << *SystemState;
    return true;
  }
  if (auto Transfer =
          renderX86ReturnTransferCall(Opts.TheArch, Call, ArgStrs)) {
    // Nothing runs after the jump: the return LLVM keeps after it, so no
    // caller's continuation reads as dead, is not the source's.
    writeCIndentedSnippet(OS.stream(), *Transfer, Indent);
    emitIndent(Indent);
    OS << "__builtin_unreachable();\n";
    AfterCxxThrow = true;
    return true;
  }

  if (auto Virtualization = renderX86VirtualizationCall(
          Opts.TheArch, Call, Name, ResultLive, ArgStrs)) {
    emitIndent(Indent);
    OS << *Virtualization;
    return true;
  }

  if (auto Transfer =
          renderX86LinuxStackTransfer(Opts.TheArch, Call, Name, ArgStrs)) {
    emitIndent(Indent);
    OS << Transfer->Code;
    return true;
  }
  if (auto Prefetch = renderX86PrefetchCall(Opts.TheArch, Call, ArgStrs)) {
    emitIndent(Indent);
    OS << Prefetch->Code;
    return true;
  }
  if (auto Random = renderX86RandomCall(Opts.TheArch, Call, Name, ResultLive)) {
    emitIndent(Indent);
    OS << Random->Code;
    return true;
  }

  auto Render =
      renderInlineAsm(Opts.TheArch, AsmStr, Call.getType()->isStructTy(), Name,
                      ResultLive, ArgStrs, IA->getConstraintString());

  emitIndent(Indent);
  OS << Render.Code;
  if (Render.SetIntrinsics)
    HasCIntrinsics = true;
  return true;
}

namespace {
/// The object an integer address points into and its byte offset there: a
/// pointer converted to an integer, or a number (no object), plus
/// constants.
std::optional<std::pair<const llvm::Value *, int64_t>>
addressParts(const llvm::Value *Address, const llvm::DataLayout &Layout,
             unsigned Depth = 0) {
  if (Depth > 16)
    return std::nullopt;
  if (const auto *Number = llvm::dyn_cast<llvm::ConstantInt>(Address))
    return std::pair{static_cast<const llvm::Value *>(nullptr),
                     static_cast<int64_t>(Number->getZExtValue())};
  if (const auto *Integer = llvm::dyn_cast<llvm::PtrToIntOperator>(Address)) {
    const llvm::Value *Pointer = Integer->getPointerOperand();
    llvm::APInt Offset(Layout.getIndexTypeSizeInBits(Pointer->getType()), 0);
    const llvm::Value *Base = Pointer->stripAndAccumulateConstantOffsets(
        Layout, Offset, /*AllowNonInbounds=*/true);
    return std::pair{Base, Offset.getSExtValue()};
  }
  if (const auto *Sum = llvm::dyn_cast<llvm::BinaryOperator>(Address);
      Sum && (Sum->getOpcode() == llvm::Instruction::Add ||
              Sum->getOpcode() == llvm::Instruction::Sub))
    for (unsigned I = 0; I < 2; ++I)
      if (const auto *Step =
              llvm::dyn_cast<llvm::ConstantInt>(Sum->getOperand(1 - I));
          Step && (I == 0 || Sum->getOpcode() == llvm::Instruction::Add))
        if (auto Parts = addressParts(Sum->getOperand(I), Layout, Depth + 1)) {
          const int64_t Delta = Step->getSExtValue();
          Parts->second +=
              Sum->getOpcode() == llvm::Instruction::Add ? Delta : -Delta;
          return Parts;
        }
  return std::nullopt;
}
} // namespace

bool LLVMCWriter::writeFlatStringRoutine(const llvm::CallInst &Call, bool Movs,
                                         unsigned Element, int Indent) {
  const llvm::Value *Count = Call.getArgOperand(Movs ? 2 : 1);
  std::optional<uint64_t> Bytes;
  if (const auto *Number = llvm::dyn_cast<llvm::ConstantInt>(Count))
    if (!(Bytes = c_memory::elementBytes(Number->getZExtValue(), Element)))
      return false;
  std::string Text;
  if (Movs) {
    // Two addresses into one object, or two numbers, that far apart.
    const llvm::DataLayout &Layout = Call.getModule()->getDataLayout();
    const auto Source = addressParts(Call.getArgOperand(0), Layout);
    const auto Destination = addressParts(Call.getArgOperand(1), Layout);
    if (!Bytes || !Source || !Destination ||
        Source->first != Destination->first)
      return false;
    const auto Low = std::min(Source->second, Destination->second);
    const auto High = std::max(Source->second, Destination->second);
    if (static_cast<uint64_t>(High) - static_cast<uint64_t>(Low) < *Bytes)
      return false;
    Text = c_memory::copyCall(valueStr(Call.getArgOperand(1)),
                              valueStr(Call.getArgOperand(0)),
                              c_memory::byteNumber(*Bytes));
  } else {
    const llvm::Value *Value = Call.getArgOperand(2);
    std::string Fill;
    if (const auto *Number = llvm::dyn_cast<llvm::ConstantInt>(Value)) {
      const auto Byte = c_memory::uniformByte(Number->getZExtValue(), Element);
      if (!Byte)
        return false;
      Fill = c_memory::byteNumber(*Byte);
    } else if (Element == 1) {
      Fill = "(uint8_t)" + c_memory::castOperand(valueStr(Value));
    } else {
      return false;
    }
    std::string Size;
    if (Bytes)
      Size = c_memory::byteNumber(*Bytes);
    else if (Element == 1)
      Size = "(uintptr_t)" + c_memory::castOperand(valueStr(Count));
    else
      return false;
    Text = c_memory::fillCall(valueStr(Call.getArgOperand(0)), Fill, Size);
  }
  emitIndent(Indent);
  OS << Text;
  return true;
}

void LLVMCWriter::writeCallLike(llvm::CallBase &Call, const std::string &Name,
                                int Indent) {
  llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                          &Call);
  if (writeAnalysisDispatchCall(Call, Indent))
    return;
  if (const auto Allocation = llvmc::cStackAllocation(Call)) {
    // Plain alloca has function lifetime on both Clang and GCC. GCC's aligned
    // variant may release at a nested block exit, so align inside extra bytes.
    // Keep the allocation at this call, never in a returning helper or VLA.
    const auto Count = freshVar("allocation_count");
    const auto Offset = freshVar("allocation_offset");
    const std::string IntegerType =
        Allocation->CountBits == 64 ? "uint64_t" : "uint32_t";
    const std::string Max =
        Allocation->CountBits == 64 ? "UINT64_MAX" : "UINT32_MAX";
    const uint64_t Padding = Allocation->Alignment - 1;
    emitIndent(Indent);
    OS << "{ const " << IntegerType << " " << Count << " = "
       << valueStr(Call.getArgOperand(0)) << ";\n";
    if (Allocation->Stride) {
      emitIndent(Indent + 1);
      OS << "if (" << Count << " > (" << Max << " - " << Padding << ") / "
         << Allocation->Stride << ") __builtin_trap();\n";
    }
    emitIndent(Indent + 1);
    OS << Name << " = __builtin_alloca(" << Count << " * " << Allocation->Stride
       << " + " << Padding << ");\n";
    if (Padding) {
      emitIndent(Indent + 1);
      OS << "const " << IntegerType << " " << Offset << " = (-(" << IntegerType
         << ")(uintptr_t)" << Name << ") & " << Padding << ";\n";
      emitIndent(Indent + 1);
      OS << Name << " = (uint8_t*)" << Name << " + " << Offset << ";\n";
    }
    emitIndent(Indent);
    OS << "}\n";
    return;
  }
  if (writeIntrinsicCall(Call, Indent))
    return;
  if (auto *CI = llvm::dyn_cast<llvm::CallInst>(&Call))
    if (writeInlineAsmCall(*CI, Name, Indent))
      return;

  std::string CalleeName;
  if (auto *Callee = Call.getCalledFunction()) {
    const std::string RawCalleeName = Callee->getName().str();
    const char *CN = llvmIntrinsicToCName(RawCalleeName.c_str());
    if (CN) {
      CalleeName = CN;
    } else {
      CalleeName = functionIdentifier(*Callee);
    }
  } else {
    CalleeName = resolveImportCalleeName(Call.getCalledOperand());
    if (CalleeName.empty()) {
      if (std::string Slot = indirectCalleeStr(Call.getCalledOperand());
          !Slot.empty())
        CalleeName = Slot;
      else
        CalleeName = "(" + valueStr(Call.getCalledOperand()) + ")";
    }
  }

  // A throw printed C states again (emitSourceMsvcCxx) is the call it is,
  // in a function whose tables the C lowers, in a thunk the support routine
  // calls, or with the records neverd_eh_msvc_throw_info builds; elsewhere
  // it reads as C++ spells it.
  const auto StatedThrow = [&] {
    const llvm::Function *Caller = Call.getFunction();
    if (!Opts.StructuredExceptionSyntax ||
        Caller->hasFnAttribute(windows_eh_md::MsvcSourceLowered) ||
        Caller->hasFnAttribute(LLVMSourceBody))
      return true;
    if (Call.arg_size() < 2)
      return false;
    // The Win32 runtime takes the address of an object and its ThrowInfo.
    // Throwing that address as C++ would throw a pointer of a different
    // type. A closed C++ frame has already emitted its typed throw, so
    // preserve both arguments of a remaining runtime call.
    if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
        Call.arg_size() == 2 && libraryCallee(Call).Prototype)
      return true;
    const llvm::Value *Info = Call.getArgOperand(1)->stripPointerCasts();
    if (const auto *Cast = llvm::dyn_cast<llvm::PtrToIntInst>(Info))
      Info = Cast->getOperand(0);
    const auto *Made = llvm::dyn_cast<llvm::CallBase>(Info);
    return Made && Made->getCalledFunction() &&
           Made->getCalledFunction()->getName() == "neverd_eh_msvc_throw_info";
  };
  if ((isMsvcCxxThrowCallName(CalleeName) ||
       (Call.getCalledFunction() &&
        isMsvcCxxThrowCallName(Call.getCalledFunction()->getName()))) &&
      !StatedThrow()) {
    emitIndent(Indent);
    OS << "throw";
    if (Call.arg_size() > 0) {
      const llvm::Value *Object = Call.getArgOperand(0);
      const auto *Integer = llvm::dyn_cast<llvm::ConstantInt>(Object);
      if (!llvm::isa<llvm::ConstantPointerNull>(Object) &&
          !(Integer && Integer->isZero()))
        OS << " " << valueStr(Object);
    }
    OS << ";\n";
    AfterCxxThrow = true;
    return;
  }

  const bool NoReturn = callDoesNotReturn(Call);

  emitIndent(Indent);
  bool ResultLive = !Call.getType()->isVoidTy();
  if (ResultLive && NoReturn)
    ResultLive = false;
  else if (ResultLive && llvm::isa<llvm::InvokeInst>(&Call)) {
    // The invoke and its unwind edge remain observable even when only dead
    // register copies consume its result. Do not invent a C assignment then.
    ResultLive = valueFeedsPrintedUse(&Call);
  } else if (ResultLive && ReturnsNoValue) {
    if (auto *CI = llvm::dyn_cast<llvm::CallInst>(&Call))
      ResultLive = isCallResultLive(Analysis, CI);
  }
  if (ResultLive && !ctorThisAddress(Call).empty())
    ResultLive = false;
  if (ResultLive && unreadMsvcThisReturn(Call))
    ResultLive = false;
  // A library routine or another callee that returns nothing, whose result
  // nothing reads, is called alone.
  if (ResultLive && !valueFeedsPrintedUse(&Call)) {
    const LibraryCallee Library = libraryCallee(Call);
    const auto *Source = sourceImportCallee(Call);
    if ((Source && Source->ReturnType->Kind == NdTypeKind::Void) ||
        calleeReturnsNothing(Call) ||
        (Library && libc::libcResult(Library.Name, libcVariant()) ==
                        libc::LibCResult::Void))
      ResultLive = false;
  }
  // A copy into a join prints even where nothing after the join reads it.
  // One that reads this result reads what the call left: an undefined value.
  if (!ResultLive && !NoReturn && !Call.getType()->isVoidTy() &&
      ctorThisAddress(Call).empty())
    UnassignedCallResults.insert(&Call);
  if (ResultLive)
    OS << Name << " = ";
  OS << callExpr(Call, /*Statement=*/!ResultLive) << ";\n";
  if (NoReturn) {
    // The LLVM contract may belong only to this call site, or to a lifted
    // callee whose ordinary C prototype carries no noreturn annotation.
    // Keep the terminated path explicit before suppressing its terminator.
    emitIndent(Indent);
    OS << "__builtin_unreachable();\n";
  }
  AfterCxxThrow = NoReturn;
}

namespace {
/// Whether \p Type, a result of a routine of \p M, is two 32-bit integers
/// whose record has exactly the eight bytes of the integer of twice the
/// width, on a target whose pointers are 32 bits wide.
bool integerRegisterPairType(const llvm::Type *Type, const llvm::Module &M) {
  const auto *Pair = llvm::dyn_cast<llvm::StructType>(Type);
  if (!Pair || Pair->getNumElements() != 2 ||
      !Pair->getElementType(0)->isIntegerTy(32) ||
      !Pair->getElementType(1)->isIntegerTy(32))
    return false;
  const auto &Layout = M.getDataLayout();
  const auto *Shape =
      Layout.getStructLayout(const_cast<llvm::StructType *>(Pair));
  return Layout.getPointerSizeInBits() == 32 && Shape->getSizeInBytes() == 8 &&
         Shape->getElementOffset(1) == 4;
}

bool returnsPairInRegisters(Arch Target) {
  return Target == Arch::ARM || Target == Arch::X86 || Target == Arch::MIPS32 ||
         Target == Arch::MIPS32EL;
}
} // namespace

bool LLVMCWriter::pairResultCarrier(const llvm::Function &Fn) const {
  if (!returnsPairInRegisters(Opts.TheArch) || Opts.PreserveLLVMFunctionTypes ||
      Fn.isIntrinsic() || Fn.getCallingConv() != llvm::CallingConv::C ||
      !integerRegisterPairType(Fn.getReturnType(), *Fn.getParent()))
    return false;
  // The user declares the routine as the user does, and a header or the
  // runtime's tables one this unit only calls.
  if (userDeclaresRoutine(cNameOfGlobal(Fn.getName(), true)))
    return false;
  if (!Fn.isDeclaration())
    return true;
  const std::string Name = functionIdentifier(Fn);
  return !libc::headerFor(Name, Opts.Format) &&
         !libc::libcPrototype(Name, Opts.Format);
}

bool LLVMCWriter::returnsIntegerRegisterPair(const llvm::CallBase &Call) const {
  if (!returnsPairInRegisters(Opts.TheArch))
    return false;
  if (Call.isInlineAsm() || Call.getCallingConv() != llvm::CallingConv::C ||
      analystCallHint(Call))
    return false;
  if (!integerRegisterPairType(Call.getType(), *Call.getModule()))
    return false;
  // A named callee whose two results the unit carries in the integer is
  // declared or defined as returning it.
  if (const llvm::Function *Callee = Call.getCalledFunction();
      Callee && pairResultCarrier(*Callee))
    return true;
  // An indirect call through our integer cast already has a scalar
  // result. For a named call the declaration must establish that fact:
  // a large-file offset is an off64_t even when LLVM split it into words.
  if (!Call.isIndirectCall() ||
      (!Opts.PreserveLLVMFunctionTypes &&
       !resolveImportCalleeName(Call.getCalledOperand()).empty())) {
    const LibraryCallee Library = libraryCallee(Call);
    if (!Library || Library.Prototype ||
        !libc::headersReadWithGnuSource(libcVariant()) ||
        !libc::returnsLargeFileOffset(Library.Name))
      return false;
  }
  return true;
}

std::string LLVMCWriter::indirectCalleeType(const llvm::CallBase &Call,
                                            bool Strict) {
  const auto *Type = Call.getFunctionType();
  std::string Convention;
  switch (Call.getCallingConv()) {
  case llvm::CallingConv::C:
    break;
  case llvm::CallingConv::Win64:
    Convention = Win64CallABI + " ";
    break;
  case llvm::CallingConv::X86_64_SysV:
    Convention = "__attribute__((sysv_abi)) ";
    break;
  case llvm::CallingConv::X86_StdCall:
    Convention = "__attribute__((stdcall)) ";
    break;
  case llvm::CallingConv::X86_FastCall:
    Convention = "__attribute__((fastcall)) ";
    break;
  default:
    if (Strict)
      throw std::runtime_error(
          "unsupported preserved indirect-call convention");
    break;
  }
  if (const auto Attr = Call.getFnAttr(LLVMSourceI386Regparm); Attr.isValid()) {
    if (Opts.TheArch != Arch::X86 || Type->isVarArg() ||
        Call.getCallingConv() != llvm::CallingConv::C)
      throw std::runtime_error("invalid i386 register-prefix call");
    Convention =
        i386RegparmAttribute(Attr.getValueAsString(), Type->getNumParams());
  }
  if (Call.hasFnAttr(LLVMWin64WordPairCall)) {
    const auto *Pair = llvm::dyn_cast<llvm::StructType>(Type->getReturnType());
    if (Opts.TheArch != Arch::X64 || Opts.Format != BinaryFormat::COFF ||
        (Call.getCallingConv() != llvm::CallingConv::C &&
         Call.getCallingConv() != llvm::CallingConv::Win64) ||
        !Pair || Pair->getNumElements() != 2 ||
        !Pair->getElementType(0)->isIntegerTy(64) ||
        !Pair->getElementType(1)->isIntegerTy(64) || Type->isVarArg() ||
        Type->getNumParams() != 1 ||
        (!Type->getParamType(0)->isIntegerTy(64) &&
         !Type->getParamType(0)->isPointerTy()))
      throw std::runtime_error("invalid Win64 register-pair call signature");
    Convention = "__attribute__((swiftcall)) ";
  }
  // A typed member's callee takes its type's parameters, which its calls
  // pass (printedCallArgLimit).
  unsigned Params = Type->getNumParams();
  if (const std::optional<unsigned> Typed = typedSlotParamCount(Call))
    Params = std::min(Params, *Typed);
  // The ordinary source projection can omit trailing unknown/live-in
  // arguments. Its cast must describe the same argument list it prints.
  if (!Strict)
    Params = std::min(Params, printedCallArgLimit(Call, {}));
  std::string Parameters;
  for (unsigned I = 0; I < Params; ++I) {
    if (!Parameters.empty())
      Parameters += ", ";
    Parameters += sourceScalarType(
        Type->getParamType(I),
        Call.getAttributes().hasParamAttr(I, LLVMSourceSignedParameter));
  }
  if (Type->isVarArg()) {
    // C before C23 names no variadic type without a fixed parameter; shown
    // C leaves such a callee unprototyped.
    if (!Parameters.empty())
      Parameters += ", ...";
    else if (Strict)
      throw std::runtime_error(
          "C variadic indirect call lacks a fixed parameter");
  } else if (Parameters.empty()) {
    Parameters = "void";
  }
  return (returnsIntegerRegisterPair(Call)
              ? std::string("uint64_t")
              : sourceScalarType(Type->getReturnType(),
                                 Call.hasFnAttr(LLVMSourceSignedResult))) +
         " (" + Convention + "*)(" + Parameters + ")";
}

namespace {
void checkSourceCallCarriers(const llvm::CallBase &Call,
                             const SourceFunctionTypeHint &Signature) {
  std::string Diagnostic;
  const bool Hidden = Signature.ReturnLocation.Kind ==
                      SourceABICarrierKind::IndirectResultPointer;
  if (!validateSourceABI(Signature, Diagnostic) ||
      (Hidden && !Signature.MIPSRecords))
    throw std::runtime_error(c_detail::kInvalidSourceRecordABI.str());
  if (Call.getType() != llvmSourceCallResultType(Call.getContext(), Signature))
    throw std::runtime_error("The call-site source result carrier changed");
  if (Signature.MIPSRecords) {
    const auto Pieces = sourceABIParameters(Signature);
    const auto Arguments =
        llvmMIPSRecordArguments(Call.getContext(), Signature, Pieces);
    if (!Call.hasFnAttr(LLVMMIPSRecordCall) ||
        Call.arg_size() != Arguments.size() + unsigned(Hidden) ||
        Call.hasRetAttr(llvm::Attribute::InReg) !=
            !Signature.ReturnComponents.empty())
      throw std::runtime_error("The MIPS record call lost its ABI carriers");
    if (Hidden) {
      auto *Storage = Call.getParamStructRetType(0);
      if (!Storage || !Call.getArgOperand(0)->getType()->isPointerTy() ||
          Call.getModule()->getDataLayout().getTypeAllocSize(Storage) !=
              Signature.ReturnType->Size ||
          Call.getParamAlign(0) != llvm::Align(Signature.ReturnType->Alignment))
        throw std::runtime_error(c_detail::kInvalidSourceRecordABI.str());
    }
    for (const auto &[I, Argument] : llvm::enumerate(Arguments))
      if (Call.getArgOperand(I + unsigned(Hidden))->getType() !=
              Argument.Type ||
          Call.paramHasAttr(I + unsigned(Hidden), llvm::Attribute::InReg) !=
              Argument.InReg)
        throw std::runtime_error("A MIPS record component changed ABI class");
    return;
  }
  if (Call.arg_size() != Signature.Parameters.size())
    throw std::runtime_error(
        "The call-site source declaration lost its complete operands");
  for (unsigned I = 0; I < Call.arg_size(); ++I)
    if (Call.getArgOperand(I)->getType() !=
        llvmSourceCallValueType(
            Call.getContext(), sourceCallParameterType(Signature.Parameters[I]),
            true))
      throw std::runtime_error("A call-site source argument carrier changed");
}
} // namespace

TypeRef LLVMCWriter::mipsRecordScalarOperand(const llvm::CallBase &Call,
                                             unsigned Index) const {
  const auto *Edited = analystCallHint(Call);
  const auto *Direct = Call.getCalledFunction();
  const auto Native =
      !Edited && Direct ? mipsRecordDeclaration(*Direct) : std::nullopt;
  const auto *S = Edited ? &Edited->Signature : Native ? &*Native : nullptr;
  if (!S || !S->MIPSRecords)
    return {};
  if (S->ReturnLocation.Kind == SourceABICarrierKind::IndirectResultPointer) {
    if (!Index)
      return {};
    --Index;
  }
  const auto Pieces = sourceABIParameters(*S);
  const auto Args = llvmMIPSRecordArguments(Call.getContext(), *S, Pieces);
  if (Index >= Args.size() || !Args[Index].PieceCount)
    return {};
  const auto &P = S->Parameters[Pieces[Args[Index].FirstPiece].ParameterIndex];
  return P.Type->Kind == NdTypeKind::Struct && !P.Type->IsEnum ? TypeRef{}
                                                               : P.Type;
}

const SourceCallTypeHint *
LLVMCWriter::analystCallHint(const llvm::CallBase &Call) const {
  const auto *Node = Call.getMetadata("neverd.source.analyst-call");
  if (!Node || !Opts.CallTypes)
    return nullptr;
  if (Node->getNumOperands() != 2)
    throw std::runtime_error("Invalid call-site source identity metadata");
  const auto *Address =
      llvm::mdconst::dyn_extract<llvm::ConstantInt>(Node->getOperand(0));
  const auto *Sequence =
      llvm::mdconst::dyn_extract<llvm::ConstantInt>(Node->getOperand(1));
  if (!Address || !Sequence || Address->getBitWidth() != 64 ||
      Sequence->getBitWidth() != 32)
    throw std::runtime_error("Invalid call-site source identity");
  const SourceCallTypeHint *Found = nullptr;
  for (const auto &[Id, Hint] : *Opts.CallTypes)
    if (Hint.AnalystSite &&
        Hint.AnalystSite->Instruction == Address->getZExtValue() &&
        Hint.AnalystSite->Sequence == Sequence->getSExtValue()) {
      if (Found)
        throw std::runtime_error(
            "The call-site source identity became ambiguous");
      Found = &Hint;
    }
  if (!Found)
    throw std::runtime_error(
        "The call-site source declaration lost its original occurrence");
  checkSourceCallCarriers(Call, Found->Signature);
  return Found;
}

std::string
LLVMCWriter::preservedIndirectCalleeStr(const llvm::CallBase &Call) {
  // Opaque LLVM pointers do not carry a C function-pointer type. The call
  // instruction owns the exact result, parameter widths and convention.
  std::string Type = indirectCalleeType(Call, /*Strict=*/true);
  if (const auto *Hint = analystCallHint(Call)) {
    // The call passes and returns these by value, which takes their
    // definitions, however else the unit only points to them.
    noteRecordValue(Hint->Signature.ReturnType);
    for (const auto &Parameter : Hint->Signature.Parameters)
      noteRecordValue(Parameter.Type);
    std::string Params;
    const unsigned Fixed = Hint->AnalystFixedCount < 0
                               ? Hint->Signature.Parameters.size()
                               : Hint->AnalystFixedCount;
    if (!Fixed)
      Params = "void";
    for (unsigned I = 0; I < Fixed; ++I) {
      if (I)
        Params += ", ";
      Params += declarationToC(
          (sourceCallParameterType(Hint->Signature.Parameters[I])), "");
    }
    if (Hint->AnalystFixedCount >= 0)
      Params += ", ...";
    const std::string Convention =
        Call.getCallingConv() == llvm::CallingConv::Win64 ? Win64CallABI + " "
                                                          : "";
    Type = declarationToC(Hint->Signature.ReturnType,
                          "(" + Convention + "*)(" + Params + ")");
  }
  if (const auto Authentication =
          llvmAArch64AuthenticatedCall(Call, Opts.TheArch))
    return retainCallSiteCType(Call, Type,
                               aarch64PAuthAuthenticatedCalleeC(
                                   Type, valueStr(Call.getCalledOperand()),
                                   std::to_string(Authentication->Key),
                                   valueStr(Authentication->Modifier)));
  std::string Callee =
      "((" + Type + ")(" + valueStr(Call.getCalledOperand()) + "))";
  if (Opts.TheArch == Arch::AArch64 && Call.isIndirectCall())
    Callee = aarch64PAuthRawCalleeC(Callee);
  return retainCallSiteCType(Call, Type, Callee);
}

std::string LLVMCWriter::aarch64ResultCallText(const llvm::CallBase &Call) {
  const auto Refuse = [](llvm::StringRef Why) {
    throw std::invalid_argument(
        ("AArch64 result storage in X8 has no C form: " + Why).str());
  };
  const unsigned Count = Call.arg_size();
  // The routine passes every argument in a register, where a variadic
  // callee takes its variadic arguments on Apple's stack. A call that
  // passes nothing past the callee's fixed parameters but the storage calls
  // it as a callee of those parameters alone is called, on either
  // convention.
  if ((Call.getFunctionType()->isVarArg() &&
       Count > Call.getFunctionType()->getNumParams() + 1) ||
      Call.hasOperandBundles())
    Refuse("a call that passes it is variadic or authenticated");
  if (Count == 0 ||
      (!Call.getArgOperand(Count - 1)->getType()->isPointerTy() &&
       !Call.getArgOperand(Count - 1)->getType()->isIntegerTy(64)))
    Refuse("a call passes no pointer for it");
  // The arguments beside it, each as its register carries it.
  std::vector<std::string> Types, Arguments;
  unsigned Integers = 0, Vectors = 0;
  bool StackWords = Opts.Format != BinaryFormat::COFF &&
                    !Call.isIndirectCall() &&
                    !Call.getFunctionType()->isVarArg();
  for (unsigned I = 0; I + 1 < Count; ++I) {
    const llvm::Value *Argument = Call.getArgOperand(I);
    llvm::Type *Type = Argument->getType();
    StackWords &= !Call.paramHasAttr(I, llvm::Attribute::ByVal) &&
                  (Type->isPointerTy() ||
                   (Type->isIntegerTy() && Type->getIntegerBitWidth() <= 64 &&
                    (I < kAArch64CallWithResultIntegerArguments ||
                     Type->isIntegerTy(64))));
    // Each integer argument is a 64-bit word, as the routine reads the last
    // two from the stack: one its callee takes extended does so here too.
    std::string C = typeToCLLVM(Type), Value = valueStr(Argument);
    if (Type->isPointerTy()) {
      ++Integers;
      C = "uint64_t";
      Value = "(uintptr_t)(" + Value + ")";
    } else if (Type->isIntegerTy() && Type->getIntegerBitWidth() <= 64) {
      ++Integers;
      if (Type->getIntegerBitWidth() < 64 &&
          Call.paramHasAttr(I, llvm::Attribute::SExt))
        Value = "(int64_t)(int" +
                std::to_string(
                    std::max(8u, std::bit_ceil(Type->getIntegerBitWidth()))) +
                "_t)(" + Value + ")";
      C = "uint64_t";
    } else if (Type->isIntegerTy(128)) {
      // An even pair, which moving every argument two registers down keeps
      // even.
      Integers = (Integers + 1) / 2 * 2 + 2;
    } else if (Type->isFloatTy() || Type->isDoubleTy() ||
               (Type->isVectorTy() &&
                Type->getPrimitiveSizeInBits().getFixedValue() <= 128)) {
      // A vector register the routine leaves where it is.
      ++Vectors;
    } else {
      Refuse("a call that passes it passes a record or a wide value beside "
             "it");
    }
    Types.push_back(C);
    Arguments.push_back("(" + C + ")(" + Value + ")");
  }
  if ((Integers > kAArch64CallWithResultIntegerArguments && !StackWords) ||
      Vectors > getTargetRegInfo(Opts.TheArch).FPParamRegs.size())
    Refuse("a call that passes it passes beside it more arguments than "
           "registers hold");
  // What the call yields: a scalar or a vector, as the routine leaves the
  // callee's result registers to its caller, or the registers a pair of words
  // (X0 and X1) or of floating values of one type (V0 to V3) fill, which C
  // returns a record of in the same registers.
  const auto Yields = [&](llvm::Type *Type) {
    if (Type->isVoidTy() || Type->isPointerTy() || Type->isFloatTy() ||
        Type->isDoubleTy() ||
        (Type->isIntegerTy() && Type->getIntegerBitWidth() <= 128) ||
        (Type->isVectorTy() &&
         Type->getPrimitiveSizeInBits().getFixedValue() <= 128))
      return true;
    const auto *Record = llvm::dyn_cast<llvm::StructType>(Type);
    if (!Record || Record->getNumElements() == 0)
      return false;
    llvm::Type *First = Record->getElementType(0);
    const bool Words = llvm::all_of(Record->elements(), [](llvm::Type *Field) {
      return Field->isIntegerTy(64) || Field->isPointerTy();
    });
    const bool Floating =
        (First->isFloatTy() || First->isDoubleTy()) &&
        llvm::all_of(Record->elements(),
                     [&](llvm::Type *Field) { return Field == First; });
    return (Words && Record->getNumElements() <= 2) ||
           (Floating && Record->getNumElements() <= 4);
  };
  if (!Yields(Call.getType()))
    Refuse("a call that passes it yields a record");
  // The callee as a call names it: a function, an import's slot, or the
  // code a value holds.
  std::string Callee;
  if (const auto *Function = llvm::dyn_cast<llvm::Function>(
          Call.getCalledOperand()->stripPointerCasts()))
    Callee = functionIdentifier(*Function);
  else if (std::string Import =
               resolveImportCalleeName(Call.getCalledOperand());
           !Import.empty())
    Callee = std::move(Import);
  else
    Callee = aarch64PAuthRawCalleeC(valueStr(Call.getCalledOperand()));
  return aarch64ResultCallC(typeToCLLVM(Call.getType()), Callee,
                            valueStr(Call.getArgOperand(Count - 1)), Types,
                            Arguments, Integers);
}

c_detail::WindowsPrintfCall
LLVMCWriter::printfArguments(const llvm::CallBase &Call, llvm::StringRef Name,
                             unsigned Printed) const {
  const auto *Direct = Call.getCalledFunction();
  if (Opts.Format != BinaryFormat::COFF || Opts.PreserveLLVMFunctionTypes ||
      (Direct && !Direct->isDeclaration()) || userDeclaresRoutine(Name) ||
      Call.getMetadata("neverd.source.analyst-call"))
    return {Printed};
  return c_detail::windowsPrintfCall(
      Img, Name, Printed, [&](size_t I) -> c_detail::PrintfOperand {
        const auto *Arg = Call.getArgOperand(I);
        if (llvm::isa<llvm::UndefValue>(Arg) ||
            Call.getAttributes()
                .getParamAttr(I, LLVMSourceArgumentType)
                .isValid())
          return {};
        const auto *T = Arg->getType();
        const bool Pointer = T->isPointerTy() && !T->getPointerAddressSpace();
        if (!Pointer && !T->isIntegerTy(32) && !T->isIntegerTy(64))
          return {};
        const auto *Bits = Arg;
        if (const auto *Cast = llvm::dyn_cast<llvm::Operator>(Arg);
            Pointer && Cast && Cast->getOpcode() == llvm::Instruction::IntToPtr)
          Bits = Cast->getOperand(0);
        const unsigned Bytes =
            Pointer ? Img->getPointerSize() : (T->isIntegerTy(32) ? 4 : 8);
        std::optional<va_t> Immediate;
        if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Bits);
            CI && CI->getBitWidth() == Bytes * 8)
          Immediate = CI->getZExtValue();
        else if (llvm::isa<llvm::Constant>(Arg) &&
                 Bytes == Img->getPointerSize())
          Immediate = imageDataVA(Arg);
        return {Bytes, Pointer, Immediate};
      });
}

/// The two stack words can be projections of one recorded i64 call
/// result. Do not combine independent reads or remove the conditions
/// imposed by an exact shift or a no-wrap truncation.
static const llvm::CallInst *printfPairResult(const llvm::Value *Low,
                                              const llvm::Value *High) {
  const auto *Lo = llvm::dyn_cast<llvm::TruncInst>(Low);
  const auto *Hi = llvm::dyn_cast<llvm::TruncInst>(High);
  if (!Lo || !Hi || Lo->hasPoisonGeneratingFlags() ||
      Hi->hasPoisonGeneratingFlags())
    return nullptr;
  const auto *Result = llvm::dyn_cast<llvm::CallInst>(Lo->getOperand(0));
  const auto *Shift = llvm::dyn_cast<llvm::BinaryOperator>(Hi->getOperand(0));
  if (!Result || !Result->getType()->isIntegerTy(64) ||
      !Result->getCalledFunction() ||
      Result->getCalledFunction()->isIntrinsic() || !Shift ||
      Shift->getOpcode() != llvm::Instruction::LShr ||
      Shift->hasPoisonGeneratingFlags() || Shift->getOperand(0) != Result)
    return nullptr;
  const auto *Amount = llvm::dyn_cast<llvm::ConstantInt>(Shift->getOperand(1));
  return Amount && Amount->equalsInt(32) ? Result : nullptr;
}

static const llvm::Value *
printfValue(const llvm::Value *Operand,
            const libc::WindowsPrintfArgument &Expected) {
  if (Expected.Bytes == 4 &&
      llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Operand)) {
    const auto *Inner = llvm::cast<llvm::CastInst>(Operand)->getOperand(0);
    if (Inner->getType()->isIntegerTy(32))
      return Inner;
  }
  return Operand;
}

void LLVMCWriter::collectPrintfLoadTypes(const llvm::CallBase &Call) {
  const auto Name = printedCalleeName(Call);
  if (!libc::windowsPrintfRoutine(Name) || sourceImportCallee(Call))
    return;
  const auto Printf =
      printfArguments(Call, Name, printedCallArgLimit(Call, Name));
  for (const auto &Expected : Printf.Tail) {
    const auto *Operand = Call.getArgOperand(Expected.Operand);
    const auto *Load =
        llvm::dyn_cast<llvm::LoadInst>(printfValue(Operand, Expected));
    // Both the load and any extension around it belong exclusively to this
    // argument. Another use might depend on the original unsigned carrier.
    if (!Load || !Load->isSimple() || Load->getPointerAddressSpace() ||
        !Load->getType()->isIntegerTy() || !Operand->hasOneUse() ||
        !Load->hasOneUse() || statedVariableType(Load) ||
        ValueTypes.count(Load) || ValueTexts.count(Load) ||
        Analysis.Inlinable.count(Load) || Analysis.ForwardedLoads.count(Load))
      continue;
    const auto Size = llvmAccessSize(Load->getType());
    const auto Signed = c_detail::printfIntegerSign(Expected, Size);
    if (!Signed)
      continue;
    // Do not replace a named object or a typed record with a raw access.
    const auto *Address = Load->getPointerOperand();
    const auto *Base = llvm::getUnderlyingObject(Address);
    if (!llvm::isa<llvm::Argument, llvm::IntToPtrInst>(Base) ||
        imageDataVA(Address) || typedLoadAccess(*Load) ||
        typedIndexAccess(Address) ||
        frameSlotAccess(Address, Size, false, false))
      continue;
    PrintfLoadTypes[Load] = NdType::makeInt(Size, *Signed);
  }
}

std::string LLVMCWriter::callExpr(const llvm::CallBase &Call, bool Statement) {
  llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                          &Call);
  if (llvmc::cStackAllocation(Call))
    throw std::runtime_error(
        "private C stack allocation cannot be an expression");
  for (const llvm::CallBase *Pending : RenderingCalls)
    if (Pending == &Call)
      return getName(&Call);
  // A call that hands code of no body of this unit AArch64 result storage in
  // X8, as native code passes it where the C is built for AArch64
  // (AArch64ResultStorageC.h).
  if (Opts.TheArch == Arch::AArch64 && callsThroughAArch64ResultRoutine(Call))
    return aarch64ResultCallText(Call);
  RenderingCalls.push_back(&Call);

  const bool Edited = Call.getMetadata("neverd.source.analyst-call") != nullptr;
  if (Edited || Call.hasFnAttr(LLVMMIPSRecordCall)) {
    const auto *Hint = Edited ? analystCallHint(Call) : nullptr;
    const auto *Direct = Edited ? nullptr : Call.getCalledFunction();
    const auto Native = Direct ? mipsRecordDeclaration(*Direct) : std::nullopt;
    const auto *Signature = Native ? &*Native
                            : Hint ? &Hint->Signature
                                   : nullptr;
    if (Call.hasFnAttr(LLVMMIPSRecordCall) && !Signature)
      throw std::runtime_error(
          "The MIPS record call lost its original declaration");
    if (Native)
      checkSourceCallCarriers(Call, *Native);
    std::string Expression = (Direct ? functionIdentifier(*Direct)
                                     : preservedIndirectCalleeStr(Call)) +
                             "(";
    const unsigned Count =
        Signature ? Signature->Parameters.size() : Call.arg_size();
    const auto RecordPieces = Signature && Signature->MIPSRecords
                                  ? sourceABIParameters(*Signature)
                                  : std::vector<SourceABIParameter>{};
    const bool Hidden = Signature && Signature->MIPSRecords &&
                        Signature->ReturnLocation.Kind ==
                            SourceABICarrierKind::IndirectResultPointer;
    const auto RecordArgs =
        Signature && Signature->MIPSRecords
            ? llvmMIPSRecordArguments(Call.getContext(), *Signature,
                                      RecordPieces)
            : llvm::SmallVector<LLVMMIPSRecordArgument, 8>{};
    unsigned Operand = unsigned(Hidden);
    unsigned Physical = 0;
    for (unsigned I = 0; I < Count; ++I) {
      if (I)
        Expression += ", ";
      if (!RecordArgs.empty() &&
          !RecordArgs[Operand - unsigned(Hidden)].PieceCount)
        ++Operand;
      const auto Type =
          Signature
              ? declarationToC(
                    (sourceCallParameterType(Signature->Parameters[I])), "")
              : sourceScalarType(Call.getArgOperand(Operand)->getType(),
                                 Call.getAttributes().hasParamAttr(
                                     Operand, LLVMSourceSignedParameter));
      if (Signature && Signature->MIPSRecords &&
          Signature->Parameters[I].Type->Kind == NdTypeKind::Struct &&
          !Signature->Parameters[I].Components.empty()) {
        const auto &Parameter = Signature->Parameters[I];
        IntegerCallParameter Packed;
        while (Physical < RecordPieces.size() &&
               RecordPieces[Physical].ParameterIndex == I) {
          const auto &Piece = RecordPieces[Physical++];
          const bool FP =
              Call.getArgOperand(Operand)->getType()->isFloatingPointTy();
          // The LLVM operand already holds the low bits of this piece. Its
          // integer storage can be wider than uintptr_t on n32.
          const auto Storage =
              static_cast<uint16_t>(std::bit_ceil(unsigned(Piece.Type->Size)));
          Packed.Pieces.push_back(
              {Operand++, Piece.ByteOffset, Piece.Type->Size, FP, Storage});
        }
        noteRecordValue(Parameter.Type);
        Expression += c_detail::recordCallArgument(
            Type, Packed, Opts.TheArch, [&](const auto &Piece) {
              return valueStr(Call.getArgOperand(Piece.Argument));
            });
        continue;
      }
      if (Signature && Signature->MIPSRecords)
        Physical += mips::isSplitRecordScalar(Signature->Parameters[I]) ? 2 : 1;
      const auto *Argument = Call.getArgOperand(Operand++);
      if (Signature && !Signature->Parameters[I].IndirectByValue &&
          Signature->Parameters[I].Type->Kind == NdTypeKind::Struct)
        Expression += c_detail::sourceRecordValue(
            Signature->Parameters[I].Type, typeToCLLVM(Argument->getType()),
            Type, valueStr(Argument));
      else {
        std::string Projected = "(" + Type + ")(" + valueStr(Argument) + ")";
        const bool Pointer =
            Signature
                ? sourceCallParameterType(Signature->Parameters[I])->Kind ==
                      NdTypeKind::Ptr
                : Argument->getType()->isPointerTy();
        Expression += Pointer
                          ? imagePointerArgument(Argument, std::move(Projected))
                          : std::move(Projected);
      }
    }
    Expression += ")";
    if (Hidden) {
      Expression = llvm::formatv(c_detail::kSourceRecordStore.data(),
                                 declarationToC(Signature->ReturnType, ""),
                                 valueStr(Call.getArgOperand(0)), Expression)
                       .str();
    } else if (Signature && Signature->ReturnType->Kind == NdTypeKind::Struct) {
      llvm::ArrayRef<SourceABIValueLocation> Words;
      if (Signature->MIPSRecords && mips::isByteRecord(Signature->ReturnType))
        Words = Signature->ReturnComponents;
      Expression = c_detail::sourceRecordValue(
          Signature->ReturnType, declarationToC(Signature->ReturnType, ""),
          typeToCLLVM(Call.getType()), Expression, Words,
          archLittleEndian(Opts.TheArch));
    }
    RenderingCalls.pop_back();
    return Expression;
  }

  if (scalarUnary(Call)) {
    const std::string Expr = functionIdentifier(*Call.getCalledFunction()) +
                             "(" + callArgStr(Call.getArgOperand(0), Call, 0) +
                             ")";
    RenderingCalls.pop_back();
    return Expr;
  }

  if (scalarIntegerMinMax(Call) || scalarIntegerSaturation(Call) ||
      scalarIntegerThreeWay(Call)) {
    // An actual function captures each argument once, including when the
    // intrinsic itself is inlined into another rendered expression.
    const std::string Expr =
        functionIdentifier(*Call.getCalledFunction()) + "(" +
        integerPointerOperandStr(Call.getArgOperand(0), &Call, 0) + ", " +
        integerPointerOperandStr(Call.getArgOperand(1), &Call, 1) + ")";
    RenderingCalls.pop_back();
    return Expr;
  }

  if (const auto *Callee = Call.getCalledFunction()) {
    const auto IID = Callee->getIntrinsicID();
    if (IID == llvm::Intrinsic::assume) {
      if (!Callee->isDeclaration() || !llvm::isa<llvm::CallInst>(Call) ||
          Call.arg_size() != 1 ||
          !Call.getArgOperand(0)->getType()->isIntegerTy(1) ||
          !Call.getType()->isVoidTy() || Call.hasOperandBundles())
        throw std::runtime_error("unsupported LLVM assume contract");
      // The conditional evaluates its predicate once. A compiler builtin
      // assume can discard side effects when the predicate was inlined here.
      const std::string Expr = "(" + valueStr(Call.getArgOperand(0)) +
                               " ? (void)0 : __builtin_unreachable())";
      RenderingCalls.pop_back();
      return Expr;
    }
    // A half-precision conversion to or from a fixed-point integer. The
    // instruction takes 1 to 32 or 64 fraction bits and arm_fp16.h's
    // intrinsics 1 to 16, so the instruction itself is written.
    const bool ToFixed = IID == llvm::Intrinsic::aarch64_fcvtzs_fixed ||
                         IID == llvm::Intrinsic::aarch64_fcvtzu_fixed;
    if (ToFixed || IID == llvm::Intrinsic::aarch64_scvtf_fixed ||
        IID == llvm::Intrinsic::aarch64_ucvtf_fixed) {
      auto *Integer = ToFixed                ? Call.getType()
                      : Call.arg_size() == 2 ? Call.getArgOperand(0)->getType()
                                             : nullptr;
      auto *Half = ToFixed ? Call.arg_size() == 2
                                 ? Call.getArgOperand(0)->getType()
                                 : nullptr
                           : Call.getType();
      const auto *Fraction = llvm::dyn_cast_or_null<llvm::ConstantInt>(
          Call.arg_size() == 2 ? Call.getArgOperand(1) : nullptr);
      const unsigned Bits =
          Integer && Integer->isIntegerTy() ? Integer->getIntegerBitWidth() : 0;
      if (Opts.TheArch != Arch::AArch64 || !llvm::isa<llvm::CallInst>(Call) ||
          Call.getFunctionType() != Callee->getFunctionType() ||
          (Bits != 32 && Bits != 64) || !Half || !Half->isHalfTy() ||
          !Fraction || Fraction->isZero() || Fraction->getValue().ugt(Bits))
        throw std::runtime_error(
            "unsupported AArch64 half-precision fixed-point conversion");
      const bool Unsigned = IID == llvm::Intrinsic::aarch64_fcvtzu_fixed ||
                            IID == llvm::Intrinsic::aarch64_ucvtf_fixed;
      const std::string Word = Bits == 64 ? "x" : "w";
      const std::string IntegerType = typeToCLLVM(Integer);
      const std::string Operand = valueStr(Call.getArgOperand(0));
      const std::string Count = std::to_string(Fraction->getZExtValue());
      std::string Expr;
      if (ToFixed)
        Expr = "({ " + IntegerType + " neverd_fixed; __asm__(\"" +
               (Unsigned ? "fcvtzu" : "fcvtzs") + " %" + Word + "0, %h1, #" +
               Count + "\" : \"=r\"(neverd_fixed) : \"w\"((_Float16)(" +
               Operand + "))); neverd_fixed; })";
      else
        Expr = std::string("({ _Float16 neverd_half; __asm__(\"") +
               (Unsigned ? "ucvtf" : "scvtf") + " %h0, %" + Word + "1, #" +
               Count + "\" : \"=w\"(neverd_half) : \"r\"((" + IntegerType +
               ")(" + Operand + "))); neverd_half; })";
      RenderingCalls.pop_back();
      return Expr;
    }
    // The floating-point status and control registers are read and written
    // whole, as MRS and MSR do: the compiler's builtin names the register.
    const bool ReadsStatus = IID == llvm::Intrinsic::aarch64_get_fpsr ||
                             IID == llvm::Intrinsic::aarch64_get_fpcr;
    if (ReadsStatus || IID == llvm::Intrinsic::aarch64_set_fpsr ||
        IID == llvm::Intrinsic::aarch64_set_fpcr) {
      const bool Status = IID == llvm::Intrinsic::aarch64_get_fpsr ||
                          IID == llvm::Intrinsic::aarch64_set_fpsr;
      if (Opts.TheArch != Arch::AArch64 || !llvm::isa<llvm::CallInst>(Call) ||
          Call.getFunctionType() != Callee->getFunctionType() ||
          (ReadsStatus
               ? Call.arg_size() != 0 || !Call.getType()->isIntegerTy(64)
               : Call.arg_size() != 1 || !Call.getType()->isVoidTy() ||
                     !Call.getArgOperand(0)->getType()->isIntegerTy(64)))
        throw std::runtime_error(
            "unsupported AArch64 floating-point register access");
      const std::string Register = Status ? "\"fpsr\"" : "\"fpcr\"";
      std::string Expr =
          ReadsStatus ? "__builtin_arm_rsr64(" + Register + ")"
                      : "__builtin_arm_wsr64(" + Register + ", (uint64_t)(" +
                            valueStr(Call.getArgOperand(0)) + "))";
      RenderingCalls.pop_back();
      return Expr;
    }
    if (IID == llvm::Intrinsic::fshl || IID == llvm::Intrinsic::fshr) {
      funnelShiftType(Call);
      std::string Expr = functionIdentifier(*Callee) + "(";
      for (unsigned I = 0; I < 3; ++I) {
        if (I)
          Expr += ", ";
        Expr += callArgStr(Call.getArgOperand(I), Call, I);
      }
      RenderingCalls.pop_back();
      return Expr + ")";
    }
  }

  std::string CalleeName;
  if (const auto Authentication =
          llvmAArch64AuthenticatedCall(Call, Opts.TheArch)) {
    if (Opts.PreserveLLVMFunctionTypes || needsCallSiteCType(Call))
      CalleeName = preservedIndirectCalleeStr(Call);
    else
      CalleeName = aarch64PAuthAuthenticatedCalleeC(
          indirectCalleeType(Call, /*Strict=*/false),
          valueStr(Call.getCalledOperand()),
          std::to_string(Authentication->Key),
          valueStr(Authentication->Modifier));
  } else if (needsCallSiteCType(Call)) {
    CalleeName = preservedIndirectCalleeStr(Call);
  } else if (auto *Callee = Call.getCalledFunction()) {
    const std::string RawCalleeName = Callee->getName().str();
    const char *CN = llvmIntrinsicToCName(RawCalleeName.c_str());
    if (CN) {
      CalleeName = CN;
    } else {
      requireCSpelling(*Callee);
      CalleeName = functionIdentifier(*Callee);
    }
  } else if (Opts.PreserveLLVMFunctionTypes) {
    CalleeName = preservedIndirectCalleeStr(Call);
  } else {
    CalleeName = resolveImportCalleeName(Call.getCalledOperand());
    if (CalleeName.empty()) {
      // C calls no data pointer: the call's own type names the function a
      // pointer or an address held as an integer reaches.
      std::string Target = indirectCalleeStr(Call.getCalledOperand());
      if (Target.empty()) {
        const llvm::Value *Callee = Call.getCalledOperand();
        // An integer of a different width needs the conversion even when
        // the C call supplies its own function pointer type.
        if (const auto *Cast = llvm::dyn_cast<llvm::Operator>(Callee);
            Cast && Cast->getOpcode() == llvm::Instruction::IntToPtr &&
            llvm::CastInst::isNoopCast(
                llvm::Instruction::IntToPtr, Cast->getOperand(0)->getType(),
                Callee->getType(), CurMod->getDataLayout()))
          Callee = Cast->getOperand(0);
        Target = "(" + valueStr(Callee) + ")";
      }
      const auto Type = indirectCalleeType(Call, /*Strict=*/false);
      CalleeName =
          retainCallSiteCType(Call, Type, "((" + Type + ")" + Target + ")");
      if (Opts.TheArch == Arch::AArch64)
        CalleeName = aarch64PAuthRawCalleeC(CalleeName);
    }
  }
  if (Call.getCalledFunction() && Call.hasFnAttr(LLVMWin64WordPairCall))
    CalleeName = "((" + indirectCalleeType(Call, /*Strict=*/false) + ")" +
                 CalleeName + ")";
  if (Call.getCalledFunction() &&
      isX86FastFailName(Call.getCalledFunction()->getName())) {
    CalleeName = "__fastfail";
    HasCIntrinsics = true;
  }

  if (RegistrationCaptures.contains(&Call))
    CalleeName =
        Call.arg_size() == 5 ? "__neverd_eh4_setjmp" : "__neverd_eh3_setjmp";
  std::string Expr = CalleeName + "(";
  const bool TypeGeneric =
      llvm::StringRef(CalleeName).starts_with("__builtin_elementwise_");
  const unsigned Limit = printedCallArgLimit(Call, CalleeName);
  const LibraryCallee Library = libraryCallee(Call);
  const auto VaListParameter =
      Library && !Library.Prototype
          ? libc::vaListParameter(Library.Name, libcVariant())
          : std::nullopt;
  const auto *BoundedVarargs =
      Library ? libc::libcVariadicForward(Library.Name) : nullptr;
  if (BoundedVarargs &&
      (BoundedVarargs->TheKind != libc::LibCVariadicForward::Kind::Bounded ||
       !libc::variadicIn(*BoundedVarargs, libcVariant())))
    BoundedVarargs = nullptr;
  // Import-slot calls already have a checked source declaration even when
  // debug lookup cannot name their loaded LLVM operand. Use that same
  // declaration for record arguments and results, as for scalar conversions.
  const auto *SourceImport = sourceImportCallee(Call);
  const auto *DirectCallee = Call.getCalledFunction();
  const MsvcCallee *Synthetic =
      !Opts.PreserveLLVMFunctionTypes && DirectCallee &&
              DirectCallee->isDeclaration() && !Library && !SourceImport
          ? msvcMember(CalleeName)
          : nullptr;
  llvm::ArrayRef<SourcePointerType> SourceParameters;
  if (!Opts.PreserveLLVMFunctionTypes && DirectCallee &&
      !needsCallSiteCType(Call) &&
      (!DirectCallee->isDeclaration() ||
       (!Library && !SourceImport && !Synthetic)))
    SourceParameters = definitionSourceTypes(*DirectCallee).Parameters;
  const auto DebugFunction = SourceImport ? std::nullopt : debugCallee(Call);
  const auto *Function = SourceImport    ? SourceImport
                         : DebugFunction ? &*DebugFunction
                                         : nullptr;
  // An external source prototype can put the ellipsis before the last
  // concrete machine operand. The call-site type owns indirect calls.
  const auto *CallType = Call.getFunctionType();
  unsigned VariadicFrom =
      CallType->isVarArg() ? CallType->getNumParams() : Call.arg_size();
  if (DirectCallee && DebugFunction && DebugFunction->IsVariadic && !Library &&
      !Synthetic && !needsCallSiteCType(Call))
    if (const auto Params = prototypeParameters(*DirectCallee);
        Params && Params->Variadic)
      VariadicFrom = Params->Fixed;
  const bool SourceRecord =
      Function &&
      ((Library && Function->Name == Library.Name) || SourceImport ||
       (isMIPS(Opts.TheArch) && isUserFunctionDeclaration(*Function)));
  const bool Grouped = Function && groupedFloatingCall(Call, *Function);
  const auto RecordCall =
      SourceRecord ? recordCallArguments(Call, *Function) : std::nullopt;
  if (SourceRecord && !RecordCall &&
      (Function->PrototypeFromHeader || Function->PrototypeFromCLibrary) &&
      libc::hasRecordCallParameters(*Function, libcVariant()))
    throw std::runtime_error("The header's record call ABI is unsupported");
  if (RecordCall && (Grouped ? RecordCall->Parameters.size()
                             : RecordCall->Positions) > Call.arg_size())
    throw std::runtime_error("A record call argument is incomplete");
  const char *RecordHeader =
      RecordCall ? libc::headerFor(Library.Name) : nullptr;
  if (RecordHeader && IncludedHeaders.count(RecordHeader)) {
    const auto NoteRecord = [&](const TypeRef &Type) {
      if (Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum &&
          !Type->SourceName.empty())
        HeaderCallRecords.insert(cNamedTypeSpelling(Type->SourceName));
    };
    NoteRecord(Function->ReturnType);
    for (const auto &Parameter : Function->Params)
      NoteRecord(Parameter.second);
  }
  const unsigned Printed = RecordCall ? RecordCall->Parameters.size() : Limit;
  const auto Printf = RecordCall || SourceImport
                          ? c_detail::WindowsPrintfCall{Printed}
                          : printfArguments(Call, CalleeName, Printed);
  const auto Roles = windowsCallRoles(Call, CalleeName, Function, Printed);
  // A Go string passes its address and then its length, and has no
  // terminator: the text it holds reads beside its address, before the
  // comma, as many bytes as the length the call passes after it says.
  const bool GoStrings = Opts.EmitComments && !RecordCall && Img &&
                         Img->ExceptionMetadata.GoModule;
  std::string Note;
  for (unsigned ArgIdx = 0; ArgIdx < Printf.Printed; ++ArgIdx) {
    Expr += Note;
    Note.clear();
    if (ArgIdx > 0)
      Expr += ", ";
    if (GoStrings && ArgIdx + 1 < Printed && ArgIdx + 1 < Call.arg_size())
      if (const auto *Length =
              llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(ArgIdx + 1)))
        if (const auto Address = imageDataVA(Call.getArgOperand(ArgIdx));
            Address && Length->getValue().getActiveBits() <= 64)
          if (const auto Text = imageCountedStringComment(
                  Img, *Address, Length->getZExtValue()))
            Note = " /* " + *Text + " */";
    if (RecordCall &&
        (libc::isRecordCallParameter(*Function, ArgIdx, libcVariant()) ||
         RecordCall->Parameters[ArgIdx].Pieces.size() > 1)) {
      const TypeRef &Type = Function->Params[ArgIdx].second;
      const std::string Spelling =
          libc::isRecordCallParameter(*Function, ArgIdx, libcVariant())
              ? c_detail::recordCallType(Type, Opts)
              : typeToC(Type);
      if (Grouped) {
        Expr += "__builtin_bit_cast(" + Spelling + ", " +
                bitCastSourceStr(Call.getArgOperand(ArgIdx)) + ")";
        continue;
      }
      Expr += c_detail::recordCallArgument(
          Spelling, RecordCall->Parameters[ArgIdx], Opts.TheArch,
          [&](const IntegerCallArgumentPiece &Piece) {
            return valueStr(Call.getArgOperand(Piece.Argument));
          });
      continue;
    }
    const unsigned Source =
        RecordCall && !Grouped
            ? RecordCall->Parameters[ArgIdx].Pieces[0].Argument
            : ArgIdx;
    const llvm::Value *Operand = Call.getArgOperand(Source);
    // In particular, a loaded import slot can have a checked prototype
    // even when debugCallee cannot resolve the call. Name its enumerator
    // before the general source-import bridge would cast it back to an int.
    // An earlier aggregate need not hide a later one-to-one scalar.
    if (const auto *Bits = llvm::dyn_cast<llvm::ConstantInt>(Operand);
        (SourceImport || !Roles.empty()) && Source == ArgIdx && Bits &&
        Bits->getBitWidth() <= 64 &&
        !Call.getMetadata("neverd.source.analyst-call") &&
        !Call.getAttributes()
             .getParamAttr(Source, LLVMSourceArgumentType)
             .isValid()) {
      const TypeRef Parameter = Function && ArgIdx < Function->Params.size()
                                    ? Function->Params[ArgIdx].second
                                    : nullptr;
      const auto Value = Bits->getZExtValue();
      if (SourceImport && Parameter && Parameter->IsEnum &&
          Parameter->Size * 8 <= Bits->getBitWidth())
        if (auto Name = enumeratorDisplay(Parameter, Value)) {
          Expr += *Name;
          continue;
        }
      if (!Roles.empty() && Roles.named(ArgIdx) &&
          (Bits->getBitWidth() == 32 || Bits->getBitWidth() == 64) &&
          !userDeclaresRoutine(CalleeName)) {
        auto Text = WindowsConstants.argument(
            Roles, ArgIdx, Value, Bits->getBitWidth() / 8, Parameter);
        if (!Text.empty()) {
          Expr += Text;
          continue;
        }
      }
    }
    if (const auto *Expected = Printf.argument(ArgIdx)) {
      if (Expected->Split) {
        const auto *Upper = Call.getArgOperand(ArgIdx + 1);
        if (const auto *Result = printfPairResult(Operand, Upper)) {
          Expr += c_detail::printfArgument(*Expected, valueStr(Result), false);
          ++ArgIdx;
          continue;
        }
        const auto Low = callArgStr(Operand, Call, ArgIdx);
        ++ArgIdx;
        const auto High = callArgStr(Upper, Call, ArgIdx);
        Expr += c_detail::printfWordPair(*Expected, Low, High);
        continue;
      }
      const auto *Value = printfValue(Operand, *Expected);
      // Only the proved text argument can end at its terminator. A %p
      // passed beside it still names the original storage.
      if (Expected->Type == "const char *" && llvm::isa<llvm::Constant>(Value))
        if (const auto Address = imageDataVA(Value))
          if (const auto Literal = imageStringLiteral(
                  Img, *Address, /*AllowEmpty=*/true, /*Narrow=*/true,
                  Relocations, &SymbolSizes)) {
            Expr += *Literal;
            continue;
          }
      bool Pointer = false;
      const auto Text = callArgStr(Value, Call, ArgIdx, &Pointer);
      if (auto View = PrintfLoadTypes.find(Value);
          View != PrintfLoadTypes.end() && !Pointer &&
          typeToC(View->second) == Expected->Type && Text == getName(Value)) {
        Expr += c_detail::printfTypedArgument(*Expected, Text);
        continue;
      }
      auto Projected = c_detail::printfArgument(
          *Expected, Text, Pointer || Value->getType()->isPointerTy());
      Expr += libc::isPointerType(Expected->Type)
                  ? imagePointerArgument(Operand, std::move(Projected))
                  : std::move(Projected);
      continue;
    }
    bool PointerSpelling = false;
    std::string Argument = callArgStr(Operand, Call, ArgIdx, &PointerSpelling);
    if (auto Hint =
            Call.getAttributes().getParamAttr(Source, LLVMSourceArgumentType);
        Hint.isValid()) {
      auto Spelling = Hint.getValueAsString();
      auto *T = Operand->getType();
      bool Valid = ((Spelling == "int8_t" || Spelling == "uint8_t") &&
                    T->isIntegerTy(8)) ||
                   ((Spelling == "int16_t" || Spelling == "uint16_t") &&
                    T->isIntegerTy(16)) ||
                   ((Spelling == "int32_t" || Spelling == "uint32_t") &&
                    T->isIntegerTy(32)) ||
                   ((Spelling == "int64_t" || Spelling == "uint64_t") &&
                    T->isIntegerTy(64)) ||
                   (Spelling == "void*" && T->isPointerTy() &&
                    T->getPointerAddressSpace() == 0);
      if (!Valid || (ArgIdx >= Call.getFunctionType()->getNumParams() &&
                     !Call.getFunctionType()->isVarArg()))
        throw std::runtime_error("invalid source scalar argument");
      Argument = "(" + Spelling.str() + ")(" + Argument + ")";
    } else if (Operand->getType()->isIntegerTy(64) &&
               llvm::isa<llvm::ConstantInt>(Operand) && !BoundedVarargs &&
               !PointerSpelling && Source >= VariadicFrom) {
      // No parameter converts a literal at an ellipsis. A small or negative
      // i64 otherwise becomes an int, losing the high word or a stack slot.
      Argument = "(uint64_t)(" + Argument + ")";
    }
    const bool Integer = Operand->getType()->isIntegerTy();
    if (VaListParameter && ArgIdx == *VaListParameter &&
        (Integer || Operand->getType()->isPointerTy())) {
      Expr += imagePointerArgument(
          Operand, c_detail::vaListArgument(Opts.TheArch, Opts.Format, Argument,
                                            freshVar("va_argument")));
      continue;
    }
    if (SourceImport && ArgIdx < SourceImport->Params.size()) {
      const auto &Type = SourceImport->Params[ArgIdx].second;
      // A register-sized scalar can pass through uintptr_t. Converting a
      // multiword integer through it would discard the upper stack word.
      const bool WordInteger =
          Integer &&
          Type->Size <= Call.getModule()->getDataLayout().getPointerSize();
      const std::string Bridge =
          WordInteger || PointerSpelling || Operand->getType()->isPointerTy()
              ? "(uintptr_t)"
              : "";
      const llvm::StringRef Spelled = c_library::portableScalarParameterType(
          *SourceImport, SourceImport->Name, ArgIdx);
      std::string Projected =
          "(" + (Spelled.empty() ? declarationToC(Type, "") : Spelled.str()) +
          ")" + Bridge + "(" + Argument + ")";
      Expr += Type->Kind == NdTypeKind::Ptr
                  ? imagePointerArgument(Operand, std::move(Projected))
                  : std::move(Projected);
      continue;
    }
    if (BoundedVarargs && ArgIdx >= BoundedVarargs->FixedCount &&
        (Integer || Operand->getType()->isPointerTy())) {
      const bool PointerTail = libc::isPointerType(BoundedVarargs->Type);
      if (PointerTail && Integer && !PointerSpelling) {
        // fcntl/ioctl select an integer or pointer tail by command. Their
        // generic forwarding carrier does not establish a pointer parameter.
        // Preserve the recovered scalar, including a literal's LLVM width.
        Expr +=
            llvm::isa<llvm::ConstantInt>(Operand)
                ? "(" + typeToCLLVM(Operand->getType()) + ")(" + Argument + ")"
                : Argument;
        continue;
      }
      // A variadic argument has no parameter conversion. In particular, a
      // small literal is an int even when the import reads a machine word.
      // Use the same tail type as its forwarding contract, including the
      // target's long width and signedness. LLVM integers are signless, and
      // a pointer carrier also needs the exact C type read by va_arg.
      const std::string Type = c_library::typeSpelling(
          BoundedVarargs->Type, Opts.TheArch, Opts.Format);
      const std::string Bridge =
          Integer || PointerSpelling || Operand->getType()->isPointerTy()
              ? "(uintptr_t)"
              : "";
      std::string Projected = "(" + Type + ")" + Bridge + "(" + Argument + ")";
      Expr += PointerTail ? imagePointerArgument(Operand, std::move(Projected))
                          : std::move(Projected);
      continue;
    }
    if (ArgIdx < SourceParameters.size() && SourceParameters[ArgIdx].Type) {
      Expr += imagePointerArgument(
          Operand, "(" + SourceParameters[ArgIdx].declaration() +
                       ")(uintptr_t)(" + Argument + ")");
      continue;
    }
    const bool HeaderInteger = Library && !Library.Prototype && Integer;
    const libc::LibCPrototype *Prototype =
        Library.Prototype && ArgIdx < Library.Prototype->ParamCount
            ? Library.Prototype
            : nullptr;
    const std::string Param =
        Prototype ? c_library::typeSpelling(Prototype->Params[ArgIdx],
                                            Opts.TheArch, Opts.Format)
                  : std::string();
    // A zero is C's null pointer constant, which any pointer parameter
    // takes as it is (`RaiseException(code, 0, 0, 0)`).
    const auto *Constant = llvm::dyn_cast<llvm::ConstantInt>(Operand);
    const bool Null = Constant && Constant->isZero();
    // The parameter as the callee's declaration types it, where the debug
    // context has one.
    const TypeRef DeclaredParameter =
        Function && ArgIdx < Function->Params.size()
            ? Function->Params[ArgIdx].second
            : nullptr;
    // A header's pointer parameter takes the integer that holds an address
    // converted, an object's or a function's (qsort's comparison).
    if (HeaderInteger &&
        libc::isObjectPointerParameter(Library.Name, ArgIdx, libcVariant()))
      Argument = Null ? "0" : "(void *)(uintptr_t)(" + Argument + ")";
    // A function, or a function pointer, converts to the type a header's
    // function pointer parameter has, as HighC passes it: the unit's
    // definition types its result and parameters as the machine passes
    // them, which need not be the header's (clone's `int (*)(void *)`).
    else if (const auto Function =
                 HeaderInteger || (Library && !Library.Prototype &&
                                   Operand->getType()->isPointerTy())
                     ? libc::functionPointerParameter(Library.Name, ArgIdx,
                                                      libcVariant())
                     : std::nullopt)
      Argument =
          Null ? "0"
          : Integer
              ? "(" + std::string(*Function) + ")(uintptr_t)(" + Argument + ")"
              : "(" + std::string(*Function) + ")(" + Argument + ")";
    // A parameter the runtime's tables type takes an integer converted to
    // its pointer, and an address converted to its integer: one the text
    // spells, or a value of pointer type (`__vfprintf_chk`'s flag, which the
    // IR passes as the pointer its register held). An LLVM opaque pointer
    // also needs the declared pointee: its C text may address a frame member
    // or interior bytes with a different type.
    else if (Prototype &&
             (libc::isPointerType(Param)
                  ? Integer || Operand->getType()->isPointerTy()
                  : PointerSpelling || Operand->getType()->isPointerTy()))
      Argument = Null && Integer
                     ? "0"
                     : "(" + Param + ")(uintptr_t)(" + Argument + ")";
    // A synthetic member's fixed object parameters name the class.
    // A frame address can travel in an integer register yet print as
    // &record.field. Convert the address the text actually names.
    else if (Synthetic && msvcTypesCallArgAsPointer(*Synthetic, ArgIdx) &&
             (PointerSpelling || Integer)) {
      if (!PointerSpelling)
        Argument = Null ? "0" : "(void *)(uintptr_t)(" + Argument + ")";
      else if (spellsFrameBytes(*Operand, Argument))
        Argument = "(void *)" + Argument;
      else if (llvm::StringRef(Argument).starts_with("&"))
        Argument =
            objectAddressArgument(*Operand, std::move(Argument),
                                  msvcSyntheticThis(CalleeName, *Synthetic),
                                  /*Header=*/false);
    }
    // An address, such as a string literal, passed where the callee is
    // declared to take an integer converts to it.
    else if (PointerSpelling &&
             declaredParameterIsInteger(Call, CalleeName, ArgIdx))
      Argument = "(" + typeToCLLVM(Operand->getType()) + ")(uintptr_t)(" +
                 Argument + ")";
    else if (Library && !Library.Prototype && !Integer &&
             libc::isObjectPointerParameter(Library.Name, ArgIdx,
                                            libcVariant())) {
      // A byte offset in the backing array has type char *, which C cannot
      // pass directly to a header's object pointer such as sigset_t *.
      if (spellsFrameBytes(*Operand, Argument))
        Argument = "(void *)" + Argument;
      else
        Argument = objectAddressArgument(*Operand, std::move(Argument),
                                         DeclaredParameter);
    } else if (PointerSpelling && !Library && !Synthetic && !SourceImport &&
               !RecordCall && Source < VariadicFrom &&
               Operand->getType()->isPointerTy() &&
               Operand->getType()->getPointerAddressSpace() == 0 &&
               llvm::StringRef(Argument).starts_with("&")) {
      // A field inherits the qualifiers of its record. With source and
      // header parameters handled above, a fixed LLVM pointer parameter
      // takes void * at both direct and indirect calls. Convert only the
      // address, leaving the view intact for reads.
      const auto Base = peelPointerOffset(Operand);
      if (TypeRef View = Base ? typeOfValue(Base->first) : nullptr;
          View && View->Kind == NdTypeKind::Ptr &&
          (View->DisplayPointeeConst || View->DisplayPointeeVolatile))
        Argument = "(void *)" + Argument;
    }
    const bool PointerArgument =
        Prototype       ? libc::isPointerType(Param)
        : HeaderInteger ? libc::isObjectPointerParameter(Library.Name, ArgIdx,
                                                         libcVariant())
                        : Operand->getType()->isPointerTy();
    // A type-generic builtin takes operands of one type and no other, where
    // the C library routine converted each: an unknown value prints as the
    // integer zero whatever its type, and a constant as its own literal.
    if (TypeGeneric)
      Argument = "(" + typeToCLLVM(Operand->getType()) + ")(" + Argument + ")";
    Expr += PointerArgument ? imagePointerArgument(Operand, std::move(Argument))
                            : std::move(Argument);
  }
  Expr += Note;
  // A Microsoft member the unit declares by its synthetic prototype takes
  // the fixed parameters the prototype declares, `this` first, where the
  // call passes fewer: the call passes what its callee reads, so the code
  // reads none of the others, and each takes zero, as HighC passes it. A
  // destructor whose code reads no `this` is called with none.
  if (!RecordCall && DirectCallee && DirectCallee->isDeclaration() && !Library)
    if (const MsvcCallee *Msvc = msvcMember(CalleeName))
      for (size_t I = Printed; I < msvcSyntheticFixedParameters(*Msvc); ++I)
        Expr += I ? ", 0" : "0";
  Expr += ")";
  RenderingCalls.pop_back();
  if (RecordCall && RecordCall->FloatingResult) {
    if (!Call.getType()->isStructTy() ||
        Call.getModule()->getDataLayout().getTypeStoreSize(Call.getType()) !=
            Function->ReturnType->Size)
      throw std::runtime_error(
          "A record call has an incompatible result carrier");
    if (const auto Bytes = sourceComplexComponentBytes(Function->ReturnType)) {
      const auto *Record = llvm::cast<llvm::StructType>(Call.getType());
      auto *Scalar = Bytes == 4 ? llvm::Type::getFloatTy(Call.getContext())
                                : llvm::Type::getDoubleTy(Call.getContext());
      if (Record->isPacked() || Record->getNumElements() != 2 ||
          Record->getElementType(0) != Scalar ||
          Record->getElementType(1) != Scalar)
        throw std::runtime_error(
            "A complex call has incompatible floating carriers");
      return c_detail::sourceComplexToRecord(typeToC(Function->ReturnType),
                                             typeToCLLVM(Call.getType()), Expr);
    }
    return "__builtin_bit_cast(" + typeToCLLVM(Call.getType()) + ", " + Expr +
           ")";
  }
  if (RecordCall && RecordCall->RecordResult) {
    if (!Call.getType()->isIntegerTy(RecordCall->RecordResult->CarrierBytes *
                                     8))
      throw std::runtime_error("MIPS record result lost its integer carrier");
    return c_detail::recordCallResultWord(
        c_detail::recordCallType(Function->ReturnType, Opts), Expr,
        *RecordCall->RecordResult, Opts.TheArch);
  }
  if (RecordCall && RecordCall->ResultPointer)
    return c_detail::recordCallResult(
        c_detail::recordCallType(Function->ReturnType, Opts),
        valueStr(Call.getArgOperand(*RecordCall->ResultPointer)), Expr);
  // The integer the callee type returns holds the pair in memory order: the
  // first register's word first, whichever half of the integer that is.
  if (returnsIntegerRegisterPair(Call))
    return "__builtin_bit_cast(" + typeToCLLVM(Call.getType()) + ", " + Expr +
           ")";
  return Statement ? Expr : callResult(Call, std::move(Expr), Synthetic);
}

namespace {
const llvm::Value *peelCastFreeze(const llvm::Value *V) {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      V = Cast->getOperand(0);
      continue;
    }
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(V)) {
      V = Fr->getOperand(0);
      continue;
    }
    break;
  }
  return V;
}
} // namespace

const llvm::PHINode *
LLVMCWriter::joinPhiForCallArg(const llvm::Value *Arg,
                               const llvm::BasicBlock *BB) {
  if (!Arg || !BB)
    return nullptr;
  Arg = peelCastFreeze(Arg);
  if (!Arg || llvm::isa<llvm::PHINode>(Arg))
    return nullptr;
  const std::string ArgText = valueStr(Arg);
  if (ArgText.find("->") == std::string::npos)
    return nullptr;
  const llvm::PHINode *Best = nullptr;
  for (const llvm::Instruction &Inst : *BB) {
    const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
    if (!Phi)
      break;
    if (Analysis.Inlinable.count(Phi) || Phi->getNumIncomingValues() < 2)
      continue;
    bool FieldLikeMatch = false;
    bool DistinctIncoming = false;
    for (const llvm::Value *Inc : Phi->incoming_values()) {
      const llvm::Value *Peeled = peelCastFreeze(Inc);
      const bool Matches =
          Peeled == Arg || Inc == Arg || valueStr(Inc) == ArgText ||
          (Peeled && Peeled != Inc && valueStr(Peeled) == ArgText);
      if (Matches)
        FieldLikeMatch = true;
      else
        DistinctIncoming = true;
    }
    if (FieldLikeMatch && DistinctIncoming)
      Best = Phi;
  }
  return Best;
}

bool LLVMCWriter::mixedPredLastStores(const llvm::AllocaInst *Slot,
                                      const llvm::BasicBlock *BB) const {
  if (!Slot || !BB)
    return false;
  std::optional<std::string> FirstImm;
  const llvm::Value *First = nullptr;
  bool Field = false;
  bool Imm = false;
  bool Distinct = false;
  unsigned Wrote = 0;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
    const llvm::Value *Last = nullptr;
    for (const llvm::Instruction &Inst : *Pred) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI || asAllocaPointer(SI->getPointerOperand()) != Slot)
        continue;
      Last = SI->getValueOperand();
    }
    if (!Last)
      continue;
    ++Wrote;
    if (storedTypedMemberLoad(Last))
      Field = true;
    else if (const auto *CI =
                 llvm::dyn_cast<llvm::ConstantInt>(peelCastFreeze(Last))) {
      Imm = true;
      const std::string Folded = std::to_string(CI->getZExtValue());
      if (!FirstImm)
        FirstImm = Folded;
      else if (*FirstImm != Folded)
        Distinct = true;
    } else {
      Distinct = true;
    }
    if (!First)
      First = Last;
    else if (Last != First)
      Distinct = true;
  }
  return Wrote >= 2 && (Distinct || (Field && Imm));
}

const llvm::AllocaInst *
LLVMCWriter::joinAllocaForCallArg(const llvm::Value *Arg,
                                  const llvm::CallBase &Call) {
  const llvm::BasicBlock *BB = Call.getParent();
  if (!Arg || !BB || llvm::pred_empty(BB))
    return nullptr;
  Arg = peelCastFreeze(Arg);
  if (!Arg || llvm::isa<llvm::PHINode>(Arg) || llvm::isa<llvm::AllocaInst>(Arg))
    return nullptr;
  const llvm::AllocaInst *ArgHome = nullptr;
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Arg))
    ArgHome = asAllocaPointer(LI->getPointerOperand());
  std::string ArgText;
  bool FieldArg = false;
  if (!ArgHome) {
    ArgText = valueStr(Arg);
    FieldArg = ArgText.find("->") != std::string::npos;
    if (!FieldArg)
      return nullptr;
  }

  if (FieldArg) {
    struct Home {
      bool Match = false;
      bool Distinct = false;
    };
    std::map<const llvm::AllocaInst *, Home> Homes;
    unsigned PredCount = 0;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
      ++PredCount;
      std::map<const llvm::AllocaInst *, const llvm::Value *> Last;
      for (const llvm::Instruction &Inst : *Pred) {
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
        if (!SI)
          continue;
        const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
        if (!Slot || allocaAddressTaken(Slot) || isTypedRecordCursorSlot(Slot))
          continue;
        if (llvm::isa<llvm::ArrayType>(Slot->getAllocatedType()))
          continue;
        Last[Slot] = SI->getValueOperand();
      }
      for (const auto &[Slot, Stored] : Last) {
        const llvm::Value *Peeled = peelCastFreeze(Stored);
        const bool Matches =
            Peeled == Arg || Stored == Arg || valueStr(Stored) == ArgText ||
            (Peeled && Peeled != Stored && valueStr(Peeled) == ArgText);
        Home &Info = Homes[Slot];
        if (Matches)
          Info.Match = true;
        else
          Info.Distinct = true;
      }
    }
    if (PredCount < 2)
      return nullptr;
    const llvm::AllocaInst *Best = nullptr;
    for (const auto &[Slot, Info] : Homes) {
      if (Info.Match && Info.Distinct)
        Best = Slot;
    }
    if (Best)
      return Best;
  }
  if (ArgHome && mixedPredLastStores(ArgHome, BB))
    return ArgHome;
  if (ArgHome) {
    const llvm::Value *LastInBB = nullptr;
    for (const llvm::Instruction &Inst : *BB) {
      if (&Inst == &Call)
        break;
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI || asAllocaPointer(SI->getPointerOperand()) != ArgHome)
        continue;
      LastInBB = SI->getValueOperand();
    }
    const llvm::Value *Peeled = peelCastFreeze(LastInBB);
    if (const auto *LI = llvm::dyn_cast_or_null<llvm::LoadInst>(Peeled)) {
      if (const llvm::AllocaInst *Other =
              asAllocaPointer(LI->getPointerOperand());
          Other && Other != ArgHome && mixedPredLastStores(Other, BB))
        return Other;
    }
  }
  return nullptr;
}

namespace {
TypeRef debugCallArgType(const FunctionSym &FS, size_t Index,
                         const CEmitterOptions &Opts) {
  if (!FS.takesParamsInOrder())
    return {};
  const bool Indirect =
      isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format);
  const bool Member =
      Indirect && !FS.Params.empty() && FS.Params[0].first == "this";
  if (Member) {
    if (Index == 0)
      return FS.Params.empty() ? TypeRef{} : FS.Params[0].second;
    if (Index >= 2 && Index - 1 < FS.Params.size())
      return FS.Params[Index - 1].second;
    return {};
  }
  if (Indirect) {
    if (Index >= 1 && Index - 1 < FS.Params.size())
      return FS.Params[Index - 1].second;
    return {};
  }
  if (Index < FS.Params.size())
    return FS.Params[Index].second;
  return {};
}

const llvm::Value *peelIntCast(const llvm::Value *V) {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V);
    if (!Cast ||
        !llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(Cast) ||
        !Cast->getSrcTy()->isIntegerTy() || !Cast->getDestTy()->isIntegerTy())
      break;
    V = Cast->getOperand(0);
  }
  return V;
}
} // namespace

std::optional<std::string> LLVMCWriter::enumeratorDisplay(const TypeRef &Ty,
                                                          uint64_t Val) const {
  if (!Ty || Ty->Kind != NdTypeKind::Struct || !Ty->IsEnum)
    return std::nullopt;
  if (Dbg)
    Dbg->completeType(Ty);
  auto Name = c_detail::enumeratorName(*Ty, Val);
  if (!Name)
    return std::nullopt;
  if (HeaderCallRecords.count(cNamedTypeSpelling(Ty->SourceName)))
    HeaderCallRecords.insert(*Name);
  return Name;
}

namespace {
std::optional<va_t> linkedCalleeAddress(const llvm::CallBase &Call) {
  const auto *Callee = Call.getCalledFunction();
  if (!Callee)
    return std::nullopt;
  auto Entry = rewrite_source::getOriginalVA(*Callee);
  if (!Entry) {
    llvm::consumeError(Entry.takeError());
    return std::nullopt;
  }
  return *Entry;
}

} // namespace

const llvm::Function *
LLVMCWriter::wrapperTransfer(const llvm::Function &Func,
                             c_detail::ArgumentTransfer &Step,
                             c_detail::ParameterDomains &Seed) const {
  if (Func.isVarArg() || Func.arg_empty() || Func.size() != 1)
    return nullptr;
  const llvm::CallInst *Call = nullptr;
  for (const auto &I : Func.front()) {
    if (const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(&I)) {
      if (Ret->getReturnValue() && Ret->getReturnValue() != Call)
        return nullptr;
      continue;
    }
    if (llvm::isa<llvm::ZExtInst, llvm::TruncInst, llvm::DbgInfoIntrinsic>(I))
      continue;
    // Source IR can retain unused post-call register clobbers. These
    // carry no arguments; a second real call still disqualifies the body.
    if (Call && I.use_empty() && llvm_source_unknown::isValue(&I))
      continue;
    if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I);
        Load && Load->isSimple() && Load->hasOneUse() &&
        llvm::isa<llvm::CallInst>(*Load->user_begin()))
      continue;
    if (Call || !(Call = llvm::dyn_cast<llvm::CallInst>(&I)))
      return nullptr;
  }
  if (!Call || Call->arg_empty() || Call->hasOperandBundles() ||
      Call->getMetadata("neverd.source.analyst-call"))
    return nullptr;
  Step.Parameters = Func.arg_size();
  for (unsigned I = 0; I < Call->arg_size(); ++I) {
    if (Call->getAttributes().getParamAttr(I, LLVMSourceArgumentType).isValid())
      return nullptr;
    const auto *V = Call->getArgOperand(I);
    if (llvm::isa<llvm::Constant>(V) ||
        (llvm::isa<llvm::Argument>(V) && V->getType()->isPointerTy())) {
      Step.Inputs.emplace_back();
      continue;
    }
    unsigned Bits = 64;
    while (llvm::isa<llvm::ZExtInst, llvm::TruncInst>(V)) {
      if (!V->getType()->isIntegerTy())
        return nullptr;
      Bits = std::min(Bits, V->getType()->getIntegerBitWidth());
      V = llvm::cast<llvm::CastInst>(V)->getOperand(0);
    }
    const auto *Arg = llvm::dyn_cast<llvm::Argument>(V);
    if (!Arg || !Arg->getType()->isIntegerTy())
      return nullptr;
    Bits = std::min(Bits, Arg->getType()->getIntegerBitWidth());
    Step.Inputs.push_back({Arg->getArgNo(), Bits / 8});
  }
  const auto Name = printedCalleeName(*Call);
  if (Name.empty() || userDeclaresRoutine(Name))
    return nullptr;
  const auto *Import = sourceImportCallee(*Call);
  const auto Debug = Import ? std::nullopt : debugCallee(*Call);
  const auto *Function = Import ? Import : Debug ? &*Debug : nullptr;
  if (Function && isUserFunctionDeclaration(*Function))
    return nullptr;
  if (const auto *Next = Call->getCalledFunction();
      Next && !Next->isDeclaration())
    return Next->arg_size() == Call->arg_size() ? Next : nullptr;
  if (printedCallArgLimit(*Call, Name) == Call->arg_size())
    Step.seed(Name, Function, Seed);
  return nullptr;
}

c_detail::CallRoles LLVMCWriter::windowsCallRoles(const llvm::CallBase &Call,
                                                  llvm::StringRef Name,
                                                  const FunctionSym *Function,
                                                  unsigned Printed) {
  if (Opts.Format != BinaryFormat::COFF || Opts.PreserveLLVMFunctionTypes ||
      (Function && isUserFunctionDeclaration(*Function)) || !Printed ||
      Printed != Call.arg_size() ||
      Call.getMetadata("neverd.source.analyst-call"))
    return {};
  const auto *Direct = Call.getCalledFunction();
  if (Direct && !Direct->isDeclaration()) {
    if (Direct->arg_size() != Printed)
      return {};
    return {{},
            Wrappers.Definitions.resolve(Direct, [&](const llvm::Function *Func,
                                                     auto &Step, auto &Seed) {
              return wrapperTransfer(*Func, Step, Seed);
            })};
  }
  const va_t Entry = Direct && Opts.ArgumentTransfers
                         ? linkedCalleeAddress(Call).value_or(0)
                         : 0;
  return c_detail::externalArguments(Name, Entry, Printed, Wrappers.Omitted,
                                     Opts, Img, Dbg);
}

namespace {
bool argumentMaskOperation(const llvm::Value *V) {
  const auto *Op = llvm::dyn_cast<llvm::BinaryOperator>(V);
  return Op && (Op->getOpcode() == llvm::Instruction::And ||
                Op->getOpcode() == llvm::Instruction::Or ||
                Op->getOpcode() == llvm::Instruction::Xor);
}

bool argumentWord(const llvm::Value *V) {
  return V->getType()->isIntegerTy(32) || V->getType()->isIntegerTy(64);
}

// A result passed to an API does not make an arithmetic input a flag.
// Admit a producer only if its inputs carry the same meaning.
bool argumentCarrier(const llvm::Value *V) {
  return argumentWord(V) &&
         (argumentMaskOperation(V) ||
          llvm::isa<llvm::Argument, llvm::PHINode, llvm::SelectInst,
                    llvm::FreezeInst, llvm::ZExtInst, llvm::TruncInst,
                    llvm::LoadInst>(V));
}

bool argumentTest(const llvm::User *U) {
  // Include range guards on jump tables, but only name equalities.
  if (const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(U))
    return llvm::isa<llvm::ConstantInt>(Cmp->getOperand(0)) ||
           llvm::isa<llvm::ConstantInt>(Cmp->getOperand(1));
  return llvm::isa<llvm::SwitchInst>(U);
}

bool argumentMaskTest(const llvm::Value *V) {
  const auto *Op = llvm::dyn_cast<llvm::BinaryOperator>(V);
  return Op && Op->getOpcode() == llvm::Instruction::And &&
         (llvm::isa<llvm::ConstantInt>(Op->getOperand(0)) ||
          llvm::isa<llvm::ConstantInt>(Op->getOperand(1))) &&
         !Op->use_empty() && llvm::all_of(Op->users(), argumentTest);
}
} // namespace

void LLVMCWriter::collectArgumentDomains(
    llvm::ArrayRef<const llvm::CallBase *> Calls) {
  using c_detail::ArgumentDomain;
  llvm::SmallVector<std::pair<const llvm::Value *, ArgumentDomain>, 8> Uses;
  bool HasDomain = false;
  for (const auto *Call : Calls) {
    if (llvm::none_of(Call->args(), [](const llvm::Use &U) {
          return argumentCarrier(U.get());
        }))
      continue;
    const auto Name = printedCalleeName(*Call);
    const auto *Import = sourceImportCallee(*Call);
    const auto Debug = Import ? std::nullopt : debugCallee(*Call);
    const auto *Function = Import ? Import : Debug ? &*Debug : nullptr;
    auto Roles = windowsCallRoles(*Call, Name, Function, Call->arg_size());
    // Only a known signature or a matching import can constrain a use.
    // Unrelated calls still veto shared arguments without planning a call.
    if (!Function && Roles.empty()) {
      for (const auto &Arg : Call->args())
        if (argumentCarrier(Arg.get()))
          Uses.emplace_back(Arg.get(), ArgumentDomain{});
      continue;
    }
    const unsigned Printed = printedCallArgLimit(*Call, Name);
    if (Printed != Call->arg_size())
      Roles = {};
    const bool Eligible = !Name.empty() && !userDeclaresRoutine(Name) &&
                          !Call->getMetadata("neverd.source.analyst-call") &&
                          (!Function || !isUserFunctionDeclaration(*Function));
    const auto Layout =
        Function && libc::hasRecordCallParameters(*Function, libcVariant())
            ? recordCallArguments(*Call, *Function)
            : std::nullopt;
    for (unsigned I = 0; I < Call->arg_size(); ++I) {
      const auto *V = Call->getArgOperand(I);
      if (!argumentCarrier(V))
        continue;
      ArgumentDomain Domain;
      if (Eligible && I < Printed &&
          !Call->getAttributes()
               .getParamAttr(I, LLVMSourceArgumentType)
               .isValid() &&
          (!Layout || libc::recordCallScalarParameter(*Function, *Layout, I,
                                                      libcVariant()) == I)) {
        const auto Type =
            Function ? debugCallArgType(*Function, I, Opts) : nullptr;
        if (Type && Type->IsEnum && Dbg)
          Dbg->completeType(Type);
        Domain = Roles.domain(I, Type);
      }
      Uses.emplace_back(V, Domain);
      HasDomain |= bool(Domain);
    }
  }
  if (!HasDomain)
    return;

  auto Require = [&](const llvm::Value *V, ArgumentDomain Domain) {
    if (!argumentCarrier(V))
      return;
    if (llvmAccessSize(V->getType()) < Domain.width() ||
        (argumentMaskOperation(V) && !Domain.isMask()))
      Domain = {};
    ArgumentFlow.require(V, Domain);
  };
  for (const auto &[V, Domain] : Uses)
    Require(V, Domain);
  ArgumentFlow.propagate([&](const llvm::Value *V, ArgumentDomain Domain) {
    // Never identify arbitrary addresses by the value read there. Only
    // a private integer home with direct, simple accesses is a copy.
    if (const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(V)) {
      const auto *Ty = Slot->getAllocatedType();
      if (Slot->isArrayAllocation() || statedVariableType(Slot))
        ArgumentFlow.require(Slot, {});
      for (const auto *U : Slot->users()) {
        if (const auto *L = llvm::dyn_cast<llvm::LoadInst>(U);
            L && L->isSimple() && L->getType() == Ty) {
          // A comparison can reload the home independently of the call.
          Require(L, Domain);
          continue;
        }
        const auto *S = llvm::dyn_cast<llvm::StoreInst>(U);
        if (!S || !S->isSimple() || S->getPointerOperand() != Slot ||
            S->getValueOperand()->getType() != Ty) {
          ArgumentFlow.require(Slot, {});
          continue;
        }
        Require(S->getValueOperand(), Domain);
      }
      return;
    }
    if (Domain) {
      if (statedVariableType(V))
        ArgumentFlow.require(V, {});
      for (const auto *User : V->users()) {
        if (argumentCarrier(User) || argumentTest(User))
          continue;
        if (const auto *Low = llvm::dyn_cast<llvm::TruncInst>(User);
            Low && Domain.isMask() &&
            llvm::all_of(Low->users(), argumentMaskTest))
          continue;
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(User);
            Call && !Call->isInlineAsm())
          continue; // Each argument position contributed a constraint above.
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User);
            Store && Store->isSimple() &&
            llvm::isa<llvm::AllocaInst>(Store->getPointerOperand()))
          continue;
        ArgumentFlow.require(V, {});
        break;
      }
    }
    if (const auto *L = llvm::dyn_cast<llvm::LoadInst>(V)) {
      const auto *Slot =
          llvm::dyn_cast<llvm::AllocaInst>(L->getPointerOperand());
      if (Slot && Slot->getAllocatedType() == L->getType() && L->isSimple())
        ArgumentFlow.require(Slot, Domain);
    } else if (llvm::isa<llvm::Argument>(V)) {
      return;
    } else if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(V)) {
      Require(Select->getTrueValue(), Domain);
      Require(Select->getFalseValue(), Domain);
    } else {
      for (const auto &Op : llvm::cast<llvm::Instruction>(V)->operands())
        Require(Op.get(), Domain);
    }
  });
}

TypeRef LLVMCWriter::argumentEnum(const llvm::Value *V) const {
  if (!llvm::isa<llvm::PHINode, llvm::SelectInst, llvm::AllocaInst>(V))
    return {};
  const auto Domain = ArgumentFlow.lookup(V);
  const auto *Slot = llvm::dyn_cast<llvm::AllocaInst>(V);
  if (Domain.Enum && (!Slot || !recordPointerAllocaType(Slot)) &&
      Domain.Enum->Size ==
          llvmAccessSize(Slot ? Slot->getAllocatedType() : V->getType()))
    return Domain.Enum;
  return {};
}

std::string LLVMCWriter::testConstant(const llvm::Value *Value, uint64_t Bits) {
  if (ArgumentFlow.empty() || !argumentWord(Value))
    return {};
  const auto *Op = llvm::dyn_cast<llvm::BinaryOperator>(Value);
  const bool Masked = Op && Op->getOpcode() == llvm::Instruction::And;
  auto Domain = ArgumentFlow.lookup(Value);
  if (!Domain && Masked) {
    if (llvm::isa<llvm::ConstantInt>(Op->getOperand(0)))
      Domain = ArgumentFlow.lookup(Op->getOperand(1));
    else if (llvm::isa<llvm::ConstantInt>(Op->getOperand(1)))
      Domain = ArgumentFlow.lookup(Op->getOperand(0));
  }
  if (!Domain)
    return {};
  if (Domain.Enum && !Masked)
    if (auto Name = enumeratorDisplay(Domain.Enum, Bits))
      return *Name;
  return WindowsConstants.constant(
      Domain, Bits, llvmAccessSize(Value->getType()),
      Masked ? c_detail::ConstantUse::BitOperand : c_detail::ConstantUse::Test);
}

std::string LLVMCWriter::switchSelector(const llvm::SwitchInst &Switch) {
  auto *SelectorType = Switch.getCondition()->getType();
  // LLVM switch compares bit patterns. Normalize the condition through the
  // existing unsigned width owner before C's integer promotions, and keep
  // labels in that same domain: sign-extending i2 2 to -2 cannot match a
  // masked uint8_t selector whose values are 0..3.
  return castStr(llvm::Instruction::Trunc, valueStr(Switch.getCondition()),
                 SelectorType, SelectorType);
}

std::string LLVMCWriter::invertCondition(const llvm::Value *V,
                                         std::string Cond) {
  if (std::optional<std::string> Swapped = invertedRelationalText(V))
    return std::move(*Swapped);
  if (std::optional<std::string> Peeled = peelWrappedNot(Cond))
    return std::move(*Peeled);
  return "!(" + Cond + ")";
}

std::string LLVMCWriter::switchLabel(const llvm::SwitchInst &Switch,
                                     const llvm::ConstantInt *Value,
                                     bool Normalize) {
  if (Value->getBitWidth() <= 64) {
    if (auto Name = testConstant(Switch.getCondition(), Value->getZExtValue());
        !Name.empty())
      return Name;
    // Normalized narrow labels must not be sign-extended or projected as
    // addresses. The wide carrier is already unsigned.
    if (Normalize)
      return std::to_string(Value->getZExtValue()) + "ULL";
  }
  return Normalize ? constStr(Value) : valueStr(Value);
}

std::string LLVMCWriter::argumentOperand(const llvm::Instruction &Owner,
                                         const llvm::Value *V) {
  if (const auto *C = llvm::dyn_cast<llvm::ConstantInt>(V);
      C && !ArgumentFlow.empty() && C->getBitWidth() <= 64) {
    auto Domain = ArgumentFlow.lookup(&Owner);
    bool Low = false;
    if (!Domain && argumentMaskTest(&Owner)) {
      const auto *Input = Owner.getOperand(Owner.getOperand(0) == V ? 1 : 0);
      if (const auto *Trunc = llvm::dyn_cast<llvm::TruncInst>(Input)) {
        Input = Trunc->getOperand(0);
        Low = C->getBitWidth() % 8 == 0;
      }
      Domain = ArgumentFlow.lookup(Input);
    }
    if (Domain && (Low || argumentWord(C))) {
      const auto Use = Low ? c_detail::ConstantUse::LowMask
                       : Owner.getOpcode() == llvm::Instruction::And
                           ? c_detail::ConstantUse::AndOperand
                       : argumentMaskOperation(&Owner)
                           ? c_detail::ConstantUse::BitOperand
                           : c_detail::ConstantUse::Assignment;
      if (Domain.Enum && Use == c_detail::ConstantUse::Assignment)
        if (auto Name = enumeratorDisplay(Domain.Enum, C->getZExtValue()))
          return *Name;
      if (auto Text = WindowsConstants.constant(Domain, C->getZExtValue(),
                                                C->getBitWidth() / 8, Use);
          !Text.empty())
        return Text;
    }
  }
  return integerPointerOperandStr(V);
}

TypeRef LLVMCWriter::enumTypeUsedAsCallArg(const llvm::AllocaInst *Slot) const {
  if (!Slot || !Dbg)
    return {};
  for (const llvm::User *SlotUser : Slot->users()) {
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(SlotUser);
    if (!LI)
      continue;
    std::vector<const llvm::User *> Work(LI->user_begin(), LI->user_end());
    std::set<const llvm::User *> Seen;
    while (!Work.empty()) {
      const llvm::User *User = Work.back();
      Work.pop_back();
      if (!Seen.insert(User).second)
        continue;
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(User)) {
        if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(Cast))
          Work.insert(Work.end(), Cast->user_begin(), Cast->user_end());
        continue;
      }
      const auto *CB = llvm::dyn_cast<llvm::CallBase>(User);
      if (!CB)
        continue;
      const bool TypedRecord = CB->hasFnAttr(LLVMMIPSRecordCall);
      const auto FS = TypedRecord ? std::nullopt : debugCallee(*CB);
      if (!FS && !TypedRecord)
        continue;
      for (unsigned I = 0; I < CB->arg_size(); ++I) {
        if (peelIntCast(CB->getArgOperand(I)) != LI)
          continue;
        if (TypedRecord) {
          const auto Ty = mipsRecordScalarOperand(*CB, I);
          if (Ty && Ty->Kind == NdTypeKind::Struct && Ty->IsEnum)
            return Ty;
          continue;
        }
        unsigned Parameter = I;
        if (const auto Layout = recordCallArguments(*CB, *FS);
            Layout && !groupedFloatingCall(*CB, *FS)) {
          const auto Scalar =
              libc::recordCallScalarParameter(*FS, *Layout, I, libcVariant());
          if (!Scalar)
            continue;
          Parameter = *Scalar;
        }
        TypeRef Ty = debugCallArgType(*FS, Parameter, Opts);
        if (Ty && Ty->Kind == NdTypeKind::Struct && Ty->IsEnum)
          return Ty;
      }
    }
  }
  return {};
}

std::string LLVMCWriter::inplaceIntegerUpdate(const llvm::StoreInst &SI,
                                              llvm::StringRef Dest,
                                              const llvm::Value *Stored) {
  (void)SI;
  const llvm::Value *V = Stored;
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V);
    if (Cast &&
        llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(Cast)) {
      // A compound assignment evaluates in the destination's width. It cannot
      // replace arithmetic that deliberately narrows or extends its result.
      return {};
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
            Prev && Prev != V) {
          V = Prev;
          continue;
        }
      }
    }
    break;
  }
  const auto *BO = llvm::dyn_cast_or_null<llvm::BinaryOperator>(V);
  if (!BO)
    return {};
  const bool Sub = BO->getOpcode() == llvm::Instruction::Sub;
  if (BO->getOpcode() != llvm::Instruction::Add && !Sub)
    return {};
  const llvm::Value *Base = BO->getOperand(0);
  const auto *CI =
      llvm::dyn_cast<llvm::ConstantInt>(peelIntegerView(BO->getOperand(1)));
  if (!CI && !Sub) {
    CI = llvm::dyn_cast<llvm::ConstantInt>(peelIntegerView(BO->getOperand(0)));
    Base = BO->getOperand(1);
  }
  if (!CI || CI->getBitWidth() > 64 || CI->isZero())
    return {};
  int64_t Delta = CI->getSExtValue();
  if (Sub) {
    if (CI->getValue().isMinSignedValue())
      return {};
    Delta = -Delta;
  }
  if (Delta == 0)
    return {};
  if (BO->getType() != Stored->getType() || valueStr(Base) != Dest)
    return {};
  const uint64_t Abs =
      Delta > 0 ? static_cast<uint64_t>(Delta) : static_cast<uint64_t>(-Delta);
  return Dest.str() + (Delta > 0 ? " += " : " -= ") + std::to_string(Abs);
}

std::string LLVMCWriter::integerCallStoredText(const llvm::Value *Stored,
                                               bool AsInteger) {
  // An integer destination takes an integer even where the value's printer
  // spells a pointer (`(char*)&frame0 + 24`, a constructor's `this`).
  auto Text = [&](const llvm::Value *V) {
    return AsInteger ? integerPointerOperandStr(V) : valueStr(V);
  };
  const llvm::Value *V = Stored;
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      if (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(Cast)) {
        return Text(Stored);
      }
    }
    if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(V)) {
      llvm::Type *Ty = CB->getType();
      if (Ty && Ty->isIntegerTy() && !Ty->isIntegerTy(1))
        return Text(CB);
      break;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
            Prev && Prev != V) {
          V = Prev;
          continue;
        }
      }
    }
    break;
  }
  return Text(Stored);
}

std::string LLVMCWriter::enumStoredText(const llvm::AllocaInst *Slot,
                                        const llvm::Value *Stored) {
  // The declaration owns the carrier even when address folding spells a
  // frame pointer for an integer LLVM value. This also applies to saved
  // registers whose frame reads are omitted as dead restoration work.
  const std::string RHS = Slot && Slot->getAllocatedType()->isIntegerTy() &&
                                  !recordPointerAllocaType(Slot)
                              ? integerPointerOperandStr(Stored)
                              : valueStr(Stored);
  if (!Slot)
    return RHS;
  if (Opts.Format == BinaryFormat::COFF && !Opts.PreserveLLVMFunctionTypes) {
    if (llvm::isa<llvm::ConstantInt>(Stored) && ArgumentFlow.lookup(Slot))
      return argumentOperand(*Slot, Stored);
    return RHS;
  }
  const auto *CI =
      llvm::dyn_cast_or_null<llvm::ConstantInt>(peelIntegerView(Stored));
  if (!CI)
    return RHS;
  if (TypeRef Ty = enumTypeUsedAsCallArg(Slot))
    if (auto Name = enumeratorDisplay(Ty, CI->getZExtValue()))
      return *Name;
  return RHS;
}

std::string LLVMCWriter::comparedOperandText(const llvm::Value *V,
                                             const llvm::Value *Other) {
  const std::string Text = valueStr(peelIntegerView(V));
  const auto *CI = llvm::dyn_cast_or_null<llvm::ConstantInt>(
      peelIntCast(peelIntegerView(V)));
  if (!CI || !Other)
    return Text;
  const llvm::Value *Typed = peelIntCast(peelIntegerView(Other));
  const auto *LI = llvm::dyn_cast_or_null<llvm::LoadInst>(Typed);
  if (!LI)
    return Text;
  auto Acc = typedLoadAccess(*LI);
  if (!Acc)
    return Text;
  if (auto Name = enumeratorDisplay(Acc->Type, CI->getZExtValue()))
    return *Name;
  return Text;
}

namespace {
const X86LinuxPatchSites::Logger *linkedLogger(const BinaryImage &Img,
                                               const llvm::CallBase &Call) {
  if (!Call.getFunctionType()->isVarArg())
    return nullptr;
  const auto Entry = linkedCalleeAddress(Call);
  if (!Entry)
    return nullptr;
  const auto &Loggers = Img.X86LinuxSites->Loggers;
  auto It = Loggers.find(*Entry);
  if (It == Loggers.end() || !It->second.FixedCount ||
      It->second.FixedCount != Call.getFunctionType()->getNumParams())
    return nullptr;
  return &It->second;
}

// The narrow literal check proves the terminator within the mapped bytes,
// symbol extent and relocation constraints. Parse the original bytes, not
// the escaped spelling (which could include an octal printk prefix).
std::optional<std::string>
kernelLogLiteral(const BinaryImage &Img, va_t Address,
                 const RelocationProvenanceIndex *Relocations,
                 CDataSymbolSizes &Sizes, llvm::StringRef *Bytes = nullptr) {
  auto Literal = imageStringLiteral(&Img, Address, /*AllowEmpty=*/true,
                                    /*Narrow=*/true, Relocations, &Sizes);
  if (!Literal)
    return std::nullopt;
  const auto *Seg = Img.getSegmentFor(Address);
  if (!Seg || Address - Seg->VA >= Seg->Data.size())
    return std::nullopt;
  // An escaped literal is at least as long as the original byte string.
  const auto Tail = llvm::ArrayRef(Seg->Data)
                        .drop_front(Address - Seg->VA)
                        .take_front(Literal->size());
  const auto End = llvm::find(Tail, 0);
  if (End == Tail.end() ||
      !isX86LinuxLogData(Img, Address, End - Tail.begin() + 1))
    return std::nullopt;
  if (Bytes)
    *Bytes = llvm::StringRef(reinterpret_cast<const char *>(Tail.data()),
                             End - Tail.begin());
  return Literal;
}

using FrameOffset =
    llvm::function_ref<std::optional<uint64_t>(const llvm::Value *)>;

// Optimization can fold one side of an i386 cdecl pointer/word
// round trip but leave the other side on a push or a named operand.
const llvm::Value *loggerWord(const llvm::Value *V) {
  while (const auto *Cast = llvm::dyn_cast<llvm::Operator>(V)) {
    if (Cast->getOpcode() == llvm::Instruction::PtrToInt) {
      if (!V->getType()->isIntegerTy(32) ||
          Cast->getOperand(0)->getType()->getPointerAddressSpace())
        break;
    } else if (Cast->getOpcode() != llvm::Instruction::IntToPtr ||
               V->getType()->getPointerAddressSpace() ||
               !Cast->getOperand(0)->getType()->isIntegerTy(32)) {
      break;
    }
    V = Cast->getOperand(0);
  }
  return V;
}

// A push from memory may load the next argument from an incoming
// object. An independent load or a read from this frame is not a push.
bool loadsLoggerArgument(const llvm::LoadInst &Load, const llvm::Value *Arg) {
  if (!Load.isSimple() || !Load.getType()->isIntegerTy(32) ||
      Load.getPointerAddressSpace() || loggerWord(Arg) != &Load)
    return false;
  const llvm::Value *Base = Load.getPointerOperand();
  if (const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Base)) {
    Base = Cast->getOperand(0);
    if (const auto *Ext = llvm::dyn_cast<llvm::ZExtInst>(Base))
      Base = Ext->getOperand(0);
    if (!Base->getType()->isIntegerTy(32))
      return false;
    if (const auto *Add = llvm::dyn_cast<llvm::BinaryOperator>(Base);
        Add && Add->getOpcode() == llvm::Instruction::Add &&
        llvm::isa<llvm::ConstantInt>(Add->getOperand(1)))
      Base = Add->getOperand(0);
  }
  return llvm::isa<llvm::Argument>(Base);
}

// A cdecl push can survive next to LLVM's explicit argument when other
// locals escape. Require the same block and an exact descending prefix;
// the call and each stored word must carry identical bits.
bool storesLoggerArgument(const llvm::StoreInst &Push,
                          const llvm::CallBase &Call, unsigned Index,
                          FrameOffset Offset) {
  if (Push.getParent() != Call.getParent() || !Push.isSimple() ||
      !Push.getValueOperand()->getType()->isIntegerTy(32))
    return false;
  auto Top = Offset(Push.getPointerOperand());
  if (!Top || *Top < 4ULL * Index)
    return false;
  const auto Base = *Top - 4ULL * Index;
  for (auto *I = Push.getNextNode(); I; I = I->getNextNode()) {
    if (I == &Call)
      return Index == 0;
    if (!I->mayReadOrWriteMemory())
      continue;
    if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(I)) {
      if (!Index || !loadsLoggerArgument(*Load, Call.getArgOperand(Index - 1)))
        return false;
      continue;
    }
    const auto *Store = llvm::dyn_cast<llvm::StoreInst>(I);
    if (!Store || !Store->isSimple() ||
        !Store->getValueOperand()->getType()->isIntegerTy(32))
      return false;
    auto Slot = Offset(Store->getPointerOperand());
    if (!Slot || *Slot % 4)
      return false;
    if (*Slot < Base || *Slot > *Top)
      continue;
    if (!Index || *Slot != Base + 4ULL * (Index - 1))
      return false;
    const auto *Argument = Call.getArgOperand(--Index);
    if (loggerWord(Store->getValueOperand()) != loggerWord(Argument))
      return false;
  }
  return false;
}

// A scalar PHI or select has no inherent pointer identity. Only a full-width
// conversion feeding a verified format or %s slot can replace a linked
// address on its incoming edge. %p observes the address; a scanner
// writes through its conversion operands.
std::optional<std::string> mergedStringLiteral(
    const BinaryImage &Img, const llvm::Instruction &Merge, va_t Incoming,
    const LLVMCAnalysisState &Analysis, FrameOffset Offset,
    const RelocationProvenanceIndex *Relocations, CDataSymbolSizes &Sizes,
    llvm::function_ref<std::optional<va_t>(const llvm::Value *)> AddressOf) {
  // A loop-carried PHI can feed itself on the edge that skips the
  // logger. Require a single observable consumer of the merged value.
  const llvm::Use *Use = nullptr;
  const llvm::StoreInst *Push = nullptr;
  for (const auto &U : Merge.uses()) {
    const auto *User = U.getUser();
    if (User == &Merge)
      continue;
    // A void function's ABI carrier is not an observation of the word.
    // Keep every live scalar return, even if the bit pattern is a string.
    if (const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(User);
        Ret && llvm_value_provenance::returnsNoValue(*Ret->getFunction()))
      continue;
    // LLVM can sink two pushes into one store of the selected format.
    if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User);
        Store && Store->getValueOperand() == &Merge) {
      if (Analysis.DeadFrameStores.count(Store))
        continue;
      if (Push || Img.Arch != Arch::X86)
        return std::nullopt;
      Push = Store;
      continue;
    }
    if (Use)
      return std::nullopt;
    Use = &U;
  }
  if (!Use)
    return std::nullopt;
  if (const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Use->getUser())) {
    if (!Cast->hasOneUse() || Cast->getAddressSpace() != 0)
      return std::nullopt;
    Use = &*Cast->use_begin();
    // A co-selected i386 definition can preserve the original word ABI.
    // O0 spells the round-trip explicitly; optimization removes both casts.
    if (const auto *Word = llvm::dyn_cast<llvm::PtrToIntInst>(Use->getUser())) {
      if (!Word->hasOneUse() || Word->getType() != Merge.getType())
        return std::nullopt;
      Use = &*Word->use_begin();
    }
  }
  const auto *Call = llvm::dyn_cast<llvm::CallBase>(Use->getUser());
  if (!Call || !Call->isArgOperand(Use))
    return std::nullopt;
  const auto *Log = linkedLogger(Img, *Call);
  if (!Log)
    return std::nullopt;
  const unsigned Index = Call->getArgOperandNo(Use);
  if (Use->get()->getType()->isIntegerTy() &&
      (Img.Arch != Arch::X86 || Index != Log->formatIndex() ||
       Call->getCalledFunction()->isDeclaration()))
    return std::nullopt;
  if (Push && !storesLoggerArgument(*Push, *Call, Index, Offset))
    return std::nullopt;
  if (Index == Log->formatIndex())
    return kernelLogLiteral(Img, Incoming, Relocations, Sizes);
  if (Log->Scan || Index < Log->FixedCount)
    return std::nullopt;
  const auto Format = AddressOf(Call->getArgOperand(Log->formatIndex()));
  llvm::StringRef Text;
  if (!Format || !kernelLogLiteral(Img, *Format, Relocations, Sizes, &Text))
    return std::nullopt;
  llvm::SmallVector<uint16_t, 64> Units(Text.bytes_begin(), Text.bytes_end());
  const auto Types =
      linuxFormatArgumentTypes(Units, Img.getPointerSize(), false);
  if (!Types || Types->size() != Call->arg_size() - Log->FixedCount)
    return std::nullopt;
  const auto &Type = (*Types)[Index - Log->FixedCount];
  if (Type->Kind != NdTypeKind::Ptr || !Type->Pointee ||
      Type->Pointee->Kind != NdTypeKind::Int || Type->Pointee->Size != 1)
    return std::nullopt;
  return kernelLogLiteral(Img, Incoming, Relocations, Sizes);
}

// The optimizer can split a single word join into a select and several
// PHIs. Only cross a merge if there is no independent use of its input.
const llvm::Instruction *exclusiveWordMerge(const llvm::Instruction &Merge) {
  const auto *Result = &Merge;
  llvm::SmallPtrSet<const llvm::Instruction *, 4> Seen;
  while (Result->hasOneUse()) {
    const auto *Next = llvm::dyn_cast<llvm::Instruction>(*Result->user_begin());
    if (!Next || !llvm::isa<llvm::PHINode, llvm::SelectInst>(Next) ||
        Next->getType() != Merge.getType())
      break;
    if (!Seen.insert(Next).second)
      return nullptr;
    Result = Next;
  }
  return Result;
}

// A full-width integer merge may select the table installed into an
// object and used for a call. Prove a dereference feeding the indirect
// callee, not just an inttoptr or a store of the same numeric bits.
bool storedDispatchTable(const llvm::Instruction *Table) {
  bool Stored = false, Called = false;
  for (const auto *User : Table->users()) {
    if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User)) {
      if (Store->getValueOperand() != Table)
        return false;
      Stored = true;
      continue;
    }
    // O0 can retain a dead register join after the call.
    if (llvm::isa<llvm::PHINode>(User) && User->use_empty())
      continue;
    // LowIR represents i386 effective addresses in a 64-bit carrier.
    if (const auto *Wide = llvm::dyn_cast<llvm::ZExtInst>(User)) {
      if (!Table->getType()->isIntegerTy(32) ||
          !Wide->getType()->isIntegerTy(64) || !Wide->hasOneUse())
        return false;
      User = *Wide->user_begin();
    }
    const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(User);
    if (!Cast || Cast->getAddressSpace() || !Cast->hasOneUse())
      return false;
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(*Cast->user_begin());
    if (!Load || Load->getType() != Table->getType() || !Load->hasOneUse())
      return false;
    const auto *Target =
        llvm::dyn_cast<llvm::IntToPtrInst>(*Load->user_begin());
    if (!Target || Target->getAddressSpace() || !Target->hasOneUse())
      return false;
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(*Target->user_begin());
    if (!Call || Call->getCalledOperand() != Target)
      return false;
    Called = true;
  }
  return Stored && Called;
}

bool kernelStringSlot(const BinaryImage &Img, const llvm::CallBase &Call,
                      unsigned Index) {
  if (Call.getFunctionType()->isVarArg()) {
    const auto *Log = linkedLogger(Img, Call);
    return Log && Index == Log->formatIndex();
  }
  const auto Entry = linkedCalleeAddress(Call);
  return Entry && isX86LinuxPathArgument(Img, *Entry, Call.arg_size(), Index);
}
} // namespace

bool LLVMCWriter::forwardsPrintFormat(const llvm::CallBase &Call) const {
  if (!Img || Opts.Format != BinaryFormat::COFF || !Call.getCalledFunction() ||
      Call.arg_empty() || Call.getMetadata("neverd.source.analyst-call") ||
      userDeclaresRoutine(printedCalleeName(Call)))
    return false;
  const auto *Type = Call.getArgOperand(0)->getType();
  if (!Type->isIntegerTy(Img->getPointerSize() * 8) &&
      !(Type->isPointerTy() && !Type->getPointerAddressSpace()))
    return false;
  const auto Entry = linkedCalleeAddress(Call);
  return Entry && med_calling_conv_detail::windowsPrintForwarder(*Img, *Entry);
}

std::string LLVMCWriter::mergeOperandStr(const llvm::Instruction &Merge,
                                         const llvm::Value *Operand) {
  // Preserve each arm of a conditional format choice. A second use,
  // including a pointer comparison, still needs the original address.
  if (Opts.Format == BinaryFormat::COFF && Merge.hasOneUse() &&
      Merge.getType()->isIntegerTy() && llvm::isa<llvm::Constant>(Operand))
    if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(*Merge.user_begin());
        Call && !Call->arg_empty() && Call->getArgOperand(0) == &Merge &&
        forwardsPrintFormat(*Call))
      if (const auto Address = imageDataVA(Operand))
        if (auto Literal =
                imageStringLiteral(Img, *Address,
                                   /*AllowEmpty=*/true,
                                   /*Narrow=*/true, Relocations, &SymbolSizes))
          return "(" + typeToCLLVM(Merge.getType()) + ")(uintptr_t)(" +
                 *Literal + ")";
  const auto *Number = llvm::dyn_cast<llvm::ConstantInt>(Operand);
  if (Img && Img->X86LinuxSites &&
      Operand->getType()->isIntegerTy(Img->getPointerSize() * 8)) {
    // The same literal can arrive as a link-time word or as the address
    // of bytes in the lifted image. Keep the single-consumer check for both.
    const auto *Expr = llvm::dyn_cast<llvm::ConstantExpr>(Operand);
    std::optional<va_t> Incoming;
    if (Number)
      Incoming = Number->getZExtValue();
    else if (Expr && Expr->getOpcode() == llvm::Instruction::PtrToInt)
      Incoming = imageDataVA(Expr);
    const auto *Result = Incoming ? exclusiveWordMerge(Merge) : nullptr;
    if (!Result)
      return argumentOperand(Merge, Operand);
    if (auto Literal = mergedStringLiteral(
            *Img, *Result, *Incoming, Analysis,
            [&](const llvm::Value *V) -> std::optional<uint64_t> {
              if (auto Slot = peelPointerOffset(V);
                  Slot && Slot->first == SyntheticFrame)
                return Slot->second;
              return std::nullopt;
            },
            Relocations, SymbolSizes,
            [&](const llvm::Value *V) { return imageDataVA(V); }))
      return "(" + typeToCLLVM(Merge.getType()) + ")(uintptr_t)(" + *Literal +
             ")";
    if (Number && !Img->IsRelocatable && storedDispatchTable(Result)) {
      const auto *S = Img->findSymbolAt(Number->getZExtValue());
      if (S && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
          S->Origin == NameOrigin::Stated && S->Size >= Img->getPointerSize() &&
          Img->isDataAddress(S->Addr) && !Img->hasBytePatchIn(S->Addr, S->Size))
        if (auto Backing = imageByteArrayBacking(Number, S->Size);
            Backing && llvm_original_image::isMarked(*Backing->first)) {
          const auto Base = S->Addr - Backing->second;
          return "(" + typeToCLLVM(Merge.getType()) + ")(uintptr_t)(" +
                 namedImageObject(Base) + " + " +
                 std::to_string(Backing->second) + ")";
        }
    }
  }
  return argumentOperand(Merge, Operand);
}

std::string LLVMCWriter::callArgStr(const llvm::Value *Arg,
                                    const llvm::CallBase &Call, unsigned ArgIdx,
                                    bool *PointerSpelling) {
  if (PointerSpelling)
    *PointerSpelling = false;
  if (const auto *String = sourceStringArgument(Arg, Call, ArgIdx)) {
    if (PointerSpelling)
      *PointerSpelling = true;
    return "\"" + escapeCString(String->getAsCString()) + "\"";
  }
  // A shared image mirror may also carry a short format inside a much
  // larger object. Only this exact call slot is known to read text.
  if (Img && Img->X86LinuxSites && llvm::isa<llvm::Constant>(Arg) &&
      ArgIdx < Call.getFunctionType()->getNumParams() &&
      (Arg->getType()->isPointerTy() ||
       Arg->getType()->isIntegerTy(Img->getPointerSize() * 8)) &&
      kernelStringSlot(*Img, Call, ArgIdx))
    if (const auto Address = imageDataVA(Arg))
      if (auto Literal =
              kernelLogLiteral(*Img, *Address, Relocations, SymbolSizes)) {
        if (Arg->getType()->isIntegerTy())
          return "(" + typeToCLLVM(Arg->getType()) + ")(uintptr_t)(" +
                 *Literal + ")";
        if (PointerSpelling)
          *PointerSpelling = true;
        return *Literal;
      }
  // A declared C string parameter fixes the byte width, including a short
  // literal whose following bytes would fail a generic wide-string probe.
  if (const llvm::Function *Callee = Call.getCalledFunction();
      Callee && ((Callee->isDeclaration() &&
                  libc::isCStringParameter(printedCalleeName(Call), ArgIdx)) ||
                 (ArgIdx == 0 && llvm::isa<llvm::Constant>(Arg) &&
                  forwardsPrintFormat(Call))))
    if (const auto Address = imageDataVA(Arg))
      if (const auto Literal =
              imageStringLiteral(Img, *Address,
                                 /*AllowEmpty=*/true,
                                 /*Narrow=*/true, Relocations, &SymbolSizes)) {
        if (PointerSpelling)
          *PointerSpelling = true;
        return *Literal;
      }
  const llvm::BasicBlock *BB = Call.getParent();
  if (const llvm::PHINode *Phi = joinPhiForCallArg(Arg, BB)) {
    checkJoinCallRead(*Phi);
    return DeferredUnknownFlags.count(Phi) ? deferredValueText(Phi)
                                           : getName(Phi);
  }
  if (const llvm::LoadInst *ArgLoad =
          llvm::dyn_cast<llvm::LoadInst>(peelCastFreeze(Arg))) {
    if (auto It = SelectUseText.find(ArgLoad); It != SelectUseText.end())
      return It->second;
  }
  if (const llvm::AllocaInst *Slot = joinAllocaForCallArg(Arg, Call)) {
    if (auto Fwd = ForwardedFieldArgs.find(Slot);
        Fwd != ForwardedFieldArgs.end()) {
      if (PointerSpelling)
        *PointerSpelling = Fwd->second.Pointer;
      return Fwd->second.Text;
    }
    if (Slot != PhiTailSlot)
      return getName(Slot);
  }
  if (const MsvcCallee *Msvc = msvcMember(printedCalleeName(Call))) {
    const TypeRef Expected = msvcExpectedCallArgType(*Msvc, ArgIdx);
    if (Expected && Expected->Kind == NdTypeKind::Int) {
      const llvm::Value *Inner = peelIntegerView(Arg);
      if (Inner && Inner != Arg)
        return valueStr(Inner);
    }
  }
  // A runtime declaration's plain int parameter is already the source
  // contract. Importing a debug enum here can define the CRT's own enum a
  // second time beside stdlib.h when optimization exposes its constant.
  const LibraryCallee Runtime = libraryCallee(Call);
  if (Runtime.Prototype && ArgIdx < Runtime.Prototype->ParamCount &&
      Runtime.Prototype->Params[ArgIdx] == "int")
    return valueStr(Arg, PointerSpelling);
  const auto DisplayEnum = [&](uint64_t Value) -> std::optional<std::string> {
    const auto Function = debugCallee(Call);
    if (!Function)
      return std::nullopt;
    const TypeRef Type = debugCallArgType(*Function, ArgIdx, Opts);
    if (Runtime.Prototype && ArgIdx < Runtime.Prototype->ParamCount) {
      llvm::StringRef Parameter = Runtime.Prototype->Params[ArgIdx];
      // A debug enum cannot replace the runtime's different enum merely
      // because both transport the same integer bits.
      if (Parameter.consume_front("enum ") &&
          (!Type || cNamedTypeSpelling(Type->SourceName) != Parameter))
        return std::nullopt;
    }
    return enumeratorDisplay(Type, Value);
  };
  if (const auto *CI =
          llvm::dyn_cast<llvm::ConstantInt>(peelIntegerView(Arg))) {
    if (auto Name = DisplayEnum(CI->getZExtValue()))
      return *Name;
  }
  if (auto Imm = foldImmediate(Arg)) {
    uint64_t Val = 0;
    if (!llvm::StringRef(*Imm).getAsInteger(0, Val))
      if (auto Name = DisplayEnum(Val))
        return *Name;
  }
  std::string Text = valueStr(Arg, PointerSpelling);
  const auto *Direct = Call.getCalledFunction();
  if (!Opts.EmitComments || !Img || Img->Format != BinaryFormat::COFF ||
      (Direct && !Direct->isDeclaration()) ||
      Text.find('"') != std::string::npos)
    return Text;
  // Unlike imageDataVA, a format operand can point into a code section.
  // Only look through a pointer-width address, never a load or truncation.
  const llvm::Value *Bits = Arg;
  if (const auto *Cast = llvm::dyn_cast<llvm::Operator>(Arg);
      Cast && Cast->getOpcode() == llvm::Instruction::IntToPtr &&
      Arg->getType()->getPointerAddressSpace() == 0)
    Bits = Cast->getOperand(0);
  const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Bits);
  const auto Address = CI ? codeSectionAddress(*CI) : std::nullopt;
  if (!Address)
    return Text;
  const std::string Name = printedCalleeName(Call);
  if (!userDeclaresRoutine(Name))
    if (auto Note = codeFormatStringComment(*Img, *Address, Name, ArgIdx))
      Text += " /* " + *Note + " */";
  return Text;
}

bool LLVMCWriter::declaredParameterIsInteger(const llvm::CallBase &Call,
                                             llvm::StringRef CalleeName,
                                             unsigned ArgIdx) const {
  // Headers and the MSVC table declare their own prototypes, and a module's
  // own definition its C one: the source pointer definitionSourceTypes gives
  // a parameter, and the LLVM type of any other, which debug information
  // types as an integer if at all (the definition's ParamTypeStr). Others are
  // declared as LLVM types them.  A call through a pointer casts it to the
  // call's own LLVM type (indirectCalleeType), and an import named for its
  // slot is declared without parameters.
  if (Opts.PreserveLLVMFunctionTypes)
    return ArgIdx < Call.getFunctionType()->getNumParams() &&
           Call.getFunctionType()->getParamType(ArgIdx)->isIntegerTy();
  const llvm::Function *Callee = Call.getCalledFunction();
  if (!Callee) {
    if (llvm::isa<llvm::InlineAsm>(Call.getCalledOperand()) ||
        !resolveImportCalleeName(Call.getCalledOperand()).empty())
      return false;
  } else if (Callee->isIntrinsic() || libc::isKnownFunction(CalleeName) ||
             msvcMember(CalleeName)) {
    return false;
  } else if (!Callee->isDeclaration() && !OnlyFunction) {
    const auto &Source = definitionSourceTypes(*Callee).Parameters;
    if (ArgIdx < Source.size() && Source[ArgIdx].Type)
      return false;
  }
  const llvm::FunctionType *Type =
      Callee ? Callee->getFunctionType() : Call.getFunctionType();
  return ArgIdx < Type->getNumParams() &&
         Type->getParamType(ArgIdx)->isIntegerTy();
}

bool LLVMCWriter::spellsFrameBytes(const llvm::Value &Address,
                                   llvm::StringRef Text) {
  const auto Peeled = peelPointerOffset(&Address);
  const auto *Frame =
      Peeled ? llvm::dyn_cast<llvm::AllocaInst>(Peeled->first) : nullptr;
  if (!Frame || !Frame->getAllocatedType()->isArrayTy())
    return false;
  const std::string Name = "&" + getName(Frame);
  return Text == Name || Text.starts_with("((char*)" + Name + " ");
}

std::string LLVMCWriter::objectAddressArgument(const llvm::Value &Pointer,
                                               std::string Text,
                                               const TypeRef &Declared,
                                               bool Header) const {
  if (Header && !Pointer.getType()->isPointerTy())
    return Text;
  // The address of a frame slot, as valueStr spells it.
  std::optional<TypedAccess> Address =
      frameSlotAccess(&Pointer, 0, /*AddressOf=*/true);
  if (!Address)
    Address = frameSlotAccess(&Pointer, 8, /*AddressOf=*/true);
  const bool InFrame = Address.has_value();
  // The first member has the address of the enclosing record but its
  // pointer type can be different. Check the exact spelling valueStr chose.
  if (!InFrame && llvm::StringRef(Text).starts_with("&") &&
      !llvm::isa<llvm::LoadInst>(Pointer)) {
    if (auto Member = addressedRecordMember(&Pointer);
        Member && Member->Type &&
        llvm::StringRef(Text).drop_front() == Member->Text)
      Address = TypedAccess{Text, NdType::makePtr(Member->Type), {}};
  }
  if (!Address || Address->Text != Text || !Address->Type ||
      Address->Type->Kind != NdTypeKind::Ptr || !Address->Type->Pointee ||
      Address->Type->Pointee->Kind == NdTypeKind::Void)
    return Text;
  // A synthesized word names the start, not the extent, of a stack
  // buffer. Even through void *, a checked header sees only the word's
  // size. Take the address in the actual backing record instead. Keep
  // declared objects and analyst-provided views at their stated bounds.
  if (InFrame && Header && FrameRecord && !FrameRecordBounds &&
      (!Opts.FrameVariables || Opts.FrameVariables->empty())) {
    const auto Location = peelPointerOffset(&Pointer);
    const auto Slot = FrameSlots.find(Location->second);
    if (Slot == FrameSlots.end() || !Slot->second.DebugType)
      return "(void *)" + frameRecordByteAddress(Location->second);
  }
  // A void * parameter takes any object pointer, and one of the member's own
  // type takes its address as it is.
  if (!Declared || Declared->Kind != NdTypeKind::Ptr ||
      (Declared->Pointee && Declared->Pointee->Kind != NdTypeKind::Void &&
       (!hasCSpelling(Declared) ||
        typeToC(Declared) != typeToC(Address->Type))))
    return "(void *)" + Text;
  return Text;
}

// Keep the writer's inlining decisions. A materialized call already
// executes in the header: printing it again here duplicates its effects
// and would treat an inline-asm result as an indirect call.
std::string LLVMCWriter::nestedConditionText(const llvm::BasicBlock *BB) {
  const auto *Br = llvm::cast<llvm::CondBrInst>(BB->getTerminator());
  decltype(AllocaLastValues) SavedLast;
  decltype(AllocaImmediates) SavedImm;
  SavedLast.swap(AllocaLastValues);
  SavedImm.swap(AllocaImmediates);
  for (const auto &Local : *BB)
    if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Local))
      if (const auto *Slot = asAllocaPointer(SI->getPointerOperand()))
        AllocaLastValues[Slot] = SI->getValueOperand();
  std::string Text = condStr(Br->getCondition());
  SavedLast.swap(AllocaLastValues);
  SavedImm.swap(AllocaImmediates);
  return Text;
}

bool LLVMCWriter::writeExclusiveSkip(
    llvm::ArrayRef<const llvm::BasicBlock *> Headers,
    llvm::ArrayRef<const llvm::BasicBlock *> Arms,
    llvm::ArrayRef<char> ArmOnTrue, const llvm::BasicBlock *Tail,
    llvm::ArrayRef<const llvm::BasicBlock *> Owned,
    llvm::ArrayRef<const llvm::BasicBlock *> FlatConds,
    llvm::ArrayRef<char> FlatTaken, llvm::ArrayRef<unsigned> FlatCounts,
    llvm::ArrayRef<const llvm::BasicBlock *> Elided, int Indent) {
  if (Headers.size() < 2 || !Tail || Headers.size() != Arms.size() ||
      Headers.size() != ArmOnTrue.size() || FlatCounts.size() != Headers.size())
    return false;
  unsigned CondTotal = 0;
  for (unsigned Count : FlatCounts)
    CondTotal += Count;
  if (CondTotal != FlatConds.size() || CondTotal != FlatTaken.size())
    return false;
  (void)ArmOnTrue;
  auto Group = [](std::string Text) {
    if (Text.find("&&") != std::string::npos ||
        Text.find("||") != std::string::npos)
      return "(" + Text + ")";
    return Text;
  };
  llvm::SmallVector<std::string, 4> Conds;
  size_t Base = 0;
  for (size_t I = 0; I < Headers.size(); ++I) {
    std::string Cond;
    for (unsigned J = 0; J < FlatCounts[I]; ++J) {
      const llvm::BasicBlock *Header = FlatConds[Base + J];
      std::string Part =
          I == 0 && J == 0
              ? condStr(llvm::cast<llvm::CondBrInst>(Header->getTerminator())
                            ->getCondition())
              : nestedConditionText(Header);
      if (!FlatTaken[Base + J])
        Part = invertCondition(
            llvm::cast<llvm::CondBrInst>(Header->getTerminator())
                ->getCondition(),
            std::move(Part));
      if (Part.empty())
        return false;
      if (!Cond.empty())
        Cond += " && ";
      Cond += Group(std::move(Part));
    }
    Base += FlatCounts[I];
    Conds.push_back(std::move(Cond));
  }
  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> OwnedSet(Owned.begin(),
                                                           Owned.end());
  for (const llvm::BasicBlock *BB : Owned) {
    InlinedFallthroughBlocks.insert(BB);
    ReferencedBlocks.erase(BB);
  }
  for (const llvm::BasicBlock *BB : FlatConds) {
    if (BB == Headers.front())
      continue;
    InlinedFallthroughBlocks.insert(BB);
    ReferencedBlocks.erase(BB);
  }
  for (const llvm::BasicBlock *BB : Arms) {
    InlinedFallthroughBlocks.insert(BB);
    ReferencedBlocks.erase(BB);
  }
  for (const llvm::BasicBlock *BB : Elided) {
    InlinedFallthroughBlocks.insert(BB);
    ReferencedBlocks.erase(BB);
  }
  ReferencedBlocks.erase(Tail);
  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Seen;
  std::function<void(size_t, int, bool)> WriteChain;
  WriteChain = [&](size_t Index, int Depth, bool SameLine) {
    if (!SameLine)
      emitIndent(Depth);
    OS << "if (" << Conds[Index] << ") {\n";
    writeExclusiveArm(Arms[Index], Tail, OwnedSet, nullptr, Seen, Depth + 1);
    if (Index + 1 == Headers.size()) {
      emitIndent(Depth);
      OS << "}\n";
      return;
    }
    if (!conditionNeedsStatements(Headers[Index + 1])) {
      emitIndent(Depth);
      OS << "} else ";
      WriteChain(Index + 1, Depth, true);
      return;
    }
    emitIndent(Depth);
    OS << "} else {\n";
    {
      decltype(KnownImmediates) Keep;
      KnownImmediates.swap(Keep);
      AllocaImmediates.clear();
      AllocaLastValues.clear();
    }
    for (llvm::Instruction &Inst :
         *const_cast<llvm::BasicBlock *>(Headers[Index + 1])) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      writeInstruction(Inst, Depth + 1);
    }
    WriteChain(Index + 1, Depth + 1, false);
    emitIndent(Depth);
    OS << "}\n";
  };
  WriteChain(0, Indent, false);
  ReferencedBlocks.erase(Tail);
  return true;
}

void LLVMCWriter::writeExclusiveArm(
    const llvm::BasicBlock *BB, const llvm::BasicBlock *Tail,
    const llvm::SmallPtrSetImpl<const llvm::BasicBlock *> &Owned,
    const llvm::BasicBlock *Stop,
    llvm::SmallPtrSetImpl<const llvm::BasicBlock *> &Seen, int Indent) {
  if (!BB || BB == Tail || BB == Stop || !Owned.count(BB))
    return;
  if (!Seen.insert(BB).second)
    return;
  AfterCxxThrow = false;
  {
    decltype(KnownImmediates) Keep;
    for (const llvm::Instruction &Inst : *BB) {
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
      if (!Phi)
        break;
      if (auto It = KnownImmediates.find(Phi); It != KnownImmediates.end())
        Keep[Phi] = It->second;
    }
    KnownImmediates.swap(Keep);
    AllocaImmediates.clear();
    AllocaLastValues.clear();
  }
  auto RawRegisterDtor = [&](llvm::Instruction &Inst) {
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
    if (!Call || Call->arg_empty())
      return false;
    const std::string Callee = printedCalleeName(*Call);
    if (Callee.size() < 5 || Callee.compare(Callee.size() - 5, 5, "_dtor") != 0)
      return false;
    const std::string Arg = callArgStr(Call->getArgOperand(0), *Call, 0);
    const auto Under = Arg.rfind('_');
    if (Arg.empty() || Under == std::string::npos || Under == 0 ||
        Under + 1 >= Arg.size() ||
        !std::isupper(static_cast<unsigned char>(Arg[0])))
      return false;
    for (size_t C = 0; C < Arg.size(); ++C) {
      const unsigned char Ch = static_cast<unsigned char>(Arg[C]);
      if (C < Under) {
        if (!std::isupper(Ch) && !std::isdigit(Ch))
          return false;
      } else if (C > Under && !std::isdigit(Ch))
        return false;
    }
    return true;
  };
  for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(BB)) {
    if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    if (RawRegisterDtor(Inst))
      continue;
    writeInstruction(Inst, Indent);
  }
  const llvm::Instruction *Term = BB->getTerminator();
  if (!Term)
    return;
  if (llvm::isa<llvm::ReturnInst>(Term) ||
      llvm::isa<llvm::UnreachableInst>(Term)) {
    writeInstruction(*const_cast<llvm::Instruction *>(Term), Indent);
    return;
  }
  auto Resolve = [&](const llvm::BasicBlock *Raw) -> const llvm::BasicBlock * {
    const llvm::BasicBlock *Pred = BB;
    const llvm::BasicBlock *Cur = Raw;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Hop;
    while (Cur && isPrintPassthrough(Cur) &&
           Cur->getSinglePredecessor() == Pred && Hop.insert(Cur).second) {
      Pred = Cur;
      const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
      if (!Br)
        break;
      Cur = Br->getSuccessor(0);
    }
    return Cur;
  };
  auto Common = [&](const llvm::BasicBlock *Left,
                    const llvm::BasicBlock *Right) -> const llvm::BasicBlock * {
    if (!Left || !Right || !Owned.count(Left) || !Owned.count(Right) ||
        Left == Tail || Right == Tail || Left == Stop || Right == Stop)
      return nullptr;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 32> FromLeft;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Work{Left};
    while (!Work.empty()) {
      const llvm::BasicBlock *Cur = Work.pop_back_val();
      if (!Cur || Cur == Tail || Cur == Stop || !Owned.count(Cur) ||
          !FromLeft.insert(Cur).second)
        continue;
      if (FromLeft.size() >
          ::neverd::limits::backend::
              kLLVMCStmtWriterLLVMCWriterWriteExclusiveArmCommonFromLeftSizeLimit)
        break;
      for (const llvm::BasicBlock *Succ : llvm::successors(Cur))
        if (Owned.count(Succ))
          Work.push_back(Succ);
    }
    llvm::SmallVector<const llvm::BasicBlock *, 16> Queue{Right};
    llvm::SmallPtrSet<const llvm::BasicBlock *, 32> SeenRight;
    for (size_t Q = 0; Q < Queue.size(); ++Q) {
      const llvm::BasicBlock *Cur = Queue[Q];
      if (!Cur || Cur == Tail || Cur == Stop || !Owned.count(Cur) ||
          !SeenRight.insert(Cur).second)
        continue;
      if (FromLeft.count(Cur))
        return Cur;
      for (const llvm::BasicBlock *Succ : llvm::successors(Cur))
        if (Owned.count(Succ))
          Queue.push_back(Succ);
    }
    return nullptr;
  };
  auto PrintReturnChain = [&](const llvm::BasicBlock *Origin,
                              const llvm::BasicBlock *Start, int Depth) {
    llvm::SmallVector<const llvm::BasicBlock *, 4> Chain;
    const llvm::BasicBlock *Cur = Start;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Local;
    while (Cur &&
           Chain.size() < ::neverd::limits::backend::
                              kLLVMCStmtWriterPrintReturnChainChainSizeLimit &&
           Local.insert(Cur).second) {
      if (Cur == Tail || Cur == Stop || Owned.count(Cur))
        return false;
      Chain.push_back(Cur);
      const llvm::Instruction *ChainTerm = Cur->getTerminator();
      if (!ChainTerm)
        return false;
      if (llvm::isa<llvm::ReturnInst>(ChainTerm) ||
          llvm::isa<llvm::UnreachableInst>(ChainTerm)) {
        // Copy stores along this edge name a constructor's returned
        // address. Print every block; the last one is the epilogue return.
        const auto SavedLast = AllocaLastValues;
        auto NoteStores = [&](const llvm::BasicBlock *Block) {
          if (!Block)
            return;
          for (const llvm::Instruction &Inst : *Block) {
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
            if (!SI)
              continue;
            if (const llvm::AllocaInst *Slot =
                    asAllocaPointer(SI->getPointerOperand()))
              AllocaLastValues[Slot] = SI->getValueOperand();
          }
        };
        llvm::SmallVector<const llvm::BasicBlock *, 8> Back;
        llvm::SmallPtrSet<const llvm::BasicBlock *, 8> BackSeen;
        const llvm::BasicBlock *Hop = Origin;
        while (Hop &&
               Back.size() <
                   ::neverd::limits::backend::
                       kLLVMCStmtWriterPrintReturnChainBackSizeLimit &&
               BackSeen.insert(Hop).second) {
          Back.push_back(Hop);
          Hop = Hop->getSinglePredecessor();
        }
        for (auto It = Back.rbegin(); It != Back.rend(); ++It)
          NoteStores(*It);
        for (size_t I = 0; I < Chain.size(); ++I) {
          NoteStores(Chain[I]);
          const llvm::Instruction *BlockTerm = Chain[I]->getTerminator();
          for (llvm::Instruction &Inst :
               *const_cast<llvm::BasicBlock *>(Chain[I])) {
            if (&Inst == BlockTerm || llvm::isa<llvm::AllocaInst>(&Inst))
              continue;
            if (RawRegisterDtor(Inst))
              continue;
            writeInstruction(Inst, Depth);
          }
          if (I + 1 == Chain.size())
            writeInstruction(*const_cast<llvm::Instruction *>(BlockTerm),
                             Depth);
        }
        AllocaLastValues = SavedLast;
        return true;
      }
      const auto *Go = llvm::dyn_cast<llvm::UncondBrInst>(ChainTerm);
      if (!Go || !Go->getSuccessor(0) || Go->getSuccessor(0) == Cur)
        return false;
      Cur = Go->getSuccessor(0);
    }
    return false;
  };
  if (const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
    const llvm::BasicBlock *Raw = Br->getSuccessor(0);
    const llvm::BasicBlock *Dest = Resolve(Raw);
    if (!Dest || Dest == Tail || Dest == Stop)
      return;
    if (!Owned.count(Dest)) {
      if (!PrintReturnChain(BB, Dest, Indent))
        writeGoto(BB, Raw, Indent);
      return;
    }
    writeExclusiveArm(Dest, Tail, Owned, Stop, Seen, Indent);
    return;
  }
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Term);
  if (!Br)
    return;
  const llvm::BasicBlock *RawT = Br->getSuccessor(0);
  const llvm::BasicBlock *RawF = Br->getSuccessor(1);
  const llvm::BasicBlock *TrueT = Resolve(RawT);
  const llvm::BasicBlock *FalseT = Resolve(RawF);
  std::string Cond = condStr(Br->getCondition());
  auto Inside = [&](const llvm::BasicBlock *Dest) {
    return Dest && Dest != Tail && Dest != Stop && Owned.count(Dest);
  };
  const llvm::BasicBlock *Merge =
      Inside(TrueT) && Inside(FalseT) ? Common(TrueT, FalseT) : nullptr;
  if (Merge == BB)
    Merge = nullptr;
  if (Merge && TrueT == Merge && FalseT == Merge) {
    writeExclusiveArm(Merge, Tail, Owned, Stop, Seen, Indent);
    return;
  }
  auto Leave = [&](const llvm::BasicBlock *Dest, const llvm::BasicBlock *Raw,
                   int Depth) {
    if (!Dest || Dest == Tail || Dest == Stop || Dest == Merge)
      return;
    if (!Owned.count(Dest)) {
      if (!PrintReturnChain(BB, Dest, Depth))
        writeGoto(BB, Raw, Depth);
      return;
    }
    writeExclusiveArm(Dest, Tail, Owned, Merge ? Merge : Stop, Seen, Depth);
  };
  auto Inverted = [&](std::string Text) {
    return invertCondition(Br->getCondition(), std::move(Text));
  };
  if (const llvm::BasicBlock *Taken = impliedPointerSuccessor(Br)) {
    const llvm::BasicBlock *Other = Taken == Br->getSuccessor(0)
                                        ? Br->getSuccessor(1)
                                        : Br->getSuccessor(0);
    auto Silent = [&](const llvm::BasicBlock *Edge) {
      const llvm::BasicBlock *Cur = Edge;
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> SeenEdge;
      while (Cur && SeenEdge.insert(Cur).second) {
        for (const llvm::Instruction &Inst : *Cur) {
          if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
            continue;
          if (instructionIsPrinted(Inst))
            return false;
        }
        const auto *Go =
            llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
        if (!Go)
          return true;
        const llvm::BasicBlock *Next = Go->getSuccessor(0);
        if (!Next || Next->getSinglePredecessor() != Cur)
          return true;
        Cur = Next;
      }
      return true;
    };
    llvm::SmallVector<const llvm::BasicBlock *, 4> DeadNull;
    if (Silent(Other) || deadNullAssignBlocks(Br, Taken, DeadNull)) {
      for (const llvm::BasicBlock *BB : DeadNull) {
        Seen.insert(BB);
        InlinedFallthroughBlocks.insert(BB);
      }
      const llvm::BasicBlock *TakenR = Resolve(Taken);
      const llvm::BasicBlock *OtherR = Resolve(Other);
      const llvm::BasicBlock *Meet = Common(TakenR, OtherR);
      if (TakenR && Owned.count(TakenR) && TakenR != Tail && TakenR != Stop)
        writeExclusiveArm(TakenR, Tail, Owned, Meet ? Meet : Stop, Seen,
                          Indent);
      else
        Leave(TakenR, Taken, Indent);
      if (Meet && Meet != TakenR)
        writeExclusiveArm(Meet, Tail, Owned, Stop, Seen, Indent);
      return;
    }
  }
  if (Cond.empty()) {
    Leave(TrueT, RawT, Indent);
    Leave(FalseT, RawF, Indent);
    if (Merge)
      writeExclusiveArm(Merge, Tail, Owned, Stop, Seen, Indent);
    return;
  }
  const bool TrueIn = Inside(TrueT) && TrueT != Merge;
  const bool FalseIn = Inside(FalseT) && FalseT != Merge;
  if (Merge && !TrueIn && FalseIn) {
    emitIndent(Indent);
    OS << "if (" << Inverted(Cond) << ") {\n";
    Leave(FalseT, RawF, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    writeExclusiveArm(Merge, Tail, Owned, Stop, Seen, Indent);
    return;
  }
  if (Merge && TrueIn && !FalseIn) {
    emitIndent(Indent);
    OS << "if (" << Cond << ") {\n";
    Leave(TrueT, RawT, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    writeExclusiveArm(Merge, Tail, Owned, Stop, Seen, Indent);
    return;
  }
  if (TrueIn && FalseIn) {
    emitIndent(Indent);
    OS << "if (" << Cond << ") {\n";
    Leave(TrueT, RawT, Indent + 1);
    emitIndent(Indent);
    OS << "} else {\n";
    Leave(FalseT, RawF, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    if (Merge)
      writeExclusiveArm(Merge, Tail, Owned, Stop, Seen, Indent);
    return;
  }
  if (TrueIn && !FalseIn) {
    emitIndent(Indent);
    OS << "if (" << Cond << ") {\n";
    Leave(TrueT, RawT, Indent + 1);
    if (FalseT && FalseT != Tail && FalseT != Stop && FalseT != Merge) {
      emitIndent(Indent);
      OS << "} else {\n";
      Leave(FalseT, RawF, Indent + 1);
    }
    emitIndent(Indent);
    OS << "}\n";
    return;
  }
  if (FalseIn && !TrueIn) {
    emitIndent(Indent);
    OS << "if (" << Inverted(Cond) << ") {\n";
    Leave(FalseT, RawF, Indent + 1);
    if (TrueT && TrueT != Tail && TrueT != Stop && TrueT != Merge) {
      emitIndent(Indent);
      OS << "} else {\n";
      Leave(TrueT, RawT, Indent + 1);
    }
    emitIndent(Indent);
    OS << "}\n";
    return;
  }
  if ((!TrueT || TrueT == Tail || TrueT == Stop) &&
      (!FalseT || FalseT == Tail || FalseT == Stop))
    return;
  if (!TrueT || TrueT == Tail || TrueT == Stop) {
    emitIndent(Indent);
    OS << "if (" << Inverted(Cond) << ") {\n";
    Leave(FalseT, RawF, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    return;
  }
  if (!FalseT || FalseT == Tail || FalseT == Stop) {
    emitIndent(Indent);
    OS << "if (" << Cond << ") {\n";
    Leave(TrueT, RawT, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    return;
  }
  emitIndent(Indent);
  OS << "if (" << Cond << ") {\n";
  Leave(TrueT, RawT, Indent + 1);
  emitIndent(Indent);
  OS << "} else {\n";
  Leave(FalseT, RawF, Indent + 1);
  emitIndent(Indent);
  OS << "}\n";
}

void LLVMCWriter::writeInvertedFalseSkip(const llvm::BasicBlock *From,
                                         const llvm::BasicBlock *Else,
                                         int Indent) {
  const llvm::BasicBlock *Body = straightLineFalseSkip(From, Else);
  if (!Body)
    return;
  const auto *FromBr = llvm::cast<llvm::CondBrInst>(From->getTerminator());
  const llvm::BasicBlock *Then = FromBr->getSuccessor(0);
  auto Inverted = [](std::string Cond) {
    auto Wrapped = [](const std::string &S) {
      if (S.size() < 2 || S.front() != '(' || S.back() != ')')
        return false;
      int Depth = 0;
      for (size_t I = 0; I < S.size(); ++I) {
        if (S[I] == '(')
          ++Depth;
        else if (S[I] == ')') {
          --Depth;
          if (Depth == 0 && I + 1 != S.size())
            return false;
        }
      }
      return Depth == 0;
    };
    if (Cond.size() >= 2 && Cond[0] == '!' && Wrapped(Cond.substr(1)))
      return Cond.substr(2, Cond.size() - 3);
    return "!(" + Cond + ")";
  };
  std::string Shown = condStr(FromBr->getCondition());
  if (std::optional<std::string> Swapped =
          invertedRelationalText(FromBr->getCondition()))
    Shown = *Swapped;
  else
    Shown = Inverted(std::move(Shown));
  llvm::SmallVector<const llvm::BasicBlock *, 4> SelConds;
  llvm::SmallVector<const llvm::BasicBlock *, 4> SelArms;
  const llvm::BasicBlock *SelDef = nullptr;
  const llvm::BasicBlock *SelJoin = nullptr;
  if (assignSelectElseIf(From, Body, SelConds, SelArms, SelDef, SelJoin)) {
    auto WriteArm = [&](const llvm::BasicBlock *Arm, int ArmIndent) {
      const auto SavedLast = AllocaLastValues;
      const auto SavedImm = AllocaImmediates;
      AllocaLastValues.clear();
      AllocaImmediates.clear();
      for (llvm::Instruction &ArmInst : *const_cast<llvm::BasicBlock *>(Arm)) {
        if (ArmInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&ArmInst))
          continue;
        writeInstruction(ArmInst, ArmIndent);
      }
      AllocaLastValues = SavedLast;
      AllocaImmediates = SavedImm;
    };
    for (size_t I = 1; I < SelConds.size(); ++I)
      InlinedFallthroughBlocks.insert(SelConds[I]);
    for (const llvm::BasicBlock *Arm : SelArms)
      InlinedFallthroughBlocks.insert(Arm);
    InlinedFallthroughBlocks.insert(SelDef);
    emitIndent(Indent);
    OS << "if (" << Shown << ") {\n";
    WriteArm(SelArms[0], Indent + 1);
    for (size_t I = 1; I < SelConds.size(); ++I) {
      emitIndent(Indent);
      OS << "} else if (" << nestedConditionText(SelConds[I]) << ") {\n";
      WriteArm(SelArms[I], Indent + 1);
    }
    emitIndent(Indent);
    OS << "} else {\n";
    writeBlockLabel(*SelDef, Indent + 1);
    WriteArm(SelDef, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    if (joinPrintsNext(From, SelJoin))
      ReferencedBlocks.erase(SelJoin);
    else
      writeGoto(From, SelJoin, Indent);
    return;
  }
  emitIndent(Indent);
  OS << "if (" << Shown << ") {\n";
  for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Body)) {
    if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    writeInstruction(Inst, Indent + 1);
  }
  if (const auto *Br =
          llvm::dyn_cast<llvm::UncondBrInst>(Body->getTerminator())) {
    const llvm::BasicBlock *Check = Br->getSuccessor(0);
    const auto *CheckBr =
        Check ? llvm::dyn_cast<llvm::CondBrInst>(Check->getTerminator())
              : nullptr;
    if (CheckBr && Check->getSinglePredecessor() == Body &&
        straightLineFalseSkip(Check, CheckBr->getSuccessor(1)) &&
        printBranchTarget(CheckBr->getSuccessor(0)) ==
            printBranchTarget(Then)) {
      for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Check))
        if (!llvm::isa<llvm::AllocaInst>(&Inst))
          writeInstruction(Inst, Indent + 1);
      InlinedFallthroughBlocks.insert(Check);
    } else {
      const bool FallsThrough =
          printBranchTarget(Br->getSuccessor(0)) == printBranchTarget(Then);
      writeGoto(Body, Br->getSuccessor(0), Indent + 1, !FallsThrough);
    }
  } else if (auto *Ret =
                 llvm::dyn_cast<llvm::ReturnInst>(Body->getTerminator())) {
    writeInstruction(*const_cast<llvm::ReturnInst *>(Ret), Indent + 1);
  } else if (auto *Inner =
                 llvm::dyn_cast<llvm::CondBrInst>(Body->getTerminator())) {
    const llvm::BasicBlock *Alt = nullptr;
    const llvm::BasicBlock *Def = nullptr;
    const llvm::BasicBlock *Join = nullptr;
    std::string InnerShown = condStr(Inner->getCondition());
    if (std::optional<std::string> Swapped =
            invertedRelationalText(Inner->getCondition()))
      InnerShown = *Swapped;
    else
      InnerShown = Inverted(std::move(InnerShown));
    if (!InnerShown.empty() && sharedAssignElse(From, Body, Alt, Def, Join)) {
      auto WriteArm = [&](const llvm::BasicBlock *Arm, int ArmIndent) {
        const auto SavedLast = AllocaLastValues;
        AllocaLastValues.clear();
        for (llvm::Instruction &ArmInst :
             *const_cast<llvm::BasicBlock *>(Arm)) {
          if (ArmInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&ArmInst))
            continue;
          writeInstruction(ArmInst, ArmIndent);
        }
        AllocaLastValues = SavedLast;
      };
      DuplicatedAssignBlocks.insert(Alt);
      DuplicatedAssignBlocks.insert(Def);
      bool SeenFrom = false;
      bool Falls = false;
      for (const llvm::BasicBlock &Next : *From->getParent()) {
        if (!SeenFrom) {
          if (&Next == From)
            SeenFrom = true;
          continue;
        }
        if (&Next == Body || &Next == Alt || &Next == Def ||
            FoldedJoinArms.count(&Next) ||
            InlinedFallthroughBlocks.count(&Next) ||
            ConditionChainBodies.count(&Next) ||
            DuplicatedAssignBlocks.count(&Next))
          continue;
        if (&Next != &From->getParent()->getEntryBlock() &&
            llvm::pred_empty(&Next))
          continue;
        if (isPrintPassthrough(&Next) ||
            llvm::isa<llvm::CatchSwitchInst>(Next.getTerminator()))
          continue;
        Falls = &Next == Join || printBranchTarget(&Next) == Join;
        break;
      }
      emitIndent(Indent + 1);
      OS << "if (" << InnerShown << ") {\n";
      WriteArm(Alt, Indent + 2);
      emitIndent(Indent + 1);
      OS << "} else {\n";
      WriteArm(Def, Indent + 2);
      emitIndent(Indent + 1);
      OS << "}\n";
      if (!Falls)
        writeGoto(Body, Join, Indent + 1);
      emitIndent(Indent);
      OS << "} else {\n";
      WriteArm(Def, Indent + 1);
      if (!Falls)
        writeGoto(From, Join, Indent + 1);
      emitIndent(Indent);
      OS << "}\n";
      InlinedFallthroughBlocks.insert(Body);
      return;
    }
    writeInstruction(*const_cast<llvm::CondBrInst *>(Inner), Indent + 1);
  }
  emitIndent(Indent);
  OS << "}\n";
  InlinedFallthroughBlocks.insert(Body);
  // The true edge's call would otherwise fall into a later skip goto.
  if (duplicatedCallTail(Then))
    writeGoto(From, Then, Indent);
}

void LLVMCWriter::writeCondTrueEdge(const llvm::BasicBlock *From,
                                    const llvm::BasicBlock *Then, int Indent,
                                    bool AllowFallthrough) {
  auto FallsIntoNext = [&](const llvm::BasicBlock *Succ) {
    return AllowFallthrough && joinPrintsNext(From, Succ) &&
           !cursorForExitsAt(Succ);
  };
  const llvm::BasicBlock *Body = straightLineTrueArm(From, Then, true);
  if (!Body) {
    const llvm::BasicBlock *Region = nullptr;
    llvm::SmallVector<const llvm::BasicBlock *, 4> TrueChain;
    llvm::SmallVector<const llvm::BasicBlock *, 4> FalseChain;
    if (singleEntryCondRegion(From, Then, Region, TrueChain, FalseChain)) {
      auto WriteChain = [&](llvm::ArrayRef<const llvm::BasicBlock *> Chain) {
        for (const llvm::BasicBlock *Tail : Chain) {
          const auto SavedKnown = KnownImmediates;
          const auto SavedLast = AllocaLastValues;
          const auto SavedImm = AllocaImmediates;
          KnownImmediates.clear();
          AllocaLastValues.clear();
          AllocaImmediates.clear();
          for (llvm::Instruction &TailInst :
               *const_cast<llvm::BasicBlock *>(Tail)) {
            if (TailInst.isTerminator() ||
                llvm::isa<llvm::AllocaInst>(&TailInst))
              continue;
            writeInstruction(TailInst, Indent + 1);
          }
          KnownImmediates = SavedKnown;
          AllocaLastValues = SavedLast;
          AllocaImmediates = SavedImm;
        }
        if (const auto *TailBr = llvm::dyn_cast<llvm::UncondBrInst>(
                Chain.back()->getTerminator())) {
          const bool Falls = FallsIntoNext(TailBr->getSuccessor(0));
          writeGoto(Chain.back(), TailBr->getSuccessor(0), Indent + 1, !Falls);
        }
      };
      const auto SavedKnown = KnownImmediates;
      const auto SavedImm = AllocaImmediates;
      const auto SavedLast = AllocaLastValues;
      KnownImmediates.clear();
      AllocaImmediates.clear();
      AllocaLastValues.clear();
      for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Region)) {
        if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
          continue;
        writeInstruction(Inst, Indent);
      }
      const auto *RegionBr =
          llvm::cast<llvm::CondBrInst>(Region->getTerminator());
      DuplicatedAssignBlocks.insert(Region);
      for (const llvm::BasicBlock *Tail : TrueChain)
        DuplicatedAssignBlocks.insert(Tail);
      for (const llvm::BasicBlock *Tail : FalseChain)
        DuplicatedAssignBlocks.insert(Tail);
      emitIndent(Indent);
      OS << "if (" << condStr(RegionBr->getCondition()) << ") {\n";
      WriteChain(TrueChain);
      emitIndent(Indent);
      OS << "} else {\n";
      WriteChain(FalseChain);
      emitIndent(Indent);
      OS << "}\n";
      KnownImmediates = SavedKnown;
      AllocaImmediates = SavedImm;
      AllocaLastValues = SavedLast;
      return;
    }
    writeGoto(From, Then, Indent);
    return;
  }
  for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Body)) {
    if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    writeInstruction(Inst, Indent);
  }
  if (const auto *Br =
          llvm::dyn_cast<llvm::UncondBrInst>(Body->getTerminator())) {
    llvm::SmallVector<const llvm::BasicBlock *, 4> Chain;
    if (singleEntryUncondTail(From, Body, Br->getSuccessor(0), Chain)) {
      for (const llvm::BasicBlock *Tail : Chain)
        InlinedFallthroughBlocks.insert(Tail);
      for (const llvm::BasicBlock *Tail : Chain) {
        const auto SavedLast = AllocaLastValues;
        AllocaLastValues.clear();
        for (llvm::Instruction &TailInst :
             *const_cast<llvm::BasicBlock *>(Tail)) {
          if (TailInst.isTerminator() || llvm::isa<llvm::AllocaInst>(&TailInst))
            continue;
          writeInstruction(TailInst, Indent);
        }
        AllocaLastValues = SavedLast;
      }
      if (const auto *TailBr = llvm::dyn_cast<llvm::UncondBrInst>(
              Chain.back()->getTerminator())) {
        const bool FallsThrough = FallsIntoNext(TailBr->getSuccessor(0));
        writeGoto(Chain.back(), TailBr->getSuccessor(0), Indent, !FallsThrough);
      }
    } else {
      const bool FallsThrough = FallsIntoNext(Br->getSuccessor(0));
      writeGoto(Body, Br->getSuccessor(0), Indent, !FallsThrough);
    }
  } else if (auto *Ret =
                 llvm::dyn_cast<llvm::ReturnInst>(Body->getTerminator())) {
    writeInstruction(*const_cast<llvm::ReturnInst *>(Ret), Indent);
  } else if (llvm::isa<llvm::UnreachableInst>(Body->getTerminator())) {
    writeInstruction(*const_cast<llvm::Instruction *>(Body->getTerminator()),
                     Indent);
    ReferencedBlocks.erase(Body);
  }
  InlinedFallthroughBlocks.insert(Body);
}

bool LLVMCWriter::phiPrintedAsJoinCallArg(const llvm::PHINode *Phi) {
  if (!Phi)
    return false;
  const llvm::BasicBlock *BB = Phi->getParent();
  if (!BB)
    return false;
  for (const llvm::Instruction &Inst : *BB) {
    const auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst);
    if (!CB)
      continue;
    for (unsigned I = 0, N = CB->arg_size(); I < N; ++I)
      if (joinPhiForCallArg(CB->getArgOperand(I), BB) == Phi)
        return true;
  }
  return false;
}

// A planner predicting edge work and the parallel-copy writer must agree:
// even a PHI with SSA users may feed only a suppressed frame store.
bool LLVMCWriter::phiNeedsEdgeValue(const llvm::PHINode *Phi) {
  return !Analysis.Inlinable.count(Phi) &&
         !Analysis.DeadFrameStores.count(Phi) &&
         (!Phi->use_empty() || phiPrintedAsJoinCallArg(Phi));
}

bool LLVMCWriter::phiIncomingIsPrinted(const llvm::PHINode *Phi,
                                       llvm::Value *Incoming,
                                       bool ForceMaterialized) {
  if (!Phi || !Incoming || !phiNeedsEdgeValue(Phi))
    return false;
  if (DeferredUnknownFlags.count(Phi))
    return true;
  if ((OmittedUnknowns.count(Phi) || OmittedInlined.count(Phi) ||
       usersAreDeadCopies(Phi)) &&
      !phiPrintedAsJoinCallArg(Phi))
    return false;
  if (!ForceMaterialized && Phi->getParent()->getSinglePredecessor() &&
      foldImmediate(Incoming) && usersOnlySeeImmediate(Phi) &&
      !phiPrintedAsJoinCallArg(Phi))
    return false;
  if ((isUnknownPlaceholder(Incoming) || isCallClobberValue(Incoming)) &&
      usersOnlySeeImmediate(Phi))
    return false;
  return true;
}

bool LLVMCWriter::phiEdgeNeedsMaterialization(
    const llvm::BasicBlock *From, const llvm::BasicBlock *To) const {
  if (!From || !To)
    return false;
  if (EHMovedContinuationBlocks.count(To))
    return true;
  const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(From->getTerminator());
  if (Invoke && Invoke->getNormalDest() == To)
    return true;
  // A reserved invoke goto may skip nonprinting blocks whose outgoing PHI
  // copies still belong to the invoke's normal path.  writeInvoke clears
  // path-local immediates after each edge, so every such copy needs a C
  // assignment, including constant incoming values.
  for (const auto &[InvokeBB, PrintedTarget] : EHInvokeNormalGotos) {
    const auto *Reserved =
        llvm::dyn_cast<llvm::InvokeInst>(InvokeBB->getTerminator());
    if (!Reserved)
      continue;
    const llvm::BasicBlock *EdgeFrom = InvokeBB;
    const llvm::BasicBlock *EdgeTo = Reserved->getNormalDest();
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    bool Matches = false;
    while (EdgeTo && Seen.insert(EdgeTo).second) {
      Matches |= EdgeFrom == From && EdgeTo == To;
      if (EdgeTo == PrintedTarget) {
        if (Matches)
          return true;
        break;
      }
      const auto *Bridge =
          llvm::dyn_cast<llvm::UncondBrInst>(EdgeTo->getTerminator());
      if (!Bridge)
        break;
      EdgeFrom = EdgeTo;
      EdgeTo = Bridge->getSuccessor(0);
    }
  }
  return false;
}

bool LLVMCWriter::edgePrintsPhiCopy(const llvm::BasicBlock *From,
                                    const llvm::BasicBlock *To) {
  std::set<const llvm::BasicBlock *> Seen;
  const llvm::BasicBlock *CurFrom = From;
  const llvm::BasicBlock *CurTo = To;
  auto Copies = [&](const llvm::BasicBlock *Pred,
                    const llvm::BasicBlock *Dest) {
    if (!Pred || !Dest)
      return false;
    for (const llvm::Instruction &Inst : *Dest) {
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
      if (!Phi)
        break;
      if (Phi->getBasicBlockIndex(Pred) < 0)
        continue;
      if (phiIncomingIsPrinted(Phi, Phi->getIncomingValueForBlock(Pred),
                               phiEdgeNeedsMaterialization(Pred, Dest)))
        return true;
    }
    return false;
  };
  while (CurTo && Seen.insert(CurTo).second && isPrintPassthrough(CurTo)) {
    if (Copies(CurFrom, CurTo))
      return true;
    CurFrom = CurTo;
    CurTo = CurTo->getTerminator()->getSuccessor(0);
  }
  return Copies(CurFrom, CurTo);
}

void LLVMCWriter::writePhiCopies(const llvm::BasicBlock *From,
                                 const llvm::BasicBlock *To, int Indent,
                                 bool ForceMaterialized,
                                 const llvm::PHINode *Deferred,
                                 const llvm::PHINode *Declare) {
  if (!From || !To)
    return;
  noteLabelPlace(From);
  struct PhiCopy {
    const llvm::PHINode *Phi;
    const llvm::Value *Incoming;
    llvm::Type *Type;
    std::string RHS;
    std::string Destination;
    std::string Temp;
  };
  std::vector<PhiCopy> Copies;
  std::vector<PhiCopy> QueryCopies;
  std::map<const llvm::Value *, std::string> EdgeImmediates;
  const bool SinglePredecessor = To->getSinglePredecessor() != nullptr;
  const bool MaterializeEdge =
      ForceMaterialized || phiEdgeNeedsMaterialization(From, To);
  for (const llvm::Instruction &Inst : *To) {
    const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
    if (!Phi)
      break;
    if (Phi == Deferred || !phiNeedsEdgeValue(Phi))
      continue;
    const int IncomingIndex = Phi->getBasicBlockIndex(From);
    if (IncomingIndex < 0)
      continue;
    llvm::Value *Incoming = Phi->getIncomingValue(IncomingIndex);
    if (SinglePredecessor)
      if (auto Imm = foldImmediate(Incoming))
        EdgeImmediates.emplace(Phi, *Imm);
    if (phiIncomingIsPrinted(Phi, Incoming, MaterializeEdge)) {
      const std::string Destination = getName(Phi);
      if (Analysis.IntrinsicStructVals.count(Phi)) {
        // Only checked direct queries can feed these arrays. Publish
        // them after scalar RHSs, which can read the old array on a loop.
        QueryCopies.push_back({Phi,
                               Incoming,
                               Phi->getType(),
                               getName(Incoming),
                               Destination,
                               {}});
        continue;
      }
      if (auto Flag = DeferredUnknownFlags.find(Phi);
          Flag != DeferredUnknownFlags.end()) {
        const auto [RHS, Available] = deferredIncomingText(*Phi, Incoming);
        Copies.push_back({Phi, Incoming, Phi->getType(), RHS, Destination, {}});
        Copies.push_back({nullptr,
                          nullptr,
                          llvm::Type::getInt8Ty(Phi->getContext()),
                          Available,
                          Flag->second,
                          {}});
        continue;
      }
      const std::string RHS = mergeOperandStr(*Phi, Incoming);
      if (!ForceMaterialized || RHS != Destination)
        Copies.push_back({Phi, Incoming, Phi->getType(), RHS, Destination, {}});
    }
  }
  // Evaluate the whole edge against its predecessor state before publishing
  // any new PHI facts. Loop PHIs may exchange values, including cached ones.
  for (const llvm::PHINode &Phi : To->phis())
    KnownImmediates.erase(&Phi);
  for (const auto &[Phi, Immediate] : EdgeImmediates)
    KnownImmediates[Phi] = Immediate;
  if (!QueryCopies.empty())
    Copies.insert(Copies.end(), std::make_move_iterator(QueryCopies.begin()),
                  std::make_move_iterator(QueryCopies.end()));
  if (Copies.empty())
    return;

  // Inspect rendered operands: inlining and path-local substitutions can make
  // their variable reads differ from the immediate LLVM operands. Retain RHS
  // evaluation order and delay a destination only if a later RHS reads its old
  // value. Tokenize once per RHS, rather than searching every destination in
  // every expression. Mentions in literals may conservatively keep a temp.
  std::map<std::string, size_t, std::less<>> LastRead;
  for (const auto &Copy : Copies)
    LastRead.emplace(Copy.Destination, 0);
  for (size_t I = 0; I < Copies.size(); ++I) {
    llvm::StringRef RHS = Copies[I].RHS;
    for (size_t Begin = 0; Begin < RHS.size();) {
      if (!std::isalpha(static_cast<unsigned char>(RHS[Begin])) &&
          RHS[Begin] != '_') {
        ++Begin;
        continue;
      }
      size_t End = Begin + 1;
      while (End < RHS.size() &&
             (std::isalnum(static_cast<unsigned char>(RHS[End])) ||
              RHS[End] == '_'))
        ++End;
      auto Found =
          LastRead.find(std::string_view(RHS.data() + Begin, End - Begin));
      if (Found != LastRead.end())
        Found->second = I + 1;
      Begin = End;
    }
  }
  bool HasTemps = false;
  for (size_t I = 0; I < Copies.size(); ++I) {
    auto &Copy = Copies[I];
    if (!isCIdentifier(Copy.Destination) ||
        LastRead.at(Copy.Destination) > I + 1) {
      Copy.Temp = freshVar("phi_edge");
      HasTemps = true;
    }
  }
  if (HasTemps) {
    emitIndent(Indent);
    OS << "{\n";
  }
  const int CopyIndent = Indent + (HasTemps ? 1 : 0);
  const auto WriteCopy = [&](const PhiCopy &Copy) {
    emitIndent(CopyIndent);
    if (Copy.Phi && Analysis.IntrinsicStructVals.count(Copy.Phi)) {
      OS << "__builtin_memcpy(" << Copy.Destination << ", " << Copy.RHS
         << ", sizeof(" << Copy.Destination << "));\n";
      return;
    }
    if (Copy.Phi && Copy.Phi == Declare && !HasTemps && Indent == 1) {
      ScopedScalarNames.insert(Copy.Destination);
      OS << typeToCLLVM(Copy.Phi->getType()) << " " << Copy.Destination << " = "
         << Copy.RHS << ";\n";
      return;
    }
    if (Copy.Temp.empty() && Copy.Phi && !DeferredUnknownFlags.count(Copy.Phi))
      if (auto Update = scalarConditionalUpdate(Copy.Phi, Copy.Incoming)) {
        if (!Update->Initial.empty()) {
          OS << Update->Initial << ";\n";
          emitIndent(CopyIndent);
        }
        OS << "if (" << Update->Condition << ") " << Update->Update << ";\n";
        return;
      }
    if (Copy.Temp.empty() && Copy.Phi && !DeferredUnknownFlags.count(Copy.Phi))
      if (auto Update = scalarUpdateText(Copy.Phi, Copy.Incoming)) {
        OS << *Update << ";\n";
        return;
      }
    if (!Copy.Temp.empty())
      OS << typeToCLLVM(Copy.Type) << " " << Copy.Temp;
    else
      OS << Copy.Destination;
    OS << " = " << Copy.RHS << ";\n";
  };
  for (const auto &Copy : Copies) {
    // A PHI has no statement but its copies: they are where its own machine
    // operations are emitted, as those of a load an optimizer replaced by it.
    const auto Event = SourceRecorder && Copy.Phi
                           ? SourceRecorder->instruction(*Copy.Phi)
                           : std::nullopt;
    if (Event)
      OS << SourceRecorder->begin(*Event);
    WriteCopy(Copy);
    if (Event)
      OS << SourceRecorder->end(*Event);
  }
  for (const auto &Copy : Copies) {
    if (Copy.Temp.empty())
      continue;
    emitIndent(CopyIndent);
    OS << Copy.Destination << " = " << Copy.Temp << ";\n";
  }
  if (HasTemps) {
    emitIndent(Indent);
    OS << "}\n";
  }
}

std::string
LLVMCWriter::resolveImportCalleeName(const llvm::Value *Callee) const {
  std::string Name = importCalleeCName(Callee);
  if (const auto Renamed = UserImportIdentifiers.find(Name);
      Renamed != UserImportIdentifiers.end())
    return Renamed->second;
  return Name;
}

const llvm::LoadInst *
LLVMCWriter::n32ExtendedCalleeLoad(const llvm::Value *Callee) const {
  if (!isMIPSN32(Opts.TheArch) && !isMIPSEABI(Opts.TheArch))
    return nullptr;
  const auto *ToPointer =
      llvm::dyn_cast<llvm::IntToPtrInst>(Callee->stripPointerCasts());
  if (!ToPointer || llvmAccessSize(ToPointer->getType()) != 4)
    return nullptr;
  // At O0 the LW is still signed into a 64-bit GPR before the call consumes
  // the low 32 bits as a pointer. Keep the identity of that exact load.
  const auto *Extend = llvm::dyn_cast<llvm::SExtInst>(ToPointer->getOperand(0));
  if (!Extend || !Extend->getSrcTy()->isIntegerTy(32) ||
      !Extend->getDestTy()->isIntegerTy(64))
    return nullptr;
  const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Extend->getOperand(0));
  return Load && !Load->isAtomic() && !readCrossesItsStore(*Load) ? Load
                                                                  : nullptr;
}

std::string LLVMCWriter::importCalleeCName(const llvm::Value *Callee) const {
  if (!Callee)
    return {};
  const auto Spelled = [this](llvm::StringRef Symbol) {
    std::string Identifier =
        canonicalizeCProjectionIdentifier(Symbol, "nd_import");
    noteFunctionSymbol(Identifier, Symbol);
    return Identifier;
  };
  const llvm::Value *Op = Callee->stripPointerCasts();
  if (const auto *Load = n32ExtendedCalleeLoad(Callee))
    Op = Load;
  // A call to a symbol the module declares as data, such as an import its
  // GOT mirror names, calls that import.
  if (const auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(Op);
      GV && GV->isDeclaration() && !GV->getName().empty()) {
    if (const auto It = CallableImportIdentifiers.find(GV);
        It != CallableImportIdentifiers.end())
      return It->second;
    return Spelled(cNameOfGlobal(GV->getName(), true));
  }
  for (unsigned Depth = 0;
       Op && Depth < ::neverd::limits::backend::
                         kLLVMCStmtWriterLLVMCWriterImportCalleeCNameDepthLimit;
       ++Depth) {
    if (const auto *Fn = llvm::dyn_cast<llvm::Function>(Op))
      return functionIdentifier(*Fn);
    if (const auto *CI = llvm::dyn_cast<llvm::CastInst>(Op)) {
      if (CI->getOpcode() == llvm::Instruction::IntToPtr ||
          CI->getOpcode() == llvm::Instruction::PtrToInt ||
          CI->getOpcode() == llvm::Instruction::BitCast) {
        Op = CI->getOperand(0)->stripPointerCasts();
        continue;
      }
    }
    if (const auto *CE = llvm::dyn_cast<llvm::ConstantExpr>(Op)) {
      if (CE->isCast()) {
        Op = CE->getOperand(0)->stripPointerCasts();
        continue;
      }
    }
    // Keep a nonzero GEP for imageDataVA below. Its offset selects the import
    // slot; peeling it would rename every entry in one IAT object as the
    // first import. An unresolvable offset must keep its indirect target.
    break;
  }
  const llvm::Value *Ptr = Op;
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Op))
    Ptr = LI->getPointerOperand()->stripPointerCasts();

  auto nameFromSlot = [&](va_t Slot) -> std::string {
    // A data object's debug name names its storage, not the function pointer
    // currently loaded from it. Only a loader-bound import can replace that
    // load with a fixed callee identity.
    if (llvm::isa<llvm::LoadInst>(Op)) {
      if (!Img)
        return {};
      const Import *Imported = Img->findImportAt(Slot);
      const auto Bound = Img->ImportStorageSlots.find(Slot);
      const bool BoundImport =
          Bound != Img->ImportStorageSlots.end() &&
          !Img->ConflictingImportStorageSlots.count(Slot) &&
          Bound->second.Addend == 0;
      if ((!Imported || Imported->IATAddr != Slot) && !BoundImport)
        return {};
    }
    if (Dbg) {
      if (auto Data = Dbg->resolveDataObject(Slot); Data && !Data->Name.empty())
        return Spelled(Data->Name);
      if (auto FS = Dbg->resolveFunction(Slot); FS && !FS->Name.empty())
        return Spelled(FS->Name);
    }
    if (!Img)
      return {};
    if (const Import *Imp = Img->findImportAt(Slot); Imp && !Imp->Name.empty())
      return Spelled(Imp->Name);
    // A slot the loader binds to one import, such as an ELF GOT entry, names
    // it while the call still loads the slot.  An identifier spelled from
    // the symbol could merge two symbols, such as C++ overloads, so such an
    // import stays unnamed here.
    if (const auto Bound = Img->ImportStorageSlots.find(Slot);
        Bound != Img->ImportStorageSlots.end() &&
        !Img->ConflictingImportStorageSlots.count(Slot) &&
        Bound->second.Addend == 0 && !Bound->second.Name.empty()) {
      const llvm::StringRef Name =
          cNameOfSymbol(Bound->second.Name, Opts.Format, Opts.TheArch);
      if (!identifierSpelledFromSymbol(Name))
        return Spelled(Name);
    }
    return {};
  };

  if (auto Slot = imageDataVA(Ptr)) {
    if (std::string Name = nameFromSlot(*Slot); !Name.empty())
      return Name;
  }

  const auto *GV = llvm::dyn_cast<llvm::GlobalValue>(Ptr);
  if (!GV)
    return {};
  const llvm::StringRef Raw = GV->getName();
  if (Raw.starts_with("__imp_") || Raw.starts_with("_imp_") ||
      Raw.starts_with("??") || Raw.starts_with("ord_"))
    return Spelled(Raw);
  if (auto Slot = parseNdCodePtrSymbol(Raw)) {
    if (std::string Name = nameFromSlot(*Slot); !Name.empty())
      return Name;
  }
  if (auto Slot = parseNdDataSymbol(Raw)) {
    if (std::string Name = nameFromSlot(*Slot); !Name.empty())
      return Name;
  }
  return {};
}

bool LLVMCWriter::isNamedImportCalleeUse(const llvm::Use &U) const {
  const auto *Call = llvm::dyn_cast<llvm::CallBase>(U.getUser());
  return Call && Call->isCallee(&U) &&
         !resolveImportCalleeName(Call->getCalledOperand()).empty();
}

// A pointer used by two named calls need not be inlinable. Materializing
// its cast would read a temporary whose defining load neither call prints.
bool LLVMCWriter::isImportCalleeOnlyCast(const llvm::Instruction &Inst) const {
  const auto *Cast = llvm::dyn_cast<llvm::CastInst>(&Inst);
  if (!Cast || Cast->use_empty())
    return false;
  const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Cast->getOperand(0));
  return Load && !Load->isAtomic() && !Load->getPointerAddressSpace() &&
         llvm::all_of(Cast->uses(), [&](const llvm::Use &U) {
           return isNamedImportCalleeUse(U);
         });
}

bool LLVMCWriter::isImportCalleeOnlyLoad(const llvm::LoadInst *LI) const {
  // An atomic load orders other accesses, which C keeps only by printing it.
  if (!LI || LI->use_empty() || LI->isAtomic() || LI->getPointerAddressSpace())
    return false;
  for (const llvm::Use &U : LI->uses()) {
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(U.getUser())) {
      if (!isImportCalleeOnlyCast(*Cast))
        return false;
    } else if (!isNamedImportCalleeUse(U))
      return false;
  }
  return true;
}

bool LLVMCWriter::callDoesNotReturn(const llvm::CallBase &Call) const {
  if (Call.doesNotReturn())
    return true;
  const auto *Fn = Call.getCalledFunction();
  if (!Fn)
    return false;
  llvm::StringRef Name = Fn->getName();
  if (isX86FastFailName(Name))
    return true;
  return libc::isNoReturnWhereverDefined(Name);
}

void LLVMCWriter::writeCall(llvm::CallInst &Call, const std::string &Name,
                            int Indent) {
  writeCallLike(Call, Name, Indent);
}

void LLVMCWriter::writeInvokedCall(llvm::InvokeInst &Invoke, int Indent) {
  const auto Event =
      SourceRecorder ? SourceRecorder->instruction(Invoke) : std::nullopt;
  if (Event)
    OS << SourceRecorder->begin(*Event);
  writeCallLike(Invoke, Invoke.getType()->isVoidTy() ? "" : getName(&Invoke),
                Indent);
  if (Event)
    OS << SourceRecorder->end(*Event);
}

void LLVMCWriter::writeInvoke(llvm::InvokeInst &Invoke, const std::string &Name,
                              int Indent) {
  writeCallLike(Invoke, Name, Indent);
  // An invoke's normal successor can consume a PHI even when the invoke is
  // only an EH boundary intrinsic.  Its unwind edge must not assign the
  // normal incoming value, so emit the copy only after the call returns.
  if (!AfterCxxThrow) {
    auto WriteNormalCopy = [&](const llvm::BasicBlock *From,
                               const llvm::BasicBlock *To) {
      writePhiCopies(From, To, Indent);
      // An invoke's normal edge is path-local.  A shared normal/handler
      // continuation cannot inherit its immediate on the later block walk.
      for (const llvm::Instruction &Inst : *To) {
        const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
        if (!Phi)
          break;
        KnownImmediates.erase(Phi);
      }
    };
    if (auto It = EHInvokeNormalGotos.find(Invoke.getParent());
        It != EHInvokeNormalGotos.end()) {
      const llvm::BasicBlock *From = Invoke.getParent();
      const llvm::BasicBlock *To = Invoke.getNormalDest();
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
      while (To && To != It->second && isPrintPassthrough(To) &&
             Seen.insert(To).second) {
        WriteNormalCopy(From, To);
        From = To;
        To = To->getTerminator()->getSuccessor(0);
      }
      if (To != It->second)
        throw std::runtime_error(
            "LLVMC EH invoke normal path changed before rendering");
      WriteNormalCopy(From, To);
      emitIndent(Indent);
      OS << "goto " << blockLabel(It->second) << ";\n";
    } else if (Invoke.getUnwindDest()->isLandingPad() &&
               !joinPrintsNext(Invoke.getParent(), Invoke.getNormalDest())) {
      // A landing pad prints as code no C path reaches and opens no C
      // scope, so the call goes on as a branch does: by a goto, with the
      // copies of each edge on the way.
      writeGoto(Invoke.getParent(), Invoke.getNormalDest(), Indent, true);
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
      for (const llvm::BasicBlock *To = Invoke.getNormalDest();
           To && Seen.insert(To).second;
           To = isPrintPassthrough(To) ? To->getTerminator()->getSuccessor(0)
                                       : nullptr)
        for (const llvm::Instruction &Inst : *To) {
          const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
          if (!Phi)
            break;
          KnownImmediates.erase(Phi);
        }
    } else {
      // The walk prints no normal destination that only jumps, so the
      // copies of the edges the call goes on through print here, before it
      // falls through.
      const llvm::BasicBlock *From = Invoke.getParent();
      const llvm::BasicBlock *To = Invoke.getNormalDest();
      WriteNormalCopy(From, To);
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
      while (isPrintPassthrough(To) &&
             !EHPrintedPassthroughHandlers.count(To) &&
             Seen.insert(To).second) {
        From = To;
        To = To->getTerminator()->getSuccessor(0);
        WriteNormalCopy(From, To);
      }
    }
  }
}

std::string LLVMCWriter::windowsEHFilterExpr(const llvm::CatchSwitchInst &CS) {
  if (CS.getNumHandlers() == 0)
    return "EXCEPTION_EXECUTE_HANDLER";
  const llvm::BasicBlock *PadBB = *CS.handler_begin();
  const llvm::Instruction *First = nullptr;
  if (PadBB)
    for (const llvm::Instruction &Inst : *PadBB)
      if (!llvm::isa<llvm::PHINode>(&Inst)) {
        First = &Inst;
        break;
      }
  const auto *Pad = llvm::dyn_cast_or_null<llvm::CatchPadInst>(First);
  if (!Pad || Pad->arg_size() == 0)
    return "EXCEPTION_EXECUTE_HANDLER";
  llvm::Value *Filter = Pad->getArgOperand(0)->stripPointerCasts();
  if (llvm::isa<llvm::ConstantPointerNull>(Filter))
    return "EXCEPTION_EXECUTE_HANDLER";
  if (const auto *Fn = llvm::dyn_cast<llvm::Function>(Filter)) {
    if (Fn->hasFnAttribute(LLVMSourceSEHFilter)) {
      if (!Fn->hasFnAttribute(LLVMSourceBody) || Fn->isDeclaration() ||
          Fn->isVarArg() || !Fn->getReturnType()->isIntegerTy(32) ||
          Fn->arg_empty() || Fn->arg_size() != Pad->arg_size() ||
          !Fn->getArg(0)->getType()->isPointerTy() ||
          Fn->getArg(0)->getType()->getPointerAddressSpace())
        throw std::runtime_error("invalid captured source SEH filter");
      std::string Args = "(void *)GetExceptionInformation()";
      for (unsigned I = 1; I < Pad->arg_size(); ++I) {
        auto *Capture = Pad->getArgOperand(I);
        if (Capture->getType() != Fn->getArg(I)->getType())
          throw std::runtime_error("invalid source SEH filter capture type");
        Args += ", " + valueStr(Capture);
      }
      return "(int32_t)" + functionIdentifier(*Fn) + "(" + Args + ")";
    }
    // A filter that reads its frame runs behind an adapter native IR wrote:
    // C calls the filter itself with the parent's emulated frame there.
    std::optional<std::string> EmulatedFrame;
    if (isSEHFilterAdapter(*Fn)) {
      const auto Adapted = matchSEHFilterAdapter(*Fn, *CS.getFunction());
      if (!Adapted)
        throw std::runtime_error("invalid Windows SEH filter adapter");
      Fn = Adapted->Filter;
      // The frame as one object: its first bytes may be a member's.
      const uint64_t Begin =
          Adapted->Frame == SyntheticFrame && FrameRecordBounds
              ? FrameRecordBounds->first
              : 0;
      EmulatedFrame =
          "(void *)((char *)&" + getName(Adapted->Frame) + " + " +
          std::to_string(Adapted->Offset - static_cast<int64_t>(Begin)) + ")";
    }
    // A filter takes the arguments it reads: none, the exception pointers,
    // or those and the establisher frame, each a pointer or, as lifted, a
    // pointer-wide integer.
    if (Fn->arg_size() > 2)
      throw std::runtime_error("unsupported Windows SEH filter source ABI");
    std::string Args;
    for (const llvm::Argument &Arg : Fn->args()) {
      std::string Value = "GetExceptionInformation()";
      if (Arg.getArgNo() == 1 && EmulatedFrame) {
        Value = *EmulatedFrame;
      } else if (Arg.getArgNo() == 1) {
        if (SEHParentFrameName.empty())
          SEHParentFrameName = freshVar("seh_parent_frame");
        Value = SEHParentFrameName;
      }
      llvm::Type *Type = Arg.getType();
      if (Type->isIntegerTy(
              Fn->getParent()->getDataLayout().getPointerSizeInBits()))
        Value = "(" + typeToCLLVM(Type) + ")" + Value;
      else if (!Type->isPointerTy())
        throw std::runtime_error("unsupported Windows SEH filter source ABI");
      Args += (Arg.getArgNo() ? ", " : "") + Value;
    }
    return functionIdentifier(*Fn) + "(" + Args + ")";
  }
  return "nd_seh_filter_0x0(GetExceptionInformation())";
}

std::string LLVMCWriter::windowsCxxCatchType(const llvm::CatchPadInst &Pad) {
  uint32_t Adjectives = 0;
  if (Pad.arg_size() >= 2)
    if (const auto *CI =
            llvm::dyn_cast<llvm::ConstantInt>(Pad.getArgOperand(1)))
      Adjectives = static_cast<uint32_t>(CI->getZExtValue());
  if ((Adjectives & kCxxCatchAll) != 0 || Pad.arg_size() == 0)
    return "...";
  std::string Type = "...";
  if (Pad.arg_size() != 0) {
    llvm::Value *Desc = Pad.getArgOperand(0)->stripPointerCasts();
    if (const auto *GV = llvm::dyn_cast<llvm::GlobalValue>(Desc)) {
      if (auto VA = parseNdDataSymbol(GV->getName())) {
        std::string Recovered = cxxTypeFromDescriptor(Img, *VA);
        if (!Recovered.empty() && isCIdentifier(Recovered))
          Type = Recovered;
        else
          Type = "/* type @ 0x" + llvm::utohexstr(*VA) + " */";
      }
    }
  }
  std::string Result;
  if (Adjectives & kCxxCatchConst)
    Result += "const ";
  if (Adjectives & kCxxCatchVolatile)
    Result += "volatile ";
  Result += Type;
  if (Adjectives & kCxxCatchReference)
    Result += " &";
  return Result;
}

void LLVMCWriter::writeCatchSwitch(llvm::CatchSwitchInst &CS, int Indent) {
  emitIndent(Indent);
  const llvm::BasicBlock *Target = nullptr;
  if (CS.getNumHandlers() != 0) {
    const llvm::BasicBlock *PadBB = *CS.handler_begin();
    if (PadBB)
      for (const llvm::Instruction &Inst : *PadBB)
        if (const auto *Ret = llvm::dyn_cast<llvm::CatchReturnInst>(&Inst)) {
          Target = Ret->getSuccessor();
          break;
        }
    if (!Target)
      Target = PadBB;
  }
  const llvm::Instruction *First = nullptr;
  if (CS.getNumHandlers())
    for (const llvm::Instruction &Inst : **CS.handler_begin())
      if (!llvm::isa<llvm::PHINode>(&Inst)) {
        First = &Inst;
        break;
      }
  const auto *Pad = llvm::dyn_cast_or_null<llvm::CatchPadInst>(First);
  const bool Cxx = Pad && Pad->arg_size() >= 2;
  if (Cxx)
    OS << "/* catch (" << (Pad ? windowsCxxCatchType(*Pad) : "...") << ") */ ";
  else
    OS << "/* __except (" << windowsEHFilterExpr(CS) << ") */ ";
  if (Target)
    OS << "goto " << blockLabel(Target) << ";\n";
  else
    OS << ";\n";
}

void LLVMCWriter::writeHandlerResumeValues(const llvm::BasicBlock &Dispatch,
                                           int Indent) {
  const llvm::BasicBlock *Pad =
      *llvm::cast<llvm::CatchSwitchInst>(Dispatch.getTerminator())
           ->handler_begin();
  llvm::SaveAndRestore<const llvm::Instruction *> AtPad(EmittingInstruction,
                                                        Pad->getTerminator());
  for (const llvm::Instruction &Inst : *Pad)
    if (!llvm::isa<llvm::CatchPadInst, llvm::CatchReturnInst>(Inst))
      writeInstruction(const_cast<llvm::Instruction &>(Inst), Indent);
  writePhiCopies(Pad, llvmcHandlerResumeTarget(&Dispatch), Indent);
}

void LLVMCWriter::writeCleanupRet(llvm::CleanupReturnInst &CR, int Indent) {
  llvm::BasicBlock *Dest = CR.getUnwindDest();
  // Continue unwinding into the enclosing handler (or the caller). A
  // return from the synthetic catch would swallow the exception.
  if (InCxxCleanup &&
      (!Dest || (Dest->isEHPad() && !llvmcHandlerResumeTarget(Dest)))) {
    emitIndent(Indent);
    OS << "throw;\n";
    return;
  }
  // A lexical `__finally` goes on unwinding where its last block ends; a way
  // out of an earlier block jumps there rather than run into the next one.
  if (InLexicalFinally && CR.getParent() != LexicalFinallyLast &&
      (!Dest || (llvm::isa<llvm::CatchSwitchInst>(Dest->getTerminator()) &&
                 !llvmcHandlerResumeTarget(Dest)))) {
    if (LexicalFinallyEnd.empty())
      LexicalFinallyEnd = freshVar("seh_finally_end");
    emitIndent(Indent);
    OS << "goto " << LexicalFinallyEnd << "; /* __finally */\n";
    return;
  }
  if (OmitCleanupRetTo.count(Dest))
    return;
  if (const llvm::BasicBlock *Resume = llvmcHandlerResumeTarget(Dest)) {
    writeHandlerResumeValues(*Dest, Indent);
    emitIndent(Indent);
    OS << "goto " << blockLabel(Resume) << "; " << LLVMCHandlerResumeNote
       << "\n";
    return;
  }
  emitIndent(Indent);
  if (!Dest)
    OS << "return; /* __finally */\n";
  else if (llvm::isa<llvm::CatchSwitchInst>(Dest->getTerminator()))
    OS << "/* __finally */\n";
  else
    OS << "goto " << blockLabel(Dest) << "; /* __finally */\n";
}

void LLVMCWriter::writeReturn(llvm::ReturnInst &Ret, int Indent,
                              std::string EdgeResult) {
  if (!WrappedFinallyNormalExit.empty()) {
    emitIndent(Indent);
    OS << WrappedFinallyNormalExit << " = 1;\n";
  }
  emitIndent(Indent);
  if (InferredVoid) {
    OS << "return;\n";
    return;
  }
  const bool PairCarrier = pairResultCarrier(*Ret.getFunction());
  if (ReturnsNoValue && Ret.getReturnValue()) {
    // Preserving a function type does not introduce a demand for the
    // undefined machine return register. Only its unused ABI carrier needs
    // a value; calls and other effects in the discarded chain stay live.
    OS << "return "
       << (PairCarrier ? std::string("0")
                       : valueStr(llvm::Constant::getNullValue(
                             Ret.getFunction()->getReturnType())))
       << ";\n";
    return;
  }
  if (auto *RV = Ret.getReturnValue()) {
    if (auto *Collapsed = tryCollapseHiLo(Analysis, RV)) {
      OS << "return " << integerPointerOperandStr(Collapsed) << ";\n";
    } else {
      auto *FnRetTy = Ret.getFunction()->getReturnType();
      // A final PHI can return its selected operand directly. It belongs
      // only to this edge, never to the expression cache for the join.
      std::string RetExpr = EdgeResult.empty() ? integerPointerOperandStr(RV)
                                               : std::move(EdgeResult);
      if (RV->getType() != FnRetTy && FnRetTy->isIntegerTy() &&
          RV->getType()->isIntegerTy() &&
          FnRetTy->getIntegerBitWidth() < RV->getType()->getIntegerBitWidth())
        RetExpr = "(" + typeToCLLVM(FnRetTy) + ")" + RetExpr;
      // A pointer the signature returns, which the code holds as an
      // integer: a pointer member or parameter returned whole is the
      // address it holds.
      if (!PointerReturnType.empty() && RV->getType()->isIntegerTy()) {
        std::optional<std::string> Address;
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(RV))
          if (auto Acc = typedLoadAccess(*LI);
              Acc && !readCrossesItsStore(*LI) && Acc->Type &&
              Acc->Type->Kind == NdTypeKind::Ptr)
            Address = SourceRecorder
                          ? SourceRecorder->expression(*LI, Acc->Text)
                          : Acc->Text;
        if (const auto *Param = llvm::dyn_cast<llvm::Argument>(RV);
            Param && PointerParams.count(Param))
          if (auto Name = ValNames.find(Param); Name != ValNames.end())
            Address = Name->second;
        RetExpr =
            Address ? "(" + PointerReturnType + ")" + *Address
                    : "(" + PointerReturnType + ")(uintptr_t)(" + RetExpr + ")";
        // The hidden result parameter is declared as the pointer returned.
        const llvm::Value *Held = RV;
        if (const auto *Address = llvm::dyn_cast<llvm::PtrToIntOperator>(RV))
          Held = Address->getPointerOperand();
        if (IndirectResultParam && Held == IndirectResultParam)
          if (auto Name = ValNames.find(IndirectResultParam);
              Name != ValNames.end())
            RetExpr = Name->second;
      }
      if (const auto Complex = readLLVMSourceComplexResult(
              FnRetTy, Ret.getFunction()->getAttributes()))
        RetExpr =
            c_detail::sourceComplexFromRecord(typeToCLLVM(FnRetTy), RetExpr);
      // The integer carries the record's bytes (pairResultCarrier).
      if (PairCarrier)
        RetExpr = "__builtin_bit_cast(uint64_t, " + RetExpr + ")";
      OS << "return " << RetExpr << ";\n";
    }
  } else {
    OS << "return;\n";
  }
}

} // namespace neverd
