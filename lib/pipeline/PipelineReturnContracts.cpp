//===- PipelineReturnContracts.cpp - Functions that return no value ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Settles once, for both C backends, which functions return no value their
/// callers could rely on.  The machine always leaves something in the return
/// register; C shows a function as void when what it leaves there is no
/// value it means.  The C writers cannot tell that apart on their own IR:
/// optimized LLVM IR folds the undefined incoming register a function hands
/// back to the same constant as a deliberate `return 0`.
///
/// A return hands back, on each path to it, one of
///  - nothing defined: an unspecified value, what a call that does not
///    return or an instruction run for its effect left, or the result of a
///    callee that itself returns no value;
///  - nothing defined, by a path that shows the function means no value:
///    the return register as the function entered it, when no parameter
///    arrives in it (no instruction on the way wrote it and no call was
///    made), or the result of a callee that returned and returns nothing
///    there: a routine declared void, one whose float comes back in a
///    register of its own, or a function such a path of its own shows.
///    Compiled code that means to return a value has no such path;
///  - the parameter that arrived in the return register of a function that
///    never writes it (AArch64 x0 of a writer through its pointer argument):
///    a value only when a caller reads it;
///  - a deliberate value: a constant or a comparison, as `return 0` or a
///    `setcc` byte merged into the register;
///  - some other value.
/// A function returns no value when every path hands back nothing defined.
/// A caller reading the result or a reachable branch choosing between
/// distinct return-only constants keeps a defined result. Without either,
/// a path that shows the function means no value outweighs incidental
/// constants (such as `xor %eax, %eax` to store a zero). The function also
/// returns none when a path hands back nothing defined and none a deliberate
/// value.
/// An instruction that computes the return register for a return alone
/// (computesResultForReturn) outweighs what a call left on another path, though
/// not a path that wrote the register nowhere.
///
/// A caller reads a result where something it does depends on a byte of it
/// (MedByteDemand): not the views of the return register the lift keeps in
/// step with it, nor the bytes a `setcc` merges a byte over where only that
/// byte goes on.  A caller that only hands the result back reads it where
/// it returns a value in the integer register itself, which is the other
/// half of the same question (ReturnContracts::settle).
///
/// What a declaration says decides first: a bound source signature, debug
/// information, the MSVC rule that a destructor returns nothing, a
/// termination handler the exception directory names, which returns
/// nothing, or a filter it names, which returns the LONG the runtime reads;
/// a routine known by name returns what its prototype declares.  Code
/// generation keeps the register.
///
//===----------------------------------------------------------------------===//

#include "ARM/ThumbSourceCalls.h"
#include "PipelineCallAbiDetail.h"
#include "PipelineLowIRDetail.h"
#include "PipelineReturnModelingDetail.h"

#include "neverd/Common.h"
#include "neverd/backend/c/MsvcCallee.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/AArch64/AArch64CPA.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/ARM/GameBoyAdvanceBIOS.h"
#include "neverd/ir/intrinsics/IntegerMemory.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCFixedPoint.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/X86/X64CallRegisterScrub.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/ir/med/IndirectCallSlot.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedGoResults.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedNoReturn.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/MedShiftedReturnPaths.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedStackGuard.h"
#include "neverd/ir/med/MedSyscallConvention.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/I386PicAddress.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/Raw/CortexM.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/SymbolSpelling.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <array>
#include <bit>
#include <bitset>
#include <cassert>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {

namespace {

using ValueKey = MedValueKey;
using return_contract::isScalarLiteral;
using return_contract::scalarShiftShape;

ValueKey keyOf(const MedVar &Value) { return medValueKey(Value); }

template <typename T> using ValueMap = MedValueMap<T>;

enum class ReturnedValue : uint8_t {
  /// Nothing the function defines.
  Undefined,
  /// The return register as the function entered it, where no parameter
  /// arrives in it: no instruction on the way wrote it and no call was made.
  /// Nothing defined, and more: compiled code that means to return a value
  /// has no such path, so the path shows the function means none.
  Unwritten,
  /// An x86 pop restores the incoming low bytes and reads a local above
  /// them. A caller may still consume the larger register.
  RestoredPrefix,
  /// What a call to a routine declared to return nothing left, handed back
  /// after the routine returned: it shows the same.
  Nothing,
  /// The parameter in a return register the function never writes.
  Incoming,
  /// X0 holds local storage, a list head, or scratch accompanying an X8
  /// result. Preserve it if a caller actually observes the register.
  Scratch,
  /// An ARM stack check can leave its operands in r0 alongside a result
  /// in another register. Retain any result a caller observes.
  ARMGuard,
  /// A system call's result, which the call writes to the return register
  /// whatever the function means: a value where a caller reads it.
  SystemCallResult,
  /// A value left by the exception runtime at a termination handler
  /// (MedBlockRole::HandlerResume) or by linking a 32-bit registration.
  /// A caller that reads the register still gives it a result.
  RuntimeResult,
  /// The GOT address reloaded from its spill: no value the function means,
  /// unless a caller reads what a call to it returns.  A read the stack model
  /// places on the spill slot by mistake looks the same: after a
  /// struct-returning call that pops its hidden pointer, `vmsg` reads the
  /// result's first field four bytes from the slot.
  ReloadedGOTAddress,
  /// A constant or a comparison: a value the function means.
  Deliberate,
  /// What a call to a function this pass settles returns: nothing defined
  /// where that function returns no value, else some other value.
  CalleeResult,
  /// What an undeclared call with no analyzed body leaves in the register.
  UnknownCall,
  /// Any other value.
  Other,
};

/// What one path to a return hands back.
struct ReturnPath {
  ReturnedValue Kind = ReturnedValue::Other;
  /// The function whose result a CalleeResult path hands back, by its
  /// position among the functions this pass settles.
  unsigned Callee = ~0u;
  ReturnPath(ReturnedValue Kind, unsigned Callee = ~0u)
      : Kind(Kind), Callee(Callee) {}
};

enum class ReturnUse : uint8_t { Value, IdlePoll, DeliberateTest, Count };

struct ReturnClassification {
  static constexpr unsigned MaxDepth =
      limits::pipeline::kPipelineReturnContractsClassifyMaxDepth;
  using Depths = std::bitset<MaxDepth + 1>;
  using ViewKey = std::pair<ValueKey, uint16_t>;

  struct Visit {
    // A copy can remove the idle-poll scratch interpretation. SELECT and
    // CONCAT query deliberateness without publishing their operands as
    // returned values. Each interpretation has its own completed visits.
    std::array<Depths, static_cast<size_t>(ReturnUse::Count)> Completed;
    Depths Deliberate;
    bool Active = false;
  };

  ReturnClassification(std::vector<ReturnPath> &Paths,
                       const MedByteDemand *OmittedBodyDemand)
      : Paths(Paths), OmittedBodyDemand(OmittedBodyDemand) {}

  std::vector<ReturnPath> &Paths;
  const MedByteDemand *OmittedBodyDemand;
  llvm::SmallDenseMap<ViewKey, Visit, 8> Visits;
  bool IdlePollRecurs = false;

  bool record(ReturnUse Use, ReturnPath Path) {
    if (Use != ReturnUse::DeliberateTest)
      Paths.push_back(Path);
    return Path.Kind == ReturnedValue::Deliberate;
  }
};

struct ReturnRegister {
  enum class Origin : uint8_t {
    Unresolved,
    Definition,
    Entry,
    RestoredPrefix,
    VoidCall,
    /// Only the exception runtime sets it (ReturnedValue::RuntimeResult).
    Runtime
  };

  Origin From = Origin::Unresolved;
  const MedVar *Value = nullptr;
  /// The call whose clobber leaves the register (VoidCall, and an
  /// Unresolved found on one path): its declared result decides what that is.
  /// For a Definition, a direct call that took and preserved that definition.
  const MedOp *Call = nullptr;

  bool operator==(const ReturnRegister &Other) const {
    return From == Other.From &&
           (From != Origin::Definition || *Value == *Other.Value);
  }
};

/// One function's SSA definitions and what it does with its calls' results.
struct FunctionFacts {
  BinaryFormat Format = BinaryFormat::Unknown;
  const MedFunc *Func = nullptr;
  /// The values the function's stack protector check makes.
  MedStackGuard StackGuard;
  ValueMap<const MedOp *> Defs;
  /// The intrinsic each bound output of a multi-output intrinsic comes from.
  ValueMap<const MedOp *> IntrinsicOutputDefs;
  /// The integer result register as a call left it that returned nothing
  /// there: an explicitly void one, or one with a float result
  /// (returnsFloatElsewhere).
  std::set<ValueKey> VoidCallClobbers;
  /// What the exception runtime leaves there (ReturnedValue::RuntimeResult).
  std::set<ValueKey> RuntimeResults;
  using Join = return_contract::PhiSite;
  ValueMap<Join> Phis;
  /// How this function uses what its calls to one function of this image
  /// return: a direct call's target, or the routine an import's stub or slot
  /// reaches (ownRoutineOf).
  struct ResultUse {
    /// Something the function does depends on a byte of one (MedByteDemand).
    bool Read = false;
    /// A return hands one back: directly, through the PHIs that merge it,
    /// or as the narrower or wider view of it a return reads.
    bool Returned = false;
    /// Bytes of a direct integer result actually consumed here.
    MedByteMask IntegerBytes = 0;
  };
  std::map<va_t, ResultUse> CallResults;
  /// The block and the value found by the shared return-register lookup.
  struct ReturnSite {
    MedBlock *Block;
    const MedVar *Value;
    ReturnRegister::Origin Origin;
    const MedOp *Call;
  };
  std::vector<ReturnSite> Returns;
  std::optional<ReturnedValue> ScratchResult;
  bool RepeatedDefinition = false;
  bool SelectsReturnValue = false;
  /// Whether an instruction computes the return register for a return alone
  /// (computesResultForReturn), asked only where it decides the answer.
  bool ComputesReturnValue = false;
  bool HasScalarShift = false;
  /// Whether the return register is written, rather than simply handed
  /// back from an incoming parameter.
  bool WritesReturnRegister = false;
  /// The calls whose result an operation reads though nothing depends on a
  /// byte of it, such as the rest of a register a `setcc` wrote a byte of.
  std::vector<const MedOp *> UnreadCalls;
  /// Those results with what their calls hand back
  /// (ReturnContracts::summarize).
  std::vector<std::pair<MedVar, ReturnPath>> UnreadResults;
  /// What each path to a return hands back (ReturnContracts::summarize).
  std::vector<ReturnPath> Paths;
  /// Where no path returns: whether that is proven (hasProvenNoReturnExit).
  bool NeverReturns = false;
  /// Some operation gives the stack pointer a value no constant away from
  /// the one the function was entered with (goLeavesItsStack).  Assembly
  /// that switches or realigns its stack stores a result through the
  /// pointer it restores, at no offset from its entry that names the word
  /// (`runtime.asmcgocall`, `runtime.callCgoMmap`).
  bool LeavesItsStack = false;

  void define(const MedBlock &Block, const PhiNode &Phi) {
    if (!Phis.try_emplace(keyOf(Phi.Output), Join{&Phi, &Block}).second)
      RepeatedDefinition = true;
  }

  void define(const MedOp &Op) {
    if (Op.Output.Size && !Op.Output.isConst() &&
        !Defs.try_emplace(keyOf(Op.Output), &Op).second)
      RepeatedDefinition = true;
    for (const MedVar &Out : Op.IntrinsicOutputs)
      if (!Out.isConst())
        IntrinsicOutputDefs.try_emplace(keyOf(Out), &Op);
  }
};

/// A live-in self-copy names the value the register already holds.
bool writesReturnRegister(const MedOp &Op, const MedVar &Value,
                          const TargetRegInfo &TRI) {
  return Value.Kind == MedVar::Reg && Value.RegOff == TRI.IntReturnReg &&
         !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
           Op.Inputs[0] == Value);
}

bool isReturningVoidSourceCall(const MedOp &Op) {
  return (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
         !Op.DoesNotReturn && Op.SourceCallHint &&
         Op.SourceCallHint->Signature.ReturnType->Kind == NdTypeKind::Void;
}

// Loggers with nonliteral formats need not have a source-call hint. A
// verified void result still kills the integer return value on that edge.
// Respect an explicit result binding and edits to the linked definition.
bool leavesVoidCallClobber(const BinaryImage &Image, const MedOp &Op) {
  // A MIPS import can have a checked scalar ABI without a source hint.
  // Only the call that still matches that ABI can leave a void clobber.
  if (isMIPS(Image.Arch))
    return !Op.DoesNotReturn && Op.ScalarCallSignature &&
           Op.ScalarCallSignature->ReturnKind == NdTypeKind::Void &&
           boundFloatingCallArguments(Op, Image.Arch, Image.abiFormat())
               .has_value();
  if (Image.Arch == Arch::AArch64)
    return isReturningVoidSourceCall(Op);
  // HighC can consume the call-info list before return recovery. A
  // validated signature on the operation survives in either projection.
  if (!Op.DoesNotReturn && isX86LinuxBoundVoidHelper(Image, Op))
    return true;
  return Image.X86LinuxSites && Op.Opcode == NdOp::CALL && !Op.DoesNotReturn &&
         !Op.Output.Size && Op.NumInputs && Op.Inputs[0].isConst() &&
         (!Op.SourceCallHint || isReturningVoidSourceCall(Op)) &&
         Image.X86LinuxSites->isVoidLogger(Op.Inputs[0].ConstVal) &&
         !Image.functionHasBytePatch(Op.Inputs[0].ConstVal);
}

/// Whether \p Op is a call that returned a float in a register of its own. The
/// integer result register then holds nothing the program knows, as after a
/// call that returns nothing. What a call leaves on the x87 stack is its
/// result (X87CallContract); only a declaration tells one in a vector register
/// from what the callee happened to leave there.
bool returnsFloatElsewhere(const MedOp &Op, const TargetRegInfo &TRI) {
  return (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
         !Op.DoesNotReturn && Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
         (TRI.isX87StackReg(Op.Output.RegOff) ||
          (Op.ScalarCallSignature &&
           Op.ScalarCallSignature->ReturnKind == NdTypeKind::Float &&
           Op.Output.RegOff != TRI.IntReturnReg));
}

bool isComparison(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_ISNAN:
    return true;
  default:
    return false;
  }
}

/// The integer register at a return, including definitions that every edge
/// of a join carries unchanged. Keep the answers at predecessor block ends
/// between queries on the same function.
class ReturnRegisterLookup {
public:
  ReturnRegisterLookup(const MedFunc &Func, const TargetRegInfo &TRI,
                       const BinaryImage &Img)
      : Func(Func), TRI(TRI), Image(Img) {
    // Identify the occurrence, not every call to a slot's initializer.
    const bool X86 = Img.Arch == Arch::X86 || Img.Arch == Arch::X64;
    if (X86 || Img.AArch64LinuxKernel)
      for (const MedCallInfo &CI : Func.CallInfos) {
        if (!CI.SourceCalleeType || !CI.SourceCalleeType->RetType ||
            CI.SourceCalleeType->RetType->Kind != NdTypeKind::Void)
          continue;
        // A kernel logger has a declared prefix even when the format,
        // not a prototype, supplies the rest of the arguments.
        if (X86 ? !CI.ArgumentsFromPrototype
                : CI.IsIndirect || !CI.SourceCalleeType->FunctionVariadic ||
                      CI.VarArgFixedCount <= 0)
          continue;
        const auto *Block = blockById(CI.BlockId);
        if (!Block || CI.OpIdx < 0 || size_t(CI.OpIdx) >= Block->Ops.size())
          continue;
        const auto &Op = Block->Ops[CI.OpIdx];
        if (Op.DoesNotReturn)
          continue;
        if (X86) {
          // A typed void slot can clobber AX without a result output.
          if (!Op.IntegerCallSignature || Op.Output.Size)
            continue;
        } else if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
                   !Op.Inputs[0].isConst() ||
                   Op.Inputs[0].ConstVal != CI.TargetAddr) {
          continue;
        }
        BoundVoidCalls.insert(&Op);
      }
    if (Img.AArch64LinuxKernel && Func.CompleteLiftCoverage &&
        Func.UnsafeIndirectBranchAddresses.empty()) {
      const auto &ABIs = Img.AArch64LinuxKernel->RoutineABIs;
      if (const auto It = ABIs.find(Func.Entry);
          It != ABIs.end() &&
          It->second == AArch64LinuxRoutineABI::CPUIdlePoll &&
          !Img.functionHasBytePatch(Func.Entry))
        Poll = &*Img.AArch64LinuxKernel;
    }
  }

  bool hasCompleteSSA() const {
    return Func.CompleteLiftCoverage && !Func.SkippedSSA &&
           Func.UnsafeIndirectBranchAddresses.empty();
  }

  bool canJoinEntryWithVoid() const {
    return (TRI.TheArch == Arch::AArch64 || isMIPS(TRI.TheArch)) &&
           hasCompleteSSA();
  }

  bool boundVoid(const MedOp &Op) const { return BoundVoidCalls.contains(&Op); }

  bool leavesVoid(const MedOp &Op) const {
    return boundVoid(Op) || leavesVoidCallClobber(Image, Op) ||
           returnsFloatElsewhere(Op, TRI);
  }

  ReturnRegister at(const MedBlock &Block, size_t Index) {
    const MedOp &Return = Block.Ops[Index];
    if (Return.NumInputs >= 1) {
      const MedVar &Operand = Return.Inputs[0];
      // A link-register return usually names the destination. An x86 return
      // names its result even after copy propagation substitutes a source.
      if ((Operand.Kind == MedVar::Reg && Operand.RegOff == TRI.IntReturnReg) ||
          TRI.TheArch == Arch::X86 || TRI.TheArch == Arch::X64) {
        const Origin From = restoredResult(Operand);
        return {From, From == Origin::Entry ? nullptr : &Operand};
      }
    }
    if (const auto Local = definitionIn(Block, Index))
      return *Local;

    std::optional<ReturnRegister> Common;
    bool Resumed = false;
    llvm::SmallPtrSet<const MedBlock *, 8> Visited;
    llvm::SmallVector<const MedBlock *, 8> Work;
    bool MixedEntry = false;
    const auto Agree = [&](ReturnRegister Register) {
      if (Register.From == Origin::Unresolved)
        return false;
      if (Common && *Common != Register) {
        if (!((Common->From == Origin::Entry &&
               Register.From == Origin::VoidCall) ||
              (Register.From == Origin::Entry &&
               Common->From == Origin::VoidCall)))
          return false;
        // A conditional BIOS wait leaves the old r0 on only one edge.
        // No result survives both, including through a forwarding thunk.
        const ReturnRegister &Void =
            Common->From == Origin::VoidCall ? *Common : Register;
        if (Image.ARMGameBoyAdvance && Void.Call && hasCompleteSSA() &&
            gbaExternalMedService(*Void.Call))
          Register = Void;
        else if (canJoinEntryWithVoid())
          // A w0-only PHI does not define x0. The untouched entry value
          // still needs the usual check for writes and caller reads.
          Register = {Origin::Entry};
        else
          return false;
        MixedEntry = true;
      }
      Common = Register;
      return true;
    };
    const auto Enter = [&](const MedBlock &Current) {
      if (!Current.ExceptionalPreds.empty())
        return false;
      if ((Current.Preds.empty() || &Current == &Func.Blocks.front()) &&
          !Agree({Origin::Entry}))
        return false;
      for (int Pred : Current.Preds) {
        const MedBlock *Previous = blockById(Pred);
        if (!Previous)
          return false;
        if (Visited.insert(Previous).second)
          Work.push_back(Previous);
      }
      return true;
    };
    if (!Enter(Block))
      return {};
    while (!Work.empty()) {
      const MedBlock *Pred = Work.pop_back_val();
      // Where the function's own code reaches the return as well, what that
      // brings shows what the function means.
      if (Pred->Role == MedBlockRole::HandlerResume) {
        Resumed = true;
        continue;
      }
      if (const auto Known = Ends.find(Pred); Known != Ends.end()) {
        if (!Agree(Known->second))
          return {};
      } else if (const auto Local = definitionIn(*Pred, Pred->Ops.size())) {
        Ends.try_emplace(Pred, *Local);
        if (!Agree(*Local))
          return {};
      } else if (!Enter(*Pred)) {
        return {};
      }
    }
    if (!Common)
      return Resumed ? ReturnRegister{Origin::Runtime} : ReturnRegister{};
    if (MixedEntry)
      return *Common; // The two origins are not interchangeable in Ends.
    // All reachable witnesses agreed, so each transparent block visited by
    // this walk has that same value at its end.
    for (const MedBlock *Pred : Visited)
      Ends.try_emplace(Pred, *Common);
    return *Common;
  }

  /// The caller-provided output area in X8 does not also return a scalar in
  /// X0. X8 can be an ordinary scratch input in assembly. Require a write
  /// through its entry value on every normal return, with no later X0/W0
  /// definition, and defer to callers that actually consume the register.
  bool returnsInStorage(const FunctionFacts *Selected,
                        const MedByteDemand *Demand = nullptr) {
    if (TRI.TheArch != Arch::AArch64 || !Image.AArch64LinuxKernel ||
        Func.CC != CallingConv::ARM_AAPCS || Func.Params.empty())
      return false;
    const MedVar &Param = Func.Params.back();
    if (Param.Kind != MedVar::Param ||
        Param.RegOff != TRI.indirectResultReg() ||
        Param.Size != TRI.PointerSize || Param.Id < 0 ||
        Func.ExactRegisterParameters || !hasCompleteSSA() ||
        !Func.MultiReturn.empty() || Func.IsVariadic ||
        Func.CallersReadIntegerResult ||
        (Func.ReturnValueEvidence != MedReturnValueEvidence::Unknown &&
         Func.ReturnValueEvidence !=
             MedReturnValueEvidence::ReturnsAggregate) ||
        Image.functionHasBytePatch(Func.Entry))
      return false;
    llvm::SmallVector<const MedBlock *, 8> Work;
    if (Selected) {
      for (const auto &Site : Selected->Returns)
        Work.push_back(Site.Block);
      return writesStorage(*Selected, Work, Demand);
    }

    // An omitted conversion is shared and immutable. Only index its SSA
    // definitions and exits, not a copy or another full return analysis.
    FunctionFacts Facts;
    for (const MedBlock &B : Func.Blocks) {
      if (B.isRuntimeEntry() || !B.ExceptionalPreds.empty())
        return false;
      for (const auto &Phi : B.Phis)
        Facts.define(B, Phi);
      for (const auto &Op : B.Ops) {
        Facts.define(Op);
        if (Op.Opcode == NdOp::RETURN)
          Work.push_back(&B);
      }
    }
    return writesStorage(Facts, Work, nullptr);
  }

  bool writesStorage(const FunctionFacts &F,
                     llvm::SmallVectorImpl<const MedBlock *> &Work,
                     const MedByteDemand *Demand) {
    if (Work.empty() || F.RepeatedDefinition)
      return false;
    const MedVar &Param = Func.Params.back();
    // Follow full-width addresses, not the contents read through them. A
    // saved pointer may reach a later store via a join. Every incoming
    // definition must reach the same byte of the caller's object.
    llvm::SmallDenseMap<ValueKey, std::optional<uint64_t>, 8, MedValueKeyInfo>
        Offsets;
    const auto Offset = [&](auto &&Self, const MedVar &V,
                            unsigned Depth) -> std::optional<uint64_t> {
      if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Temp) ||
          V.Size != Param.Size || Depth >= ReturnClassification::MaxDepth)
        return std::nullopt;
      const auto Key = keyOf(V);
      const auto *Def = F.Defs.lookup(Key);
      const auto Join = F.Phis.find(Key);
      const auto Matches = [&](const MedVar &Out) {
        return Out.Size == V.Size &&
               (V.Kind != MedVar::Reg || Out.RegOff == V.RegOff);
      };
      if (F.IntrinsicOutputDefs.contains(Key) ||
          (Def && !Matches(Def->Output)) ||
          (Join != F.Phis.end() && (Def || !Matches(Join->second.Phi->Output))))
        return std::nullopt;
      if (V.Kind == MedVar::Reg && V.RegOff == Param.RegOff &&
          V.Id == Param.Id && V.SSAVer == 0 && Join == F.Phis.end() &&
          (!Def || isIncomingRegisterCopy(*Def)))
        return 0;
      if (Join == F.Phis.end() &&
          (!Def || (Def->Opcode != NdOp::COPY && Def->Opcode != NdOp::INT_ADD)))
        return std::nullopt;
      // An unfinished visit is not a proof. A cycle cannot invent a base.
      if (auto [It, Fresh] = Offsets.try_emplace(Key, std::nullopt); !Fresh)
        return It->second;
      std::optional<uint64_t> At;
      if (Def) {
        if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1)
          At = Self(Self, Def->Inputs[0], Depth + 1);
        else if (Def->Opcode == NdOp::INT_ADD && Def->NumInputs == 2) {
          const unsigned I = Def->Inputs[0].isConst() ? 0 : 1;
          const auto &Addend = Def->Inputs[I];
          // ADD Xd, Xn, #imm can carry a 32-bit scalar immediate;
          // the address itself must keep all its bytes.
          if (!isScalarLiteral(Addend) || !Addend.Size ||
              Addend.Size > Param.Size ||
              !llvm::isUIntN(8 * Addend.Size - 1, Addend.ConstVal))
            return std::nullopt;
          At = Self(Self, Def->Inputs[1 - I], Depth + 1);
          if (!At || Addend.ConstVal > INT64_MAX - *At)
            return std::nullopt;
          *At += Addend.ConstVal;
        }
      } else {
        const auto &[Phi, Block] = Join->second;
        if (Block->isRuntimeEntry() || !Block->ExceptionalPreds.empty() ||
            Block->isFunctionEntry(Func.Entry) ||
            !hasCompleteOrdinaryPhiInputs(
                *Block, *Phi, {Block->Preds.begin(), Block->Preds.end()}))
          return std::nullopt;
        for (const auto &[Id, Input] : Phi->Args) {
          const auto *Pred = blockById(Id);
          if (!Pred || Pred->isRuntimeEntry() ||
              !Pred->ExceptionalSuccs.empty() ||
              !llvm::is_contained(Pred->Succs, Block->Id))
            return std::nullopt;
          const auto Arm = Self(Self, Input, Depth + 1);
          if (!Arm || (At && Arm != At))
            return std::nullopt;
          At = Arm;
        }
      }
      if (At)
        Offsets[Key] = At;
      return At;
    };
    // A lookup may initialize a large empty record, then only populate
    // it on success. Without a corroborating declaration require an all-
    // zero prefix. A declared record may already contain real fields.
    // In either case it must exceed two GPRs before any call.
    const bool Record =
        Func.ReturnValueEvidence == MedReturnValueEvidence::ReturnsAggregate;
    std::optional<bool> Initialized;
    const auto LargeWrite = [&] {
      if (Initialized)
        return *Initialized;
      Initialized = false;
      const auto &Entry = Func.Blocks.front();
      if (!Entry.isFunctionEntry(Func.Entry) || !Entry.Preds.empty() ||
          !Entry.ExceptionalPreds.empty())
        return false;
      const unsigned Required = 2 * TRI.FullRegWidth + 1;
      const auto Prefix = llvm::maskTrailingOnes<uint64_t>(Required);
      uint64_t BytesWritten = 0;
      for (const auto &Op : Entry.Ops) {
        if (Op.Dead)
          continue;
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
          break;
        if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
            (!Record &&
             (!isScalarLiteral(Op.Inputs[1]) || Op.Inputs[1].ConstVal)))
          continue;
        const auto At = Offset(Offset, Op.Inputs[0], 0);
        if (!At || *At >= Required)
          continue;
        const auto Bytes =
            std::min<unsigned>(Op.Inputs[1].Size, Required - *At);
        BytesWritten |= llvm::maskTrailingOnes<uint64_t>(Bytes) << *At;
        if (BytesWritten == Prefix) {
          Initialized = true;
          break;
        }
      }
      return *Initialized;
    };
    // A comparison in a lookup loop can borrow X0 and put back the
    // running length. Follow its predecessors, not the comparison result,
    // only for a full-width save and restore of the identical SSA value.
    const auto RestoresLookup = [&](const MedBlock &B, const MedOp &Restore) {
      if (!Demand || Restore.Opcode != NdOp::COPY || Restore.NumInputs != 1 ||
          Restore.Output.Kind != MedVar::Reg ||
          Restore.Output.RegOff != TRI.IntReturnReg ||
          Restore.Output.Size != TRI.FullRegWidth)
        return false;
      const auto &V = Restore.Inputs[0];
      if (V.Kind != MedVar::Reg || V.RegOff != TRI.IntReturnReg ||
          V.Size != TRI.FullRegWidth || !V.SSAVer || !Demand->reads(V) ||
          !LargeWrite())
        return false;
      const auto &Save = B.Ops.front();
      if (Save.Opcode != NdOp::COPY || Save.NumInputs != 1 || Save.Dead ||
          Save.Inputs[0].Kind != V.Kind || Save.Inputs[0].Size != V.Size ||
          Save.Inputs[0].RegOff != V.RegOff ||
          keyOf(Save.Inputs[0]) != keyOf(V) ||
          Save.Output.Kind != MedVar::Reg || Save.Output.Size != V.Size ||
          !TRI.isCallPreserved(Save.Output.RegOff, V.Size, F.Format))
        return false;
      bool Consumed = false;
      for (const auto &Step : llvm::ArrayRef(B.Ops).drop_front()) {
        if (&Step == &Restore)
          return Consumed;
        if (Step.Dead)
          continue;
        if ((Step.Output.Kind == MedVar::Reg &&
             Step.Output.RegOff == Save.Output.RegOff) ||
            Step.Opcode == NdOp::INDIR_CALL || Step.Opcode == NdOp::INTRINSIC)
          return false;
        if (Step.Opcode == NdOp::CALL) {
          if (Consumed || !Step.NumInputs || !Step.Inputs[0].isConst() ||
              Step.DoesNotReturn ||
              !writesReturnRegister(Step, Step.Output, TRI) ||
              !Demand->reads(Step.Output))
            return false;
          Consumed = true;
        }
      }
      return false;
    };
    // A terminal memcpy or memset can fill the area instead. Match the
    // particular call and a proven nonzero byte count. The pointer those
    // routines also return in X0 is not a second result of this function.
    llvm::SmallPtrSet<const MedOp *, 4> Fills;
    for (const auto &Call : Func.CallInfos) {
      if (Call.IsIndirect || Call.Args.empty())
        continue;
      const auto *B = blockById(Call.BlockId);
      if (!B || Call.OpIdx < 0 || size_t(Call.OpIdx) >= B->Ops.size())
        continue;
      const auto &Op = B->Ops[Call.OpIdx];
      if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
          Op.Inputs[0].ConstVal != Call.TargetAddr || Op.DoesNotReturn)
        continue;
      // A nested constructor can build the declared record in place.
      // If the call has a dedicated result slot, only that slot proves
      // forwarding; other arguments may point to private temporaries.
      // Without the declaration require both an initialized object and
      // an ordinary helper with no recovered result carrier.
      const auto Base = [&](const MedVar &Arg) {
        return Offset(Offset, Arg, 0) == 0;
      };
      if (!Call.SourceCallHint && !Call.SourceCalleeType &&
          (Call.IndirectResultArgument
               ? Record && Base(Call.Args.back())
               : (Record || !Op.Output.Size) && llvm::any_of(Call.Args, Base) &&
                     (Record || LargeWrite()))) {
        Fills.insert(&Op);
        continue;
      }
      if (Call.Args.size() != 3 || !(libc::isMemSetName(Call.TargetName) ||
                                     libc::isMemCopyName(Call.TargetName)))
        continue;
      const MedVar *Bytes = &Call.Args.back();
      if (!Bytes->isConst()) {
        const auto *Def = F.Defs.lookup(keyOf(*Bytes));
        if (!Def || Def->NumInputs != 1 ||
            (Def->Opcode != NdOp::COPY && Def->Opcode != NdOp::INT_ZEXT))
          continue;
        Bytes = &Def->Inputs[0];
      }
      const auto At = Offset(Offset, Call.Args.front(), 0);
      if (!At || !isScalarLiteral(*Bytes) || !Bytes->ConstVal ||
          Bytes->ConstVal > INT64_MAX - *At)
        continue;
      Fills.insert(&Op);
    }
    llvm::SmallPtrSet<const MedBlock *, 8> Seen;
    bool Written = false;
    while (!Work.empty()) {
      const auto *B = Work.pop_back_val();
      if (!Seen.insert(B).second)
        continue;
      if (B->isRuntimeEntry() || !B->ExceptionalPreds.empty())
        return false;
      bool Filled = false;
      for (const auto &Op : llvm::reverse(B->Ops)) {
        if (Op.Dead)
          continue;
        // Only a base store anchors a direct write. A later field store
        // must not hide an intervening W0 status. A proven memory helper
        // instead leaves the destination pointer, including a field address.
        if ((Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
             Op.Inputs[1].Size && Offset(Offset, Op.Inputs[0], 0) == 0) ||
            (Op.Opcode == NdOp::CALL && Fills.contains(&Op))) {
          Written = true;
          Filled = true;
          break;
        }
        // A declared record can be initialized before a final call
        // that leaves unrelated data (or a clobber) in X0.
        if (Record && Op.Opcode == NdOp::CALL && Op.NumInputs &&
            Op.Inputs[0].isConst() && !Op.DoesNotReturn && LargeWrite()) {
          Written = true;
          Filled = true;
          break;
        }
        // A length or comparison used by the lookup may remain in X0
        // on the empty arm. This alone does not prove the return: another
        // arm must finish with a real output write (Written below).
        if (Demand && Op.Opcode == NdOp::CALL && Op.NumInputs &&
            Op.Inputs[0].isConst() && !Op.DoesNotReturn &&
            writesReturnRegister(Op, Op.Output, TRI) &&
            Demand->reads(Op.Output) && LargeWrite()) {
          Filled = true;
          break;
        }
        if (RestoresLookup(*B, Op))
          break;
        // The lift can extract W0 to store another field after writing
        // through X8. This view reads X0; a new W0 definition still wins.
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            (writesReturnRegister(Op, Op.Output, TRI) &&
             !(isRegisterLowView(Op) && Op.Inputs[0].Size == TRI.FullRegWidth &&
               Op.Output.Size < TRI.FullRegWidth)) ||
            llvm::any_of(Op.IntrinsicOutputs, [&](const MedVar &Out) {
              return writesReturnRegister(Op, Out, TRI);
            }))
          return false;
      }
      if (Filled)
        continue;
      if (B->Preds.empty() || B->isFunctionEntry(Func.Entry))
        return false;
      for (int Id : B->Preds) {
        const auto *Pred = blockById(Id);
        if (!Pred || !llvm::is_contained(Pred->Succs, B->Id))
          return false;
        Work.push_back(Pred);
      }
    }
    return Written;
  }

  // A disabled idle tracepoint can leave a frame address after rcu_idle_exit.
  // Other routines pass a temporary to a helper or finish walking a list
  // when X0 reaches its local head. Require a proof on every returning edge.
  std::optional<ReturnedValue> frameResult(const FunctionFacts &F) {
    if (!Image.AArch64LinuxKernel || F.Returns.empty() || Func.FrameSize <= 0 ||
        !Func.CompleteLiftCoverage ||
        !Func.UnsafeIndirectBranchAddresses.empty())
      return std::nullopt;
    if (!Poll && (Func.SkippedSSA || Func.CallersReadIntegerResult ||
                  Func.ReturnValueEvidence != MedReturnValueEvidence::Unknown))
      return std::nullopt;
    EntryStackOffsetProof Stack(Func, Image.Arch, F.Format, Func.EntryKind);
    for (const auto &Site : F.Returns) {
      if (Site.Origin != Origin::Definition ||
          Site.Value->Size != TRI.FullRegWidth)
        return std::nullopt;
      if (Poll || Site.Call) {
        if (!isLocalAddress(Stack, *Site.Value))
          return std::nullopt;
        continue;
      }
      const auto It = F.Phis.find(keyOf(*Site.Value));
      if (It == F.Phis.end() || &It->second.Phi->Output != Site.Value ||
          !joinsFrameAddresses(F, It->second, Stack))
        return std::nullopt;
    }
    if (Image.functionHasBytePatch(Func.Entry))
      return std::nullopt;
    return Poll ? ReturnedValue::Nothing : ReturnedValue::Scratch;
  }

private:
  using Origin = ReturnRegister::Origin;
  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const BinaryImage &Image;
  const AArch64LinuxKernelMetadata *Poll = nullptr;
  llvm::SmallPtrSet<const MedOp *, 4> BoundVoidCalls;
  llvm::SmallDenseMap<const MedBlock *, ReturnRegister, 8> Ends;
  llvm::SmallDenseMap<int64_t, const MedBlock *, 8> SparseBlocks;
  std::map<std::pair<int, int>, const MedOp *> Definitions;
  std::optional<EntryStackOffsetProof> Frame;
  std::map<int64_t, Origin> SlotsReadBack;

  const MedBlock *blockById(int Id) {
    if (Id >= 0 && static_cast<size_t>(Id) < Func.Blocks.size() &&
        Func.Blocks[Id].Id == Id)
      return &Func.Blocks[Id];
    if (SparseBlocks.empty())
      for (const MedBlock &Block : Func.Blocks)
        SparseBlocks.try_emplace(Block.Id, &Block);
    return SparseBlocks.lookup(Id);
  }

  bool isLocalAddress(EntryStackOffsetProof &Stack, const MedVar &V) const {
    const auto At = Stack.offset(V);
    return At && *At < 0 && *At >= -Func.FrameSize;
  }

  // On the exit of a local-list traversal the cursor is a load, not a
  // stack expression. Only the edge proving full-width equality identifies
  // it with the head. Do not replace the cursor on the loop's other edge.
  bool reachesLocalHead(const FunctionFacts &F, const MedBlock &Pred,
                        const MedBlock &Join, const MedVar &Arm,
                        EntryStackOffsetProof &Stack) {
    if (Pred.Succs.size() != 2 || Pred.Succs.front() == Pred.Succs.back() ||
        Pred.Ops.empty())
      return false;
    const auto &Branch = Pred.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
        !Branch.Inputs[0].isConst() || Branch.Inputs[1].isConst())
      return false;
    const auto *Cmp = F.Defs.lookup(keyOf(Branch.Inputs[1]));
    if (!Cmp || Cmp->NumInputs != 2 || Cmp->Output != Branch.Inputs[1] ||
        Cmp->Output.Size != 1 || Branch.Inputs[1].Size != 1 ||
        (Cmp->Opcode != NdOp::INT_EQUAL && Cmp->Opcode != NdOp::INT_NOTEQUAL))
      return false;
    const auto *Other = blockById(
        Pred.Succs.front() == Join.Id ? Pred.Succs.back() : Pred.Succs.front());
    if (!Other || Other->StartAddr == Join.StartAddr ||
        Branch.Inputs[0].ConstVal != (Cmp->Opcode == NdOp::INT_EQUAL
                                          ? Join.StartAddr
                                          : Other->StartAddr))
      return false;
    const auto *Move = F.Defs.lookup(keyOf(Arm));
    if (!Move || Move->Opcode != NdOp::COPY || Move->NumInputs != 1 ||
        Move->Output != Arm || Move->Inputs[0].Size != TRI.FullRegWidth ||
        Cmp->Inputs[0].Size != TRI.FullRegWidth ||
        Cmp->Inputs[1].Size != TRI.FullRegWidth)
      return false;
    for (unsigned I : {0u, 1u})
      if (Cmp->Inputs[I] == Move->Inputs[0] || Cmp->Inputs[I] == Arm)
        return isLocalAddress(Stack, Cmp->Inputs[1 - I]);
    return false;
  }

  bool joinsFrameAddresses(const FunctionFacts &F, FunctionFacts::Join J,
                           EntryStackOffsetProof &Stack) {
    const auto &Join = *J.Block;
    if (Join.isRuntimeEntry() || Join.isFunctionEntry(Func.Entry) ||
        !hasCompleteOrdinaryPhiInputs(Join, *J.Phi,
                                      {Join.Preds.begin(), Join.Preds.end()}))
      return false;
    for (const auto &[Id, Arm] : J.Phi->Args) {
      const auto *Pred = blockById(Id);
      if (!Pred || Pred->isRuntimeEntry() || !Pred->ExceptionalSuccs.empty() ||
          !llvm::is_contained(Pred->Succs, Join.Id) ||
          Arm.Kind != MedVar::Reg || Arm.RegOff != TRI.IntReturnReg ||
          Arm.Size != TRI.FullRegWidth)
        return false;
      const auto End = definitionIn(*Pred, Pred->Ops.size());
      if (!End || End->From != Origin::Definition || *End->Value != Arm)
        return false;
      if (End->Call ? !isLocalAddress(Stack, Arm)
                    : !reachesLocalHead(F, *Pred, Join, Arm, Stack))
        return false;
    }
    return true;
  }

  /// How much of \p Value, what an x86 return hands back, is the result
  /// register's entry value read back from the frame slot the entry block
  /// stored it to, as an alignment `push rax` ... `pop rax; ret` leaves it:
  /// a spill above the inferred result width may change the other bytes.
  /// Any escape of a frame address keeps the register a possible result.
  Origin restoredResult(const MedVar &Value) {
    // Copy propagation may name the pop's own value for the register.
    if (Value.Size != TRI.FullRegWidth || Value.Id < 0 ||
        (Value.Kind == MedVar::Reg && Value.SSAVer == 0) ||
        Func.Blocks.empty() || !Func.CompleteLiftCoverage || Func.SkippedSSA)
      return Origin::Definition;
    if (Definitions.empty())
      for (const MedBlock &B : Func.Blocks)
        for (const MedOp &Op : B.Ops)
          if (Op.Output.Id >= 0 && Op.Output.Size)
            Definitions.try_emplace({Op.Output.Id, Op.Output.SSAVer}, &Op);
    const auto Load = Definitions.find({Value.Id, Value.SSAVer});
    if (Load == Definitions.end() || Load->second->Opcode != NdOp::LOAD ||
        Load->second->NumInputs != 1 ||
        Load->second->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return Origin::Definition;
    if (!Frame)
      Frame.emplace(Func, Image.Arch, Image.abiFormat(), Func.EntryKind);
    const auto Slot = Frame->offset(Load->second->Inputs[0]);
    if (!Slot || *Slot >= 0 || *Slot > -static_cast<int64_t>(Value.Size))
      return Origin::Definition;
    if (const auto Known = SlotsReadBack.find(*Slot);
        Known != SlotsReadBack.end())
      return Known->second;
    return SlotsReadBack[*Slot] = savedResult(*Slot, Value.Size);
  }

  // Win64 can describe a single push of the volatile result register
  // as stack allocation. In an otherwise private word, a local in the
  // upper half leaves EAX as it was on entry. A caller reading any part
  // of the register still keeps the whole value (RestoredPrefix).
  bool allocatesResultSlot(const MedOp &Store, int64_t Slot,
                           uint16_t Bytes) const {
    if (TRI.TheArch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
        Slot != -int64_t(Bytes) || Func.FrameSize != Bytes ||
        Store.Addr != Func.Entry ||
        Store.MemoryOrdering != NdMemoryOrdering::None ||
        Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Store.Inputs[0].Kind != MedVar::Reg ||
        Store.Inputs[0].RegOff != TRI.StackPointer || !Func.ExceptionMetadata)
      return false;
    const auto &EH = *Func.ExceptionMetadata;
    if (!EH.CodeRange.isValid() || EH.CodeRange.Begin != Func.Entry ||
        EH.PrologueSize >= EH.CodeRange.size() ||
        (EH.FunctionEntry && EH.FunctionEntry != Func.Entry) ||
        EH.UnwindFlags || !EH.FragmentRanges.empty() ||
        EH.Personality != ExceptionPersonality::None ||
        EH.UnwindOperations.size() != 1)
      return false;
    const auto &Allocation = EH.UnwindOperations.front();
    if (Allocation.Kind != UnwindOperationKind::AllocateSmall ||
        Allocation.SlotCount != 1 || Allocation.OpInfo ||
        Allocation.CodeOffset != EH.PrologueSize)
      return false;
    auto Layout = decodeX64UnwindFrame(EH, /*AllowFrameRegister=*/false);
    if (!Layout) {
      llvm::consumeError(Layout.takeError());
      return false;
    }
    return Layout->AllocatedBytes == Bytes;
  }

  /// The part of the frame slot at \p Slot, of \p Bytes, that holds the
  /// register's entry value from the entry block on (restoredResult).
  Origin savedResult(int64_t Slot, uint16_t Bytes) {
    const bool X86 = TRI.TheArch == Arch::X86 || TRI.TheArch == Arch::X64;
    unsigned Width =
        X86 && Func.ReturnType && Func.ReturnType->Kind == NdTypeKind::Int
            ? Func.ReturnType->Size
            : 0;
    bool LocalAbove = false;
    const auto IsStack = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer;
    };
    const auto InFrame = [&](const MedVar &V) {
      if (V.isConst())
        return false;
      if (IsStack(V))
        return true;
      const auto At = Frame->offset(V);
      return At && *At < 0;
    };
    // A frame address may move on only to a value whose own uses this walk
    // judges: the stack pointer, or a temporary or a register no call takes
    // an argument in, at an offset the proof knows. Anywhere else it leaves:
    // `push rax; mov rdi, rsp; call get; pop rax` returns what get wrote.
    const auto Followed = [&](const MedVar &V) {
      return IsStack(V) ||
             (Frame->offset(V) &&
              (V.Kind == MedVar::Temp ||
               (V.Kind == MedVar::Reg &&
                TRI.isCallPreserved(V.RegOff, V.Size, Image.abiFormat()))));
    };
    for (const MedCallInfo &Call : Func.CallInfos)
      if (llvm::any_of(Call.Args, InFrame))
        return Origin::Definition;
    const MedBlock &Entry = Func.Blocks.front();
    bool EntryStore = false;
    // A call can leave its result in the register with no output of its own
    // before results are bound: the register's entry value is the one the
    // entry block stores only before any call.
    bool EntryCall = false;
    for (const MedBlock &B : Func.Blocks) {
      for (const PhiNode &Phi : B.Phis)
        if (!Followed(Phi.Output) &&
            llvm::any_of(Phi.Args,
                         [&](const auto &Arm) { return InFrame(Arm.second); }))
          return Origin::Definition;
      for (const MedOp &Op : B.Ops) {
        if (&B == &Entry &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
             Op.Opcode == NdOp::INTRINSIC))
          EntryCall = true;
        if (Op.Dead)
          continue;
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          const MedVar &Input = Op.Inputs[I];
          if (Input.isConst())
            continue;
          if ((Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE) || I) {
            if (InFrame(Input) && !isComparison(Op.Opcode) &&
                (!computesAddress(Op.Opcode) || !Followed(Op.Output)))
              return Origin::Definition;
            continue;
          }
          const auto At = Frame->offset(Input);
          // A stack pointer the proof cannot place may address the slot.
          if (!At && IsStack(Input))
            return Origin::Definition;
          if (!At || Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
              !Op.Inputs[1].Size || *At >= Slot + static_cast<int64_t>(Bytes) ||
              *At + static_cast<int64_t>(Op.Inputs[1].Size) <= Slot)
            continue;
          const MedVar &Stored = Op.Inputs[1];
          // A push may make room for a local in the high bytes. Its
          // low bytes are still the incoming register. A partial overlap
          // with the result, even by one byte, defines a possible value.
          if (EntryStore && Width && Width < Bytes && *At >= Slot + Width &&
              *At + Stored.Size <= Slot + Bytes) {
            LocalAbove = true;
            continue;
          }
          if (EntryStore || &B != &Entry || EntryCall || *At != Slot ||
              Stored.Kind != MedVar::Reg || Stored.RegOff != TRI.IntReturnReg ||
              Stored.SSAVer != 0 || Stored.Size != Bytes)
            return Origin::Definition;
          EntryStore = true;
          if (Width == Bytes && allocatesResultSlot(Op, Slot, Bytes))
            Width = sizeof(uint32_t);
        }
      }
    }
    if (!EntryStore)
      return Origin::Definition;
    return LocalAbove ? Origin::RestoredPrefix : Origin::Entry;
  }

  /// Whether an operation makes an address of the address it is given.
  static bool computesAddress(NdOp Opcode) {
    switch (Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_AND:
    case NdOp::INT_ZEXT:
    case NdOp::SUBBYTES:
      return true;
    default:
      return false;
    }
  }

  std::optional<ReturnRegister> definitionIn(const MedBlock &Block,
                                             size_t End) const {
    size_t PreservingCall = End;
    for (size_t I = End; I-- > 0;) {
      const MedOp &Op = Block.Ops[I];
      const auto Writes = [&](const MedVar &Value) {
        return Value.Size == TRI.FullRegWidth &&
               writesReturnRegister(Op, Value, TRI);
      };
      if (Writes(Op.Output)) {
        // A BL can leave a pointer to a temporary in X0 rather than
        // produce a result. Require a use of this very definition, not
        // just an earlier call passing some address in the same frame.
        const MedOp *Use = nullptr;
        if (PreservingCall != End &&
            (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB ||
             Op.Opcode == NdOp::COPY)) {
          const auto *CI = Func.findCall(Block.Id, PreservingCall);
          if (CI && !CI->Args.empty() && !CI->IsIndirect &&
              CI->Args.front().Size == TRI.FullRegWidth &&
              (CI->Args.front() == Op.Output ||
               (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                CI->Args.front() == Op.Inputs[0])))
            Use = &Block.Ops[PreservingCall];
        }
        return ReturnRegister{Origin::Definition, &Op.Output, Use};
      }
      for (const MedVar &Output : Op.IntrinsicOutputs)
        if (Writes(Output))
          return ReturnRegister{Origin::Definition, &Output};
      // DCE can discard an unobserved BIOS scratch definition. The SWI
      // still clobbers r0, so a wrapper cannot forward its old argument.
      if (Image.ARMGameBoyAdvance)
        if (const auto *Service = gbaExternalMedService(Op);
            Service && gba::isUnspecifiedResult(Service->Number, 0))
          return ReturnRegister{Origin::VoidCall, nullptr, &Op};
      // Even if a local trace stub leaves x0 physically intact, the
      // argument of trace_cpu_idle_rcuidle(PWR_EVENT_EXIT, cpu) is not
      // cpu_idle_poll's result. A later w0 write wins above as usual.
      if (Poll && Op.Opcode == NdOp::CALL && Op.NumInputs &&
          Op.Inputs[0].isConst() && isReturningVoidSourceCall(Op)) {
        const auto &ABIs = Poll->RoutineABIs;
        if (const auto It = ABIs.find(Op.Inputs[0].ConstVal);
            It != ABIs.end() &&
            It->second == AArch64LinuxRoutineABI::TraceCPUIdle)
          return ReturnRegister{Origin::VoidCall, nullptr, &Op};
      }
      // Source binding can remove the call's result output. Its register
      // clobber still determines what reaches the exit.
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      const bool Void = leavesVoid(Op);
      if ((Void || TRI.TheArch == Arch::AArch64) &&
          callClobbersRegister(Op, TRI.IntReturnReg, TRI.FullRegWidth, TRI,
                               Image.abiFormat()))
        return ReturnRegister{Void ? Origin::VoidCall : Origin::Unresolved,
                              nullptr, &Op};
      if (Image.AArch64LinuxKernel && (Op.CallPreservedGPRs & 1) &&
          Op.Opcode == NdOp::CALL && !Op.DoesNotReturn && !Op.IsTailCall &&
          Block.ExceptionalSuccs.empty())
        PreservingCall = I;
    }
    for (const PhiNode &Phi : Block.Phis)
      if (Phi.Output.Kind == MedVar::Reg &&
          Phi.Output.RegOff == TRI.IntReturnReg &&
          Phi.Output.Size == TRI.FullRegWidth)
        return ReturnRegister{Origin::Definition, &Phi.Output};
    return std::nullopt;
  }
};

/// The constant addresses \p Call reaches its callee by: a direct call's
/// target, or the slot an indirect call reads it from (`call *slot`, or a load
/// of the slot it calls through), given each value's definition \p Defs.
struct CallAddress {
  std::optional<va_t> Target, Slot;
};
CallAddress callAddressOf(const MedFunc &Func, const MedOp &Call,
                          const ValueMap<const MedOp *> &Defs) {
  CallAddress Address;
  if (Call.NumInputs < 1)
    return Address;
  const MedVar &Callee = Call.Inputs[0];
  if (Call.Opcode == NdOp::CALL && Callee.isConst())
    Address.Target = static_cast<va_t>(Callee.ConstVal);
  else if (Call.Opcode == NdOp::INDIR_CALL)
    Address.Slot = indirectCallSlot(Func, Call, [&](const MedVar &Value) {
      const auto Definition = Defs.find(keyOf(Value));
      return Definition == Defs.end() ? nullptr : Definition->second;
    });
  return Address;
}

/// The routine of this image a call by \p Address reaches through the stub
/// or slot of an import the loader starts at it (importOwnRoutine): the C
/// calls that routine, so its contract is the call's.
std::optional<va_t> ownRoutineOf(const BinaryImage &Img,
                                 const std::map<va_t, va_t> &ArgumentSources,
                                 const CallAddress &Address) {
  if (!Address.Target && !Address.Slot)
    return std::nullopt;
  return importOwnRoutine(Img, &ArgumentSources,
                          Address.Target ? *Address.Target : *Address.Slot);
}

static void refineGuardedReturnInputs(const FunctionFacts &F);

FunctionFacts collectFacts(MedFunc &Func, const TargetRegInfo &TRI,
                           const BinaryImage &Img,
                           const std::map<va_t, va_t> &ArgumentSources,
                           MedByteDemand *OmittedBodyDemand,
                           MedStackProjection Projection) {
  FunctionFacts Facts;
  Facts.Format = Img.Format;
  Facts.Func = &Func;
  Facts.StackGuard = MedStackGuard(Func, Img);
  llvm::SmallDenseSet<uint32_t, 4> VoidSites;
  std::vector<const MedOp *> Calls;
  MedByteDemand CallerDemand(TRI, !OmittedBodyDemand &&
                                      medLeavesOtherRegisters(Func));
  MedByteDemand &Demand = OmittedBodyDemand ? *OmittedBodyDemand : CallerDemand;
  ReturnRegisterLookup ReturnRegisters(Func, TRI, Img);
  bool JoinsReturnRegister = false;
  const bool HasRegistration = Img.Arch == Arch::X86 && Img.isCOFF() &&
                               Func.ExceptionMetadata &&
                               Func.ExceptionMetadata->Registration;
  for (MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      JoinsReturnRegister |= Phi.Output.Kind == MedVar::Reg &&
                             Phi.Output.RegOff == TRI.IntReturnReg;
      Facts.define(Block, Phi);
      Demand.define(Phi);
    }
    for (const MedOp &Op : Block.Ops) {
      Facts.HasScalarShift |= return_contract::isScalarShift(Op);
      if (Block.Role == MedBlockRole::HandlerResume) {
        if (writesReturnRegister(Op, Op.Output, TRI))
          Facts.RuntimeResults.insert(keyOf(Op.Output));
        if (!Facts.Defs.try_emplace(keyOf(Op.Output), &Op).second &&
            Op.Output.Size)
          Facts.RepeatedDefinition = true;
        Demand.define(Op);
        continue;
      }
      Facts.WritesReturnRegister |=
          writesReturnRegister(Op, Op.Output, TRI) ||
          llvm::any_of(Op.IntrinsicOutputs, [&](const MedVar &Output) {
            return writesReturnRegister(Op, Output, TRI);
          });
      Facts.define(Op);
      if (HasRegistration)
        if (const MedVar *Link = x86RegistrationLink(Op);
            Link && !Link->isConst() && Link->Id >= 0)
          Facts.RuntimeResults.insert(keyOf(*Link));
      if (Op.Opcode == NdOp::RETURN) {
        if (isRegistrationDisplayRuntimeReturn(Func, Op.Addr))
          continue;
        const ReturnRegister Register = ReturnRegisters.at(
            Block, static_cast<size_t>(&Op - Block.Ops.data()));
        Facts.Returns.push_back(
            {&Block, Register.Value, Register.From, Register.Call});
        // classify sees through the views MedByteDemand::handBack follows.
        if (Register.Value && !OmittedBodyDemand)
          Demand.handBack(*Register.Value, Func.DefinedReturnBytes);
        continue;
      }
      Demand.define(Op);
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        if (!OmittedBodyDemand && Op.Output.Size && !Op.Output.isConst())
          Calls.push_back(&Op);
        if (Op.CallSiteId && ReturnRegisters.leavesVoid(Op)) {
          VoidSites.insert(Op.CallSiteId);
          // X0 may already have an SSA definition before the variadic
          // declaration is recovered. It is the clobber, not a result.
          if (Op.Output.Size && writesReturnRegister(Op, Op.Output, TRI) &&
              ReturnRegisters.boundVoid(Op))
            Facts.VoidCallClobbers.insert(keyOf(Op.Output));
        }
      }
    }
  }
  if (!VoidSites.empty())
    for (const auto &Clobber : Func.CallClobbers)
      if (Clobber.Value.RegOff == TRI.IntReturnReg &&
          !Clobber.PreservedPrefixSize && VoidSites.count(Clobber.CallSiteId))
        Facts.VoidCallClobbers.insert(keyOf(Clobber.Value));
  // A conditional void call can leave either the untouched entry register
  // (x0 or v0) or a clobber. Joining them is not a machine write. Let
  // classify inspect the incoming edges. A real write still counts above.
  if (!ReturnRegisters.canJoinEntryWithVoid() || Facts.VoidCallClobbers.empty())
    Facts.WritesReturnRegister |= JoinsReturnRegister;
  // Byte demand follows the collected PHIs when it settles. Give it and
  // both source projections the same operand on the proven edge.
  if (Projection == MedStackProjection::Source && !OmittedBodyDemand &&
      !Facts.Phis.empty())
    refineGuardedReturnInputs(Facts);
  Facts.ScratchResult = ReturnRegisters.frameResult(Facts);
  Demand.settle();
  if (!Facts.ScratchResult && Projection == MedStackProjection::Source &&
      !OmittedBodyDemand && ReturnRegisters.returnsInStorage(&Facts, &Demand))
    Facts.ScratchResult = ReturnedValue::Scratch;
  // A call's callee is known once every definition is: an indirect call may
  // load its slot in a later block.
  for (const MedOp *Call : Calls) {
    // Whether a function returns a value says nothing of what it leaves in
    // another register, which a call may be given as its result.
    if (Call->Output.Kind == MedVar::Reg &&
        Call->Output.RegOff == TRI.IntReturnReg &&
        !Demand.reads(Call->Output) && Demand.used(Call->Output))
      Facts.UnreadCalls.push_back(Call);
    const CallAddress Address = callAddressOf(Func, *Call, Facts.Defs);
    std::optional<va_t> Callee = Address.Target;
    if (const std::optional<va_t> Own =
            ownRoutineOf(Img, ArgumentSources, Address))
      Callee = Own;
    if (!Callee)
      continue;
    FunctionFacts::ResultUse &Use = Facts.CallResults[*Callee];
    Use.Read |= Demand.reads(Call->Output);
    Use.Returned |= Demand.handsBack(Call->Output);
    if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
        !OmittedBodyDemand && !Func.SkippedSSA && !Call->Dead &&
        Call->Opcode == NdOp::CALL && Call->NumInputs &&
        Call->RegisterContract == CallRegisterContract::Platform &&
        Call->Inputs[0].isConst() && Call->Inputs[0].ConstVal == *Callee &&
        Call->Output.Kind == MedVar::Reg &&
        Call->Output.RegOff == TRI.IntReturnReg && !Call->SourceCallHint &&
        !Call->ScalarCallSignature && !Call->CalleeFloatReturnBytes)
      Use.IntegerBytes |= Demand.bytesRead(Call->Output);
  }
  return Facts;
}

/// A delayed return can copy its link into a temporary before an empty slot.
static bool isReturnControlOp(const MedOp &Op, const MedOp *Ret,
                              const TargetRegInfo &TRI) {
  if (Op.Opcode == NdOp::NOP)
    return true;
  if (!Ret || Ret->NumInputs != 1 || Op.Opcode != NdOp::COPY ||
      Op.NumInputs != 1 || Op.Output.Kind != MedVar::Temp)
    return false;
  const MedVar &Target = Ret->Inputs[0];
  return Target.Kind == MedVar::Reg && TRI.isLinkRegister(Target.RegOff) &&
         Op.Inputs[0] == Target && Op.Inputs[0].RegOff == Target.RegOff &&
         Op.Inputs[0].Size == Target.Size && Op.Output.Size == Target.Size;
}

static bool writesOutsideIntegerResult(const MedOp &Op,
                                       const TargetRegInfo &TRI) {
  const MedVar &V = Op.Output;
  return V.Kind == MedVar::Reg && V.RegOff != TRI.IntReturnReg &&
         !TRI.isSubRegOf(V.RegOff, V.Size, TRI.IntReturnReg, TRI.FullRegWidth);
}

/// Resolve every returned byte to a scalar literal written on this arm. A
/// partial write may take the other bytes from an earlier local definition.
static std::optional<uint64_t>
literalResult(llvm::ArrayRef<MedOp> Ops, const MedVar &Value,
              const TargetRegInfo &TRI, unsigned Bytes,
              const MedOp *Ret = nullptr,
              llvm::function_ref<bool(const MedOp &)> IsAuxiliary = nullptr) {
  struct ByteSource {
    const MedVar *Value;
    unsigned Offset;
  };
  llvm::SmallVector<ByteSource, 8> Sources;
  for (unsigned I = 0; I < Bytes; ++I)
    Sources.push_back({&Value, I});
  for (const MedOp &Op : llvm::reverse(Ops)) {
    if (isReturnControlOp(Op, Ret, TRI))
      continue;
    if (medReadsInputsWhole(Op))
      return {};
    // A definition shared with the result bytes must always be traced.
    if (IsAuxiliary && IsAuxiliary(Op) &&
        llvm::none_of(Sources, [&](const ByteSource &S) {
          return Op.Output == *S.Value;
        }))
      continue;
    if (writesOutsideIntegerResult(Op, TRI))
      return {};
    const auto &In = Op.Inputs;
    const bool Copy = Op.Opcode == NdOp::COPY && Op.NumInputs == 1;
    const bool Slice = Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                       isScalarLiteral(In[1]) && In[0].Size >= Op.Output.Size &&
                       In[1].ConstVal <= unsigned(In[0].Size - Op.Output.Size);
    const bool Join = Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 &&
                      In[0].Size && In[1].Size &&
                      In[0].Size + In[1].Size == Op.Output.Size;
    if (!Copy && !Slice && !Join)
      return {};
    for (auto &[Source, Offset] : Sources) {
      if (!(Op.Output == *Source))
        continue;
      if (Op.Output.Size != Source->Size)
        return {};
      Source = &In[0];
      if (Slice)
        Offset += In[1].ConstVal;
      else if (Join) {
        if (Offset < In[1].Size)
          Source = &In[1];
        else
          Offset -= In[1].Size;
      }
      if (Offset >= Source->Size)
        return {};
    }
  }
  uint64_t Literal = 0;
  for (unsigned I = 0; I < Bytes; ++I) {
    const auto &[Source, Offset] = Sources[I];
    if (!isScalarLiteral(*Source) || Offset >= Source->Size || Offset >= 8)
      return {};
    Literal |= ((Source->ConstVal >> (8 * Offset)) & 0xff) << (8 * I);
  }
  return Literal;
}

/// Bits an OR cannot set from this operand. A shifted, masked replacement
/// field leaves both the upper and lower bits of the old register visible.
static uint64_t zeroBitsAtOr(const FunctionFacts &F, const MedVar &V) {
  if (V.isConst())
    return isScalarLiteral(V) ? ~V.ConstVal : 0;
  const auto Definition = [&](const MedVar &Value) -> const MedOp * {
    auto It = F.Defs.find(keyOf(Value));
    if (It == F.Defs.end() || It->second->Output.Size != Value.Size)
      return nullptr;
    return It->second;
  };
  const MedOp *Op = Definition(V);
  unsigned Shift = 0;
  if (Op && Op->Opcode == NdOp::INT_LEFT && Op->NumInputs == 2 &&
      Op->Inputs[0].Size == V.Size && isScalarLiteral(Op->Inputs[1]) &&
      Op->Inputs[1].ConstVal < V.Size * 8) {
    Shift = static_cast<unsigned>(Op->Inputs[1].ConstVal);
    Op = Definition(Op->Inputs[0]);
  }
  uint64_t Field = UINT64_MAX;
  if (Op && Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
      Op->Inputs[0].Size == V.Size && isScalarLiteral(Op->Inputs[0]))
    Field = Op->Inputs[0].ConstVal;
  else if (Op && Op->Opcode == NdOp::INT_AND && Op->NumInputs == 2)
    for (const MedVar &In : llvm::ArrayRef(Op->Inputs).take_front(2))
      if (In.Size == V.Size && isScalarLiteral(In))
        Field &= In.ConstVal;
  return ~(Field << Shift);
}

struct PhiObservation {
  const PhiNode *Phi;
  uint64_t Bits;
  const MedOp *VariableShift = nullptr;
  unsigned ShiftByte = 0;
};
using PhiObservations = llvm::SmallVector<PhiObservation, 2>;

/// Only the low input bits and, for a signed extension, the sign copied
/// into an observed high bit can distinguish two extended results.
static uint64_t observedExtensionBits(uint64_t Bits, unsigned InputBits,
                                      bool Signed) {
  const uint64_t Low = llvm::maskTrailingOnes<uint64_t>(InputBits);
  return (Bits & Low) |
         (Signed && (Bits & ~Low) ? uint64_t{1} << (InputBits - 1) : 0);
}

static std::optional<uint64_t> fixedShiftCount(const MedOp &Op) {
  if (!scalarShiftShape(Op))
    return {};
  const auto &Count = Op.Inputs[1];
  if (!isScalarLiteral(Count) || !llvm::isUIntN(8 * Count.Size, Count.ConstVal))
    return {};
  return Count.ConstVal;
}

static llvm::ArrayRef<MedOp> beforeDirectBranch(llvm::ArrayRef<MedOp> Ops) {
  if (!Ops.empty() && Ops.back().Opcode == NdOp::BRANCH &&
      Ops.back().NumInputs == 1 && Ops.back().Inputs[0].isConst())
    return Ops.drop_back();
  return Ops;
}

/// A MIPS64 word instruction may trap on a non-word input. Its check has no
/// effect here only if every incoming literal, after any common logical right
/// shift, already is a sign-extended word.
static bool provenReturnWordCheck(const FunctionFacts &F, const MedBlock &Block,
                                  const MedOp &Op, const TargetRegInfo &TRI) {
  if (!hasValidMedIntrinsicId(Op) ||
      Op.Inputs[0].ConstVal != uint64_t(Intrinsic::MIPSRequireWord) ||
      !mipsScalarMedShapeIsValid(Op, TRI.TheArch))
    return false;
  const MedVar *Value = &Op.Inputs[1];
  unsigned Shift = 0;
  if (!Value->isConst()) {
    const MedOp *Def = F.Defs.lookup(keyOf(*Value));
    if (Def && Def->Output.Size == Value->Size &&
        Def->Opcode == NdOp::INT_RIGHT) {
      const auto Count = fixedShiftCount(*Def);
      if (!Count)
        return false;
      if (*Count >= 33)
        return true; // At most 31 unsigned bits remain.
      Shift = static_cast<unsigned>(*Count);
      Value = &Def->Inputs[0];
    }
  }
  const auto IsWord = [Shift](uint64_t V) {
    return llvm::isInt<32>(static_cast<int64_t>(V >> Shift));
  };
  if (Value->isConst())
    return isScalarLiteral(*Value) && IsWord(Value->ConstVal);
  if (Value->Kind != MedVar::Reg || Value->RegOff != TRI.IntReturnReg)
    return false;
  const auto Phi = llvm::find_if(Block.Phis, [&](const PhiNode &P) {
    return P.Output == *Value && P.Output.Size == Value->Size &&
           P.Output.RegOff == Value->RegOff;
  });
  if (Phi == Block.Phis.end() ||
      !hasCompleteOrdinaryPhiInputs(Block, *Phi,
                                    {Block.Preds.begin(), Block.Preds.end()}))
    return false;
  return llvm::all_of(Phi->Args, [&](const auto &Arg) {
    const auto &[Id, In] = Arg;
    if (static_cast<unsigned>(Id) >= F.Func->Blocks.size())
      return false;
    const MedBlock &Pred = F.Func->Blocks[Id];
    if (Pred.Succs.size() != 1 || Pred.Succs.front() != Block.Id ||
        !Pred.ExceptionalSuccs.empty())
      return false;
    // The guard observes only its operand. The return-arm proof checks
    // whether the other local definitions are allowed on the selected arm.
    const auto V = literalResult(beforeDirectBranch(Pred.Ops), In, TRI, 8,
                                 nullptr, [](const MedOp &) { return true; });
    return V && IsWord(*V);
  });
}

/// Trace only bits whose *difference* guarantees a different result. Demand
/// alone is insufficient: an OR may hide a read bit, and a carry can change
/// an observed high byte even when two inputs agree in that byte.
static PhiObservations
observedReturnPhis(const FunctionFacts &F, const MedBlock &Block,
                   llvm::ArrayRef<MedOp> Ops, const MedVar &Result,
                   uint64_t Mask, const TargetRegInfo &TRI, const MedOp *Ret) {
  struct Observation {
    const MedVar *Value;
    uint64_t Bits;
  };
  ValueMap<Observation> Seen;
  PhiObservations Phis;
  auto Observe = [&](const MedVar &V, uint64_t Bits) {
    if (!Bits || V.isConst())
      return;
    auto [It, Inserted] = Seen.try_emplace(keyOf(V), Observation{&V, Bits});
    if (!Inserted && It->second.Value->Size == V.Size)
      It->second.Bits |= Bits;
  };
  Observe(Result, Mask);
  for (const MedOp &Op : llvm::reverse(Ops)) {
    if (isReturnControlOp(Op, Ret, TRI) ||
        (Op.Opcode == NdOp::INTRINSIC &&
         provenReturnWordCheck(F, Block, Op, TRI)))
      continue;
    if (medReadsInputsWhole(Op) || writesOutsideIntegerResult(Op, TRI))
      return {};
    const auto It = Seen.find(keyOf(Op.Output));
    if (It == Seen.end())
      continue;
    const uint64_t Bits = It->second.Bits;
    if (Op.Output.Size != It->second.Value->Size || Op.Output.Size > 8)
      return {};
    Seen.erase(It);
    if (Op.Opcode == NdOp::COPY) {
      if (Op.NumInputs == 1 && Op.Inputs[0].Size == Op.Output.Size)
        Observe(Op.Inputs[0], Bits);
      continue;
    }
    if (Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::INT_SEXT) {
      if (Op.NumInputs == 1 && Op.Inputs[0].Size &&
          Op.Inputs[0].Size <= Op.Output.Size)
        Observe(Op.Inputs[0],
                observedExtensionBits(Bits, 8 * Op.Inputs[0].Size,
                                      Op.Opcode == NdOp::INT_SEXT));
      continue;
    }
    if (Op.NumInputs != 2)
      continue;
    const MedVar &A = Op.Inputs[0], &B = Op.Inputs[1];
    switch (Op.Opcode) {
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR: {
      const auto Count = fixedShiftCount(Op);
      if (!Count) {
        // A varying amount needs the value and count on each actual edge.
        // Defer comparing them until the complete common block is checked.
        if (!B.isConst() && scalarShiftShape(Op)) {
          const MedVar *Input = &A;
          unsigned Byte = 0;
          const MedOp *Slice = F.Defs.lookup(keyOf(A));
          if (Slice && Slice->Opcode == NdOp::SUBBYTES &&
              Slice->NumInputs == 2 && Slice->Output.Size == A.Size &&
              (A.Kind != MedVar::Reg || A.RegOff == Slice->Output.RegOff) &&
              Slice->Inputs[0].Size <= 8 && Slice->Inputs[0].Size >= A.Size &&
              isScalarLiteral(Slice->Inputs[1]) &&
              Slice->Inputs[1].ConstVal <=
                  unsigned(Slice->Inputs[0].Size - A.Size)) {
            Input = &Slice->Inputs[0];
            Byte = Slice->Inputs[1].ConstVal;
          }
          const auto At = F.Phis.find(keyOf(*Input));
          if (At != F.Phis.end() && At->second.Block == &Block &&
              Input->Kind == MedVar::Reg &&
              At->second.Phi->Output.Size == Input->Size &&
              At->second.Phi->Output.RegOff == Input->RegOff)
            Phis.push_back({At->second.Phi, Bits, &Op, Byte});
        }
        break;
      }
      const unsigned Width = 8 * A.Size;
      if (Op.Opcode == NdOp::INT_LEFT) {
        if (*Count < Width)
          Observe(A, Bits >> *Count);
      } else if (*Count < Width || Op.Opcode == NdOp::INT_ASHR) {
        // An oversized arithmetic shift copies the sign into every bit.
        const unsigned Shift = std::min<uint64_t>(*Count, Width - 1);
        Observe(A, observedExtensionBits(Bits, Width - Shift,
                                         Op.Opcode == NdOp::INT_ASHR)
                       << Shift);
      }
      break;
    }
    case NdOp::SUBBYTES:
      if (isScalarLiteral(B) && A.Size <= 8 && A.Size >= Op.Output.Size &&
          B.ConstVal <= static_cast<unsigned>(A.Size - Op.Output.Size))
        Observe(A, Bits << (8 * B.ConstVal));
      break;
    case NdOp::CONCAT:
      if (A.Size && B.Size && A.Size + B.Size == Op.Output.Size) {
        Observe(A, Bits >> (8 * B.Size));
        Observe(B, Bits & llvm::maskTrailingOnes<uint64_t>(8 * B.Size));
      }
      break;
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      if (A.Size != Op.Output.Size || B.Size != A.Size)
        break;
      for (unsigned I = 0; I < 2; ++I) {
        const MedVar &Input = Op.Inputs[I], &Other = Op.Inputs[1 - I];
        if (Op.Opcode == NdOp::INT_OR)
          Observe(Input, Bits & zeroBitsAtOr(F, Other));
        else if (isScalarLiteral(Other)) {
          // Fixed XOR preserves each differing bit. A fixed addend or
          // subtrahend preserves differences modulo a power of two.
          uint64_t Kept = Bits;
          if (Op.Opcode == NdOp::INT_AND)
            Kept &= Other.ConstVal;
          else if (Op.Opcode != NdOp::INT_XOR)
            Kept &= ~(Bits + 1);
          Observe(Input, Kept);
        }
      }
      break;
    default:
      break;
    }
  }
  for (const PhiNode &Phi : Block.Phis) {
    if (Phi.ExceptionalEntry || Phi.Output.Kind != MedVar::Reg)
      continue;
    const auto It = Seen.find(keyOf(Phi.Output));
    if (It != Seen.end() && It->second.Value->Size == Phi.Output.Size &&
        It->second.Value->RegOff == Phi.Output.RegOff)
      Phis.push_back({&Phi, It->second.Bits});
  }
  return Phis;
}

/// Literals compared before a common computation must undergo that same
/// computation. Distinct constants entering different overwrites prove nothing.
struct ReturnLiteral {
  std::pair<const PhiNode *, uint64_t> Observation;
  uint64_t Bits;
};

/// Project a scalar count through masks, views and ordinary PHIs. Counts at
/// or above the operand width have one common result for each shift opcode.
struct ReturnShiftCounts {
  const FunctionFacts &F;
  const TargetRegInfo &TRI;
  const MedBlock &Join;
  int Predecessor;
  unsigned Width;
  uint64_t InRange = 0;
  bool Oversized = false;
  unsigned Work = limits::pipeline::kPipelineReturnShiftCountWork;
  llvm::SmallPtrSet<const MedOp *, 8> Definitions;

  void add(uint64_t N) {
    if (N < Width)
      InRange |= uint64_t{1} << N;
    else
      Oversized = true;
  }

  bool collect(const MedVar &V, uint64_t Mask,
               const MedBlock *Incoming = nullptr) {
    if (!Work || !V.Size || V.Size > 8)
      return false;
    --Work;
    Mask &= llvm::maskTrailingOnes<uint64_t>(V.Size * 8);
    if (V.isConst()) {
      if (!isScalarLiteral(V) || !llvm::isUIntN(V.Size * 8, V.ConstVal))
        return false;
      add(V.ConstVal & Mask);
      return true;
    }
    if (const auto At = F.Phis.find(keyOf(V)); At != F.Phis.end()) {
      const auto &[Phi, Owner] = At->second;
      if (Incoming || Phi->Output.Size != V.Size ||
          (V.Kind == MedVar::Reg && Phi->Output.RegOff != V.RegOff) ||
          Phi->Args.size() > Work || !Owner->ExceptionalPreds.empty() ||
          !hasCompleteOrdinaryPhiInputs(
              *Owner, *Phi, {Owner->Preds.begin(), Owner->Preds.end()}))
        return false;
      for (const auto &[Id, In] : Phi->Args) {
        if (Owner == &Join && Id != Predecessor)
          continue;
        if (static_cast<unsigned>(Id) >= F.Func->Blocks.size())
          return false;
        const MedBlock &Pred = F.Func->Blocks[Id];
        const MedVar *Edge = &In;
        // Constant propagation can replace a PHI input while retaining
        // the physical count write on that edge. Account for the write
        // only when its scalar and register view agree with this PHI.
        if (Owner == &Join && Phi->Output.Kind == MedVar::Reg &&
            isScalarLiteral(In)) {
          for (const MedOp &Op : llvm::reverse(Pred.Ops)) {
            if (Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != V.RegOff ||
                Op.Output.Size != V.Size)
              continue;
            if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
                !isScalarLiteral(Op.Inputs[0]) ||
                Op.Inputs[0].Size != In.Size ||
                Op.Inputs[0].ConstVal != In.ConstVal)
              return false;
            Edge = &Op.Output;
            break;
          }
        }
        if (!collect(*Edge, Mask, &Pred))
          return false;
      }
      return true;
    }
    const MedOp *Def = F.Defs.lookup(keyOf(V));
    if (V.Kind == MedVar::Param ||
        (V.Kind == MedVar::Reg && V.SSAVer == 0 &&
         (!Def || (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
                   Def->Inputs[0] == V && Def->Inputs[0].Size == V.Size)))) {
      // Sparse masks exclude counts even inside the numeric min/max range.
      for (unsigned N = 0; N < Width; ++N)
        if ((N & Mask) == N)
          add(N);
      Oversized |= Mask >= Width;
      return true;
    }
    if (!Def || Def->Output.Size != V.Size || medReadsInputsWhole(*Def) ||
        (V.Kind == MedVar::Reg && Def->Output.RegOff != V.RegOff) ||
        (Incoming && !llvm::any_of(Incoming->Ops, [Def](const MedOp &Op) {
           return &Op == Def;
         })))
      return false;
    const auto &A = Def->Inputs[0];
    if (Incoming && V.Kind == MedVar::Reg) {
      const auto [Reg, Bytes] = TRI.findWideReg(V.RegOff, V.Size);
      if (TRI.isReturnControlReg(Reg) ||
          TRI.isPlatformRegister(Reg, F.Format) ||
          TRI.callPreservedPrefixSize(Reg, Bytes, F.Format))
        return false;
    }
    Definitions.insert(Def);
    if (Def->NumInputs == 1 &&
        ((Def->Opcode == NdOp::COPY && A.Size == V.Size) ||
         (Def->Opcode == NdOp::INT_ZEXT && A.Size <= V.Size)))
      return collect(A, Mask, Incoming);
    if (Def->NumInputs != 2)
      return false;
    const auto &B = Def->Inputs[1];
    if (Def->Opcode == NdOp::SUBBYTES && A.Size >= V.Size &&
        isScalarLiteral(B) && B.ConstVal == 0)
      return collect(A, Mask, Incoming);
    if (Def->Opcode != NdOp::INT_AND)
      return false;
    const MedVar &Literal = A.isConst() ? A : B, &Input = A.isConst() ? B : A;
    if (!isScalarLiteral(Literal) || Literal.Size != V.Size || !Input.Size ||
        Input.Size > V.Size || !llvm::isUIntN(V.Size * 8, Literal.ConstVal))
      return false;
    const uint64_t Kept = Mask & Literal.ConstVal;
    if (Kept & ~llvm::maskTrailingOnes<uint64_t>(Input.Size * 8))
      return false;
    return collect(Input, Kept, Incoming);
  }
};

struct ShiftedReturn {
  const MedOp *Shift;
  uint64_t Mask;
  llvm::SmallVector<uint64_t, 4> Values;
};

struct LiteralArms {
  llvm::SmallDenseMap<int, llvm::SmallVector<ReturnLiteral, 1>, 4> Literals;
  llvm::SmallDenseMap<int, llvm::SmallVector<ShiftedReturn, 1>, 2> Shifts;
};

using ReturnPhiInputs = llvm::SmallDenseMap<int, const MedVar *, 4>;

static void collectShiftedReturns(const FunctionFacts &F, const MedBlock &Join,
                                  const PhiObservation &Observation,
                                  const TargetRegInfo &TRI, int ViewOffset,
                                  const ReturnPhiInputs *Full,
                                  LiteralArms &Arms) {
  const auto &[Phi, Mask, Shift, ShiftByte] = Observation;
  if (!hasCompleteOrdinaryPhiInputs(Join, *Phi,
                                    {Join.Preds.begin(), Join.Preds.end()}))
    return;
  const unsigned Width = 8 * Shift->Output.Size;
  for (const auto &[Id, In] : Phi->Args) {
    if (static_cast<unsigned>(Id) >= F.Func->Blocks.size())
      continue;
    const MedBlock &Pred = F.Func->Blocks[Id];
    if (Pred.Succs.size() != 1 || Pred.Succs.front() != Join.Id ||
        !Pred.ExceptionalSuccs.empty() || !Pred.ExceptionalPreds.empty())
      continue;
    ReturnShiftCounts Counts{F, TRI, Join, Id, Width};
    if (!Counts.collect(Shift->Inputs[1], UINT64_MAX))
      continue;
    const auto Ops = beforeDirectBranch(Pred.Ops);
    const auto IsCount = [&](const MedOp &Op) {
      return Counts.Definitions.contains(&Op);
    };
    const auto V =
        literalResult(Ops, In, TRI, Phi->Output.Size, nullptr, IsCount);
    if (!V)
      continue;
    if (Full) {
      const MedVar *Parent = Full->lookup(Id);
      if (!Parent)
        continue;
      const auto Word =
          literalResult(Ops, *Parent, TRI, TRI.FullRegWidth, nullptr, IsCount);
      if (!Word ||
          *V != ((*Word >> (8 * ViewOffset)) &
                 llvm::maskTrailingOnes<uint64_t>(8 * Phi->Output.Size)))
        continue;
    }
    const uint64_t Value =
        (*V >> (8 * ShiftByte)) & llvm::maskTrailingOnes<uint64_t>(Width);
    auto &Result = Arms.Shifts[Id].emplace_back(ShiftedReturn{Shift, Mask, {}});
    const auto Add = [&](unsigned N) {
      Result.Values.push_back(
          return_contract::shiftedBits(Shift->Opcode, Width, Value, N) & Mask);
    };
    for (uint64_t Set = Counts.InRange; Set; Set &= Set - 1)
      Add(llvm::countr_zero(Set));
    if (Counts.Oversized)
      Add(Width);
    llvm::sort(Result.Values);
    Result.Values.erase(std::unique(Result.Values.begin(), Result.Values.end()),
                        Result.Values.end());
  }
}

/// A shared SSA name for the count can itself select different values on
/// the two arms. Disjoint observed results are evidence even in that case.
static bool selectsShiftedReturns(const LiteralArms &Arms, int Left,
                                  int Right) {
  const auto A = Arms.Shifts.find(Left), B = Arms.Shifts.find(Right);
  if (A == Arms.Shifts.end() || B == Arms.Shifts.end())
    return false;
  for (const auto &L : A->second)
    for (const auto &R : B->second)
      if (L.Shift == R.Shift && L.Mask == R.Mask &&
          llvm::none_of(L.Values, [&](uint64_t V) {
            return llvm::binary_search(R.Values, V);
          }))
        return true;
  return false;
}

static LiteralArms literalReturnArms(const FunctionFacts &F,
                                     const TargetRegInfo &TRI, unsigned Bytes) {
  const MedFunc &Func = *F.Func;
  LiteralArms Arms;
  struct IncomingResult {
    const MedBlock *Block;
    const MedVar *Result;
    uint64_t Mask;
    const PhiNode *CommonComputation;
    const MedVar *Whole = nullptr;
    unsigned ByteOffset = 0;
    /// The join that begins Block, followed for its arms alone.
    const PhiNode *Join = nullptr;
  };
  llvm::SmallVector<IncomingResult, 8> Pending;
  for (const auto &Site : F.Returns)
    if (Site.Value && Site.Block->Succs.empty() &&
        Site.Block->ExceptionalSuccs.empty() &&
        Site.Block->Ops.back().Opcode == NdOp::RETURN)
      Pending.push_back({Site.Block, Site.Value,
                         llvm::maskTrailingOnes<uint64_t>(8 * Bytes), nullptr});

  // Every predecessor followed here has one successor leading to a return,
  // or begins the join whose value it hands on: a block with another way out
  // holds that value on this one too, so the choice the join makes is
  // observable where this way returns it (`if (c) v += 7;` before a shared
  // return).  Chains through such joins can cycle, so each is followed once.
  llvm::SmallPtrSet<const PhiNode *, 4> Joins;
  while (!Pending.empty()) {
    const auto [Block, Result, Mask, Common, Whole, ByteOffset, Join] =
        Pending.pop_back_val();
    const unsigned Needed =
        Whole ? Result->Size
              : std::max(Bytes, (unsigned(llvm::Log2_64(Mask)) / 8 + 1));
    if (Result->Size < Needed || !Block->ExceptionalPreds.empty())
      continue;
    llvm::ArrayRef<MedOp> Ops(Block->Ops);
    const MedOp *Ret = nullptr;
    if (!Ops.empty() && Ops.back().Opcode == NdOp::RETURN) {
      Ret = &Ops.back();
      Ops = Ops.drop_back();
    } else
      Ops = beforeDirectBranch(Ops);
    const auto Follow = [&](int Id, const MedVar &Incoming, uint64_t Bits,
                            const PhiNode *Computation, const MedVar *Parent,
                            unsigned Offset) {
      if (static_cast<unsigned>(Id) >= Func.Blocks.size())
        return;
      const MedBlock &Pred = Func.Blocks[Id];
      if (!Pred.ExceptionalSuccs.empty())
        return;
      if (Pred.Succs.size() == 1 && Pred.Succs.front() == Block->Id) {
        Pending.push_back(
            {&Pred, &Incoming, Bits, Computation, Parent, Offset});
        return;
      }
      if (Parent || !llvm::is_contained(Pred.Succs, Block->Id))
        return;
      for (const PhiNode &Phi : Pred.Phis)
        if (!Phi.ExceptionalEntry && Phi.Output == Incoming &&
            Phi.Output.Size == Incoming.Size &&
            Phi.Output.RegOff == Incoming.RegOff && Joins.insert(&Phi).second)
          Pending.push_back(
              {&Pred, &Incoming, Bits, Computation, nullptr, 0, &Phi});
    };
    if (Join) {
      for (const auto &[Id, In] : Join->Args)
        Follow(Id, In, Mask, Common, nullptr, 0);
      continue;
    }
    if (Block->Phis.empty()) {
      if (const auto V = literalResult(Ops, *Result, TRI, Needed, Ret)) {
        if (Whole) {
          // A narrow SSA name may have its own PHI. Its actual input and
          // the complete carrier must describe the same bytes on this edge.
          const auto Word =
              literalResult(Ops, *Whole, TRI, TRI.FullRegWidth, Ret);
          if (!Word || *V != ((*Word >> (8 * ByteOffset)) &
                              llvm::maskTrailingOnes<uint64_t>(8 * Needed)))
            continue;
        }
        Arms.Literals[Block->Id].push_back({{Common, Mask}, *V & Mask});
      } else if (Block->Preds.size() == 1 &&
                 llvm::all_of(Ops, [&](const MedOp &Op) {
                   return isReturnControlOp(Op, Ret, TRI);
                 }))
        Follow(Block->Preds.front(), *Result, Mask, Common, Whole, ByteOffset);
      continue;
    }
    if (Whole)
      continue;
    // Index the full carrier only when an observed subregister needs it.
    std::optional<ReturnPhiInputs> FullInputs;
    const auto CompleteInputs = [&]() -> const ReturnPhiInputs & {
      if (!FullInputs) {
        FullInputs.emplace();
        for (const PhiNode &Parent : Block->Phis)
          if (!Parent.ExceptionalEntry && Parent.Output.Kind == MedVar::Reg &&
              Parent.Output.RegOff == TRI.IntReturnReg &&
              Parent.Output.Size == TRI.FullRegWidth &&
              hasCompleteOrdinaryPhiInputs(
                  *Block, Parent, {Block->Preds.begin(), Block->Preds.end()}))
            for (const auto &[Id, In] : Parent.Args)
              if (In.Size == TRI.FullRegWidth)
                FullInputs->try_emplace(Id, &In);
      }
      return *FullInputs;
    };
    for (const auto &Observation :
         observedReturnPhis(F, *Block, Ops, *Result, Mask, TRI, Ret)) {
      const auto &[Phi, Bits, Shift, ShiftByte] = Observation;
      const MedVar &Out = Phi->Output;
      if (!Shift && Out.RegOff == TRI.IntReturnReg && Out.Size >= Bytes) {
        for (const auto &[Id, In] : Phi->Args)
          Follow(Id, In, Bits, Out == *Result ? Common : Phi, nullptr, 0);
        continue;
      }
      const bool IsFull =
          Out.RegOff == TRI.IntReturnReg && Out.Size == TRI.FullRegWidth;
      const int Offset =
          IsFull ? 0
                 : TRI.subRegByteOffset(Out.RegOff, Out.Size, TRI.IntReturnReg,
                                        TRI.FullRegWidth);
      if (Offset < 0 || !Out.Size || Offset + Out.Size > TRI.FullRegWidth)
        continue;
      if (Shift) {
        collectShiftedReturns(F, *Block, Observation, TRI, Offset,
                              IsFull ? nullptr : &CompleteInputs(), Arms);
        continue;
      }
      const auto &Parents = CompleteInputs();
      for (const auto &[Id, In] : Phi->Args)
        if (const MedVar *Parent = Parents.lookup(Id);
            Parent && In.Size == Out.Size)
          Follow(Id, In, Bits, Phi, Parent, Offset);
    }
  }
  return Arms;
}

/// A choice between two such arms has an observable result. An indirect
/// branch's CFG may retain labels for display or trapping, so only count
/// successors that the published table binds to this very branch.
static bool selectsLiteralReturns(const FunctionFacts &F,
                                  const TargetRegInfo &TRI) {
  const MedFunc &Func = *F.Func;
  const unsigned Bytes =
      Func.ReturnType ? Func.ReturnType->Size : TRI.FullRegWidth;
  if (Func.AnalysisOnly || !Bytes || Bytes > sizeof(uint64_t))
    return false;
  const auto Arms = literalReturnArms(F, TRI, Bytes);
  const bool HasShiftAndJoin = F.HasScalarShift && !F.Phis.empty();
  if (Arms.Literals.size() < 2 && Arms.Shifts.size() < 2 && !HasShiftAndJoin)
    return false;
  llvm::DenseSet<std::pair<va_t, va_t>> TableEdges;
  for (const JumpTable &Table : Func.JumpTables)
    if (Table.IndexDomainAuthenticated && !Table.AnalysisOnly &&
        !Table.MutatedUnsafe &&
        !Func.UnsafeIndirectBranchAddresses.count(Table.InsnAddr))
      for (va_t Target : Table.Targets)
        TableEdges.insert({Table.InsnAddr, Target});
  // Kept labels and exceptional continuations can be disconnected from
  // ordinary execution. Follow the published edges from the entry.
  llvm::SmallBitVector Visited(Func.Blocks.size());
  llvm::SmallVector<unsigned, 16> Pending{0};
  const auto Dynamic = [](const MedVar &V) {
    return !V.isConst() && V.Kind != MedVar::Unspecified;
  };
  Visited.set(0);
  while (!Pending.empty()) {
    const MedBlock &Block = Func.Blocks[Pending.pop_back_val()];
    if (Block.Succs.empty())
      continue;
    const MedOp *Branch = Block.Ops.empty() ? nullptr : &Block.Ops.back();
    const bool Indirect = Branch && Branch->Opcode == NdOp::INDIR_BR;
    const bool Choice = Branch && Branch->Opcode == NdOp::COND_BR &&
                        Branch->NumInputs == 2 && Dynamic(Branch->Inputs[1]);
    if (Indirect && (Branch->NumInputs != 1 || !Dynamic(Branch->Inputs[0])))
      continue;
    if (Block.Succs.size() > 1 && !Choice && !Indirect)
      continue;
    if (Choice && Block.Succs.size() == 2 && !Arms.Shifts.empty() &&
        selectsShiftedReturns(Arms, Block.Succs[0], Block.Succs[1]))
      return true;
    llvm::SmallDenseMap<std::pair<const PhiNode *, uint64_t>, uint64_t, 4>
        First;
    for (int Succ : Block.Succs) {
      if (static_cast<unsigned>(Succ) >= Func.Blocks.size())
        continue;
      const MedBlock &Next = Func.Blocks[Succ];
      if (Indirect && !TableEdges.contains({Branch->Addr, Next.StartAddr}))
        continue;
      if (!Visited.test(Succ)) {
        Visited.set(Succ);
        Pending.push_back(Succ);
      }
      const auto It = Arms.Literals.find(Succ);
      if (It == Arms.Literals.end())
        continue;
      for (const auto &[Observation, Bits] : It->second)
        if (const auto Prior = First.find(Observation);
            Prior != First.end() && Prior->second != Bits)
          return true;
      for (const auto &[Observation, Bits] : It->second)
        First.try_emplace(Observation, Bits);
    }
  }
  if (!HasShiftAndJoin)
    return false;
  unsigned Work = limits::ir::kMedShiftedReturnPathWork;
  for (const auto &Site : F.Returns)
    if (Site.Value && Site.Value->Size >= Bytes && Site.Block->Succs.empty() &&
        Site.Block->ExceptionalSuccs.empty() && Visited.test(Site.Block->Id) &&
        return_contract::selectsShiftedReturnAcrossJoins(
            Func, *Site.Block, *Site.Value, TRI, F.Format, Bytes, F.Defs,
            F.Phis, Visited, Work))
      return true;
  return false;
}

/// A return edge guarded by (status & mask) != 0 can use a result whose
/// other definitions are scratch. Pair the two PHIs by predecessor: on one
/// edge the status literal fails the test; on the other, the very same bit
/// selects a replacement for the scratch value. SSA keeps the pair together
/// even across an intervening call or a loop. Refine only this use of it.
static const MedVar *guardedReturnInput(const FunctionFacts &F,
                                        const FunctionFacts::Join &Exit,
                                        int From, const MedVar &Arm,
                                        bool RequireAvailable) {
  const auto &Func = *F.Func;
  if (Arm.Kind != MedVar::Reg || (Arm.Size != 4 && Arm.Size != 8) ||
      Exit.Phi->Args.size() != 2 || !Func.CompleteLiftCoverage ||
      Func.SkippedSSA || Func.AnalysisOnly ||
      static_cast<unsigned>(From) >= Func.Blocks.size())
    return nullptr;
  const auto &Guard = Func.Blocks[From];
  if (Guard.Id != From || Guard.Succs.size() != 2 || Guard.Ops.empty() ||
      Guard.isRuntimeEntry() || !Guard.ExceptionalSuccs.empty())
    return nullptr;
  const auto &Branch = Guard.Ops.back();
  const int Other = Guard.Succs.front() == Exit.Block->Id ? Guard.Succs.back()
                                                          : Guard.Succs.front();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
      !Branch.Inputs[0].isConst() ||
      Branch.Inputs[0].ConstVal != Exit.Block->StartAddr ||
      !llvm::is_contained(Guard.Succs, Exit.Block->Id) ||
      static_cast<unsigned>(Other) >= Func.Blocks.size() ||
      Func.Blocks[Other].StartAddr == Exit.Block->StartAddr)
    return nullptr;

  const auto Same = [](const MedVar &A, const MedVar &B) {
    return A == B && A.Size == B.Size &&
           (A.Kind != MedVar::Reg || A.RegOff == B.RegOff);
  };
  const auto Def = [&](const MedVar &V, NdOp Opcode, unsigned N) {
    const auto *D = V.isConst() ? nullptr : F.Defs.lookup(keyOf(V));
    return D && D->Opcode == Opcode && D->NumInputs == N && Same(D->Output, V)
               ? D
               : nullptr;
  };
  // A word write can supply two distinct low-word views of its zero
  // extension (one for flags, the other for the status PHI).
  const auto Word = [&](const MedVar &V) -> const MedVar & {
    const auto *Low = Def(V, NdOp::SUBBYTES, 2);
    if (Low && isScalarLiteral(Low->Inputs[1]) && !Low->Inputs[1].ConstVal &&
        Low->Inputs[0].Size > V.Size)
      if (const auto *Wide = Def(Low->Inputs[0], NdOp::INT_ZEXT, 1);
          Wide && Wide->Inputs[0].Size == V.Size)
        return Wide->Inputs[0];
    return V;
  };
  const auto Unequal = [&](const MedVar &V) -> const MedOp * {
    if (V.Size != 1)
      return nullptr;
    const auto *Not = Def(V, NdOp::BOOL_NOT, 1);
    const auto *Test = Not ? Def(Not->Inputs[0], NdOp::INT_EQUAL, 2)
                           : Def(V, NdOp::INT_NOTEQUAL, 2);
    if (!Test || Test->Output.Size != 1 || !isScalarLiteral(Test->Inputs[1]) ||
        Test->Inputs[0].Size != Arm.Size || Test->Inputs[1].Size != Arm.Size)
      return nullptr;
    return Test;
  };
  const auto *Test = Unequal(Branch.Inputs[1]);
  if (!Test)
    return nullptr;
  // (status | C) != C tests exactly the bits of status outside C. An
  // unrelated compare literal does not establish the same predicate.
  const auto &Checked = Word(Test->Inputs[0]);
  const auto *Mask = Def(Checked, NdOp::INT_AND, 2);
  if (!Mask)
    Mask = Def(Checked, NdOp::INT_OR, 2);
  if (!Mask || Mask->Inputs[0].Kind != MedVar::Reg ||
      !isScalarLiteral(Mask->Inputs[1]) || Mask->Inputs[1].Size != Arm.Size ||
      !llvm::isUIntN(8 * Arm.Size, Mask->Inputs[1].ConstVal))
    return nullptr;
  const bool Or = Mask->Opcode == NdOp::INT_OR;
  const uint64_t Bits = Mask->Inputs[1].ConstVal;
  if (Test->Inputs[1].ConstVal != (Or ? Bits : 0))
    return nullptr;
  const uint64_t Tested = Or ? ~Bits : Bits;
  const auto Result = F.Phis.find(keyOf(Arm));
  const auto Status = F.Phis.find(keyOf(Mask->Inputs[0]));
  if (Result == F.Phis.end() || Status == F.Phis.end() ||
      Result->second.Block != Status->second.Block ||
      Result->second.Block == Exit.Block ||
      !Same(Result->second.Phi->Output, Arm) ||
      !Same(Status->second.Phi->Output, Mask->Inputs[0]) ||
      Mask->Inputs[0].Size != Arm.Size)
    return nullptr;
  const auto Complete = [](const FunctionFacts::Join &J) {
    const auto &B = *J.Block;
    return B.Preds.size() == 2 && !B.isRuntimeEntry() &&
           hasCompleteOrdinaryPhiInputs(B, *J.Phi,
                                        {B.Preds.begin(), B.Preds.end()});
  };
  if (!Complete(Exit) || !Complete(Result->second) || !Complete(Status->second))
    return nullptr;

  const auto &Tags = Status->second.Phi->Args;
  const auto &Values = Result->second.Phi->Args;
  const unsigned Skip = Tags.front().second.isConst() ? 0 : 1;
  const auto &[Pred, Tag] = Tags[1 - Skip];
  const auto &Literal = Tags[Skip].second;
  if (!isScalarLiteral(Literal) ||
      !llvm::isUIntN(8 * Arm.Size, Literal.ConstVal) ||
      (Literal.ConstVal & Tested))
    return nullptr;
  const auto &Value = Values.front().first == Pred ? Values.front().second
                                                   : Values.back().second;
  const auto *Select = Def(Value, NdOp::SELECT, 3);
  if (!Select || Select->Inputs[1].Size != Arm.Size ||
      Select->Inputs[2].Size != Arm.Size)
    return nullptr;
  const auto *Condition = Unequal(Select->Inputs[0]);
  const auto &Input = Word(Tag);
  if (!Condition || Condition->Inputs[1].ConstVal ||
      !Same(Word(Condition->Inputs[0]), Input))
    return nullptr;
  const auto *Bit = Def(Input, NdOp::INT_AND, 2);
  if (!Bit || Bit->Inputs[0].Size != Arm.Size || Bit->Inputs[0].isConst() ||
      Bit->Inputs[0].Kind == MedVar::Unspecified ||
      !isScalarLiteral(Bit->Inputs[1]) || Bit->Inputs[1].Size != Arm.Size ||
      !llvm::isUIntN(8 * Arm.Size, Bit->Inputs[1].ConstVal) ||
      !llvm::isPowerOf2_64(Bit->Inputs[1].ConstVal) ||
      !(Bit->Inputs[1].ConstVal & Tested))
    return nullptr;

  const MedVar &Chosen = Select->Inputs[1];
  if (!RequireAvailable || isScalarLiteral(Chosen) ||
      Chosen.Kind == MedVar::Param)
    return &Chosen;
  // Equality on this path alone does not make a value defined on just the
  // SELECT arm dominate the guard. An incoming argument or the exact value
  // an existing ordinary PHI takes on this same edge is available there.
  if (Chosen.Kind != MedVar::Reg)
    return nullptr;
  const auto Definition = F.Phis.find(keyOf(Chosen));
  if (!Chosen.SSAVer && Definition == F.Phis.end() &&
      llvm::any_of(Func.Params, [&](const MedVar &P) {
        return P.RegOff == Chosen.RegOff && P.Size >= Chosen.Size;
      })) {
    const auto *Seed = Def(Chosen, NdOp::COPY, 1);
    if (Seed && Same(Seed->Inputs[0], Chosen))
      return &Chosen;
  }
  for (const auto &Peer : Exit.Block->Phis)
    if (Peer.Args.size() == 2 &&
        llvm::any_of(Peer.Args,
                     [&](const auto &A) {
                       return A.first == From && Same(A.second, Chosen);
                     }) &&
        Complete({&Peer, Exit.Block}))
      return &Chosen;
  // A dead peer PHI may already have been dropped. A loop header PHI
  // still dominates this use if both incoming arms of the status join
  // can only be entered from that header. The status itself is live at
  // the guard, so we need not walk the path from the join to the guard.
  if (Definition == F.Phis.end() ||
      !Same(Definition->second.Phi->Output, Chosen) ||
      !Complete(Definition->second))
    return nullptr;
  const auto &Header = *Definition->second.Block;
  const auto &Join = *Status->second.Block;
  if (&Header == &Join || Header.Succs.size() != 2 ||
      !Header.ExceptionalSuccs.empty() || Header.isFunctionEntry(Func.Entry) ||
      Join.isFunctionEntry(Func.Entry))
    return nullptr;
  for (int Id : Join.Preds) {
    if (static_cast<unsigned>(Id) >= Func.Blocks.size() ||
        !llvm::is_contained(Header.Succs, Id))
      return nullptr;
    const auto &Path = Func.Blocks[Id];
    if (Path.isRuntimeEntry() || Path.isFunctionEntry(Func.Entry) ||
        Path.Preds.size() != 1 || Path.Preds.front() != Header.Id)
      return nullptr;
  }
  return &Chosen;
}

/// Project just the returned PHI operand. The scratch register can be live
/// around a loop or read elsewhere, where its original value must survive.
static void refineGuardedReturnInputs(const FunctionFacts &F) {
  if (!F.Func->UnsafeIndirectBranchAddresses.empty())
    return;
  for (const auto &Site : F.Returns) {
    if (!Site.Value || Site.Origin != ReturnRegister::Origin::Definition ||
        Site.Block->Preds.size() != 2 || Site.Block->Phis.empty() ||
        !Site.Block->Succs.empty() || !Site.Block->ExceptionalSuccs.empty())
      continue;
    const MedVar *Value = Site.Value;
    if (const auto *Op = F.Defs.lookup(keyOf(*Value));
        Op && Op->NumInputs == 1 &&
        (Op->Opcode == NdOp::COPY || Op->Opcode == NdOp::INT_ZEXT))
      Value = &Op->Inputs[0];
    const auto At = F.Phis.find(keyOf(*Value));
    if (At == F.Phis.end() || At->second.Block != Site.Block)
      continue;
    auto &Phi = Site.Block->Phis[At->second.Phi - Site.Block->Phis.data()];
    for (auto &[From, Arm] : Phi.Args)
      if (const auto *Input = guardedReturnInput(F, At->second, From, Arm,
                                                 /*RequireAvailable=*/true))
        Arm = *Input;
  }
}

class ReturnContracts {
public:
  ReturnContracts(const BinaryImage &Img, PipelineResult &Result,
                  const DebugContext *Dbg,
                  MedByteDemand *OmittedBodyDemand = nullptr,
                  MedStackProjection Projection = MedStackProjection::Machine)
      : Img(Img), Result(Result), Dbg(Dbg), TRI(getTargetRegInfo(Img.Arch)) {
    // The runtime calls each termination handler the exception directory
    // names as a PTERMINATION_HANDLER, which returns nothing, and so does
    // the code that calls it on leaving its range.  It calls each filter
    // the directory names as a PEXCEPTION_FILTER and reads the LONG it
    // returns to choose whether the `__except` arm runs.
    for (const ExceptionFunction &EH : Img.ExceptionMetadata.Functions)
      if (EH.SEH) {
        for (const SEHScopeRecord &Scope : EH.SEH->Scopes)
          if (Scope.Kind == SEHScopeKind::Finally && Scope.FilterOrFinallyVA)
            TerminationHandlers.insert(Scope.FilterOrFinallyVA);
          else if (Scope.Kind == SEHScopeKind::Filter &&
                   Scope.FilterOrFinallyVA)
            ExceptionFilters.insert(Scope.FilterOrFinallyVA);
      }
    // A Microsoft C++ unwind funclet the runtime calls on unwinding a state
    // returns nothing it reads; a catch funclet returns its continuation.
    for (const ExceptionFunction &EH : Img.ExceptionMetadata.Functions)
      if (EH.Cxx)
        for (const CxxUnwindAction &Action : EH.Cxx->UnwindMap)
          if (Action.Kind == CxxUnwindAction::ActionKind::Direct &&
              Action.ActionVA)
            CxxUnwindFunclets.insert(Action.ActionVA);
    // One answer for each entry: the first function at it.
    for (size_t I = 0; I < Result.MedFuncs.size(); ++I) {
      const MedFunc &Func = Result.MedFuncs[I];
      if (!IndexOf.try_emplace(Func.Entry, States.size()).second)
        continue;
      State &S = States.emplace_back();
      S.Func = &Func;
      S.Function = I;
      S.Declared = declaredNoValue(Func, S.NameOnly);
      S.Settles = !S.Declared && settles(Func);
      S.IntegerResult = returnsInIntegerRegister(Func);
      if (S.Declared)
        Declared.emplace(Func.Entry, *S.Declared);
      if (!Func.Name.empty())
        Names.emplace(Func.Entry, Func.Name);
    }
    // Each function's facts read that function alone.
    const std::map<va_t, va_t> &ArgumentSources = Result.callArgumentSources();
    parallelForEach(States.size(), [&](auto Claim, size_t Total) {
      for (size_t I; (I = Claim()) < Total;)
        States[I].Facts =
            collectFacts(Result.MedFuncs[States[I].Function], TRI, Img,
                         ArgumentSources, OmittedBodyDemand, Projection);
    });
    if (!OmittedBodyDemand && Img.Arch == Arch::X64 &&
        Img.abiFormat() == BinaryFormat::COFF)
      keepObservedCallBytes(ArgumentSources, Projection);
    const size_t Selected = States.size();
    if (Projection == MedStackProjection::Source) {
      bindEmbeddedReturns();
      bindOmittedStorage();
    }
    if (!OmittedBodyDemand && Projection == MedStackProjection::Source &&
        Img.Arch == Arch::ARM && Img.ARMMicrocontrollerProfile && Img.isELF() &&
        !Img.IsRelocatable && !Img.ExceptionMetadata.GoModule)
      checkThumbSourceResults();
    if (!OmittedBodyDemand && Projection == MedStackProjection::Source &&
        Img.Arch == Arch::X64 && Img.isELF() && !Img.IsRelocatable) {
      checkTailReturns();
      checkDiscardedPredicates();
    }
    for (size_t I = 0; I < Selected; ++I) {
      if (Projection == MedStackProjection::Source && States[I].Settles)
        States[I].PreservesInput = returnsIncomingX0(States[I].Facts);
      summarize(States[I], OmittedBodyDemand);
      for (const auto &[Callee, Use] : States[I].Facts.CallResults)
        if (const auto Found = IndexOf.find(Callee); Found != IndexOf.end()) {
          States[Found->second].Callers.push_back(
              {static_cast<unsigned>(I), Use});
          if (Use.Returned)
            States[I].HandsBack.push_back(static_cast<unsigned>(Found->second));
        }
      for (const ReturnPath &Path : States[I].Facts.Paths)
        if (Path.Kind == ReturnedValue::CalleeResult)
          States[Path.Callee].PathCallers.push_back(static_cast<unsigned>(I));
    }
  }

  bool provesNoValueReturn() const {
    const State &S = States.front();
    if (S.Declared)
      return *S.Declared;
    if (S.Func->ReturnType && S.Func->ReturnType->Kind == NdTypeKind::Void)
      return true;
    const auto &Paths = S.Facts.Paths;
    return !S.Facts.SelectsReturnValue &&
           llvm::any_of(Paths,
                        [](const ReturnPath &Path) {
                          return Path.Kind == ReturnedValue::Unwritten ||
                                 Path.Kind == ReturnedValue::Nothing;
                        }) &&
           llvm::all_of(Paths, [](const ReturnPath &Path) {
             return Path.Kind == ReturnedValue::Unwritten ||
                    Path.Kind == ReturnedValue::Nothing ||
                    Path.Kind == ReturnedValue::Undefined ||
                    Path.Kind == ReturnedValue::UnknownCall;
           });
  }

  /// A function that hands a callee's result back returns a value only if
  /// the callee does, and the callee's result is read only if that function
  /// returns one: each answer rests on the other.  Three rules keep them
  /// apart.
  ///
  /// That a path hands back nothing defined is shown from the paths up: a
  /// callee counts as returning none only once it is settled so, so a
  /// function that returns what its own call returns shows nothing about
  /// itself (ground).
  ///
  /// That a caller reads nothing of a result it hands back is assumed only
  /// of a function one of whose paths shows it means no value: a return
  /// that never wrote the register, or the result of a callee that returns
  /// nothing after returning.  Every function this pass settles starts as
  /// one that may return none; the answers that supports are worked out,
  /// the functions it does not support leave it, and the rounds end when
  /// what is left is supported.  The assumption only shrinks.  Of any other
  /// function, which may be handing back what its caller passed it, a
  /// caller that hands the result back reads it until it is itself settled
  /// to return none (answer).
  ///
  /// A read reaches down: where something reads a function's result, the
  /// results that function hands back are read too (passReadsDown).
  void settle() {
    std::vector<unsigned> Candidates;
    for (size_t I = 0; I < States.size(); ++I) {
      State &S = States[I];
      if (S.Declared)
        S.NoValue = *S.Declared;
      // Neither a startup call's leftover R0 nor a scrubbed RAX
      // establishes a result. Keep a shared subroutine's contract.
      else if (S.Settles && S.Callers.empty() && S.PathCallers.empty() &&
               ((S.Func->Entry == Img.Entry && isCortexMResetEntry(Img)) ||
                S.Scrubbed) &&
               !Img.functionHasBytePatch(S.Func->Entry)) {
        S.NoValue = true;
        S.Settles = false;
      } else if (S.Settles)
        Candidates.push_back(static_cast<unsigned>(I));
      S.Assumed = S.Settles || handsBackNothing(S);
    }
    bool Supported = false;
    unsigned Round = 0;
    for (; Round <
               ::neverd::limits::pipeline::kPipelineReturnContractsMaxRounds &&
           !Supported;
         ++Round) {
      passReadsDown();
      ground(Candidates);
      Supported = true;
      for (unsigned I : Candidates)
        if (States[I].Assumed && !States[I].NoValue) {
          States[I].Assumed = false;
          Supported = false;
        }
    }
    // An image the bound stops gets the answers no assumption supports.
    if (!Supported) {
      for (unsigned I : Candidates)
        States[I].Assumed = false;
      passReadsDown();
      ground(Candidates);
    }
    for (MedFunc &Func : Result.MedFuncs) {
      const State &S = States[IndexOf.find(Func.Entry)->second];
      Func.ReturnsNoValue = S.NoValue;
      if (S.Func == &Func && S.TailImport != InvalidVA)
        bindImportedTail(Func, S);
      if (S.PreservesInput && !S.NoValue && S.Func == &Func) {
        Func.Params.front().Size = TRI.FullRegWidth;
        Func.TypedParams.front().Type =
            NdType::makeInt(TRI.FullRegWidth, false);
      }
    }
    zeroUnreadResults();
  }

private:
  /// A caller's use of what its calls to a function return.
  struct Caller {
    unsigned Index;
    FunctionFacts::ResultUse Use;
  };
  /// One function, by its entry.
  struct State {
    const MedFunc *Func = nullptr;
    /// Its place in the pipeline result, or no body for a summary only.
    size_t Function = SIZE_MAX;
    FunctionFacts Facts;
    bool Scrubbed = false;
    /// What its declaration says: true for none.
    std::optional<bool> Declared;
    /// The answer came only from the function name, not a typed definition.
    bool NameOnly = false;
    /// Whether this pass settles it: nothing declares it and its type is an
    /// integer the lift inferred (settles).
    bool Settles = false;
    /// A return phi carries the full first argument on an unwritten path.
    bool PreservesInput = false;
    /// The one unselected import every return directly forwards.
    va_t TailImport = InvalidVA;
    /// The source-level result is incidental and its callers discard it.
    bool DiscardedWord = false;
    /// Whether what it returns may be what the integer return register
    /// holds (returnsInIntegerRegister).
    bool IntegerResult = true;
    /// The callers of this image, in address order.
    std::vector<Caller> Callers;
    /// The functions a path of which hands back what this one returns.
    std::vector<unsigned> PathCallers;
    /// The functions whose result a return of this one hands back.
    std::vector<unsigned> HandsBack;
    /// The answer: it returns no value.
    bool NoValue = false;
    /// Whether a path of its own shows that: one that never wrote the
    /// register, or the result of a callee a path of which shows it.
    bool Shown = false;
    /// Whether it is taken to read nothing of a result it hands back while
    /// the answers are worked out: it returns no value, or returns one in
    /// another register.
    bool Assumed = false;
    /// Whether something reads its result under that assumption
    /// (passReadsDown).
    bool ReadDown = false;
  };

  const BinaryImage &Img;
  PipelineResult &Result;
  const DebugContext *Dbg;
  const TargetRegInfo &TRI;
  std::vector<State> States;
  std::map<va_t, size_t> IndexOf;
  std::map<va_t, const LowFunc *> LowBodies;

  // A register scrub must cover every return, and the whole sequence
  // must belong to the returning block. A path can otherwise enter the
  // tail after an ordinary definition of the register.
  bool clearsEveryResult(const FunctionFacts &F) const {
    if (Img.Arch != Arch::X64 || F.Returns.empty())
      return false;
    return llvm::all_of(F.Returns, [&](const FunctionFacts::ReturnSite &Site) {
      const auto &Block = *Site.Block;
      const auto &Last = Block.Ops.back();
      if (Last.Opcode != NdOp::RETURN || !Site.Value ||
          !Site.Value->isConst() || Site.Value->ConstVal != 0)
        return false;
      const auto Start = x64CallRegisterScrub(Img, Last.Addr);
      return Start && Block.StartAddr <= *Start;
    });
  }

  /// The one body lifted at \p Entry, or null.
  const LowFunc *lowBody(va_t Entry) {
    if (LowBodies.empty())
      for (const LowFunc &Low : Result.LowFuncs)
        if (auto [It, Inserted] = LowBodies.try_emplace(Low.Entry, &Low);
            !Inserted)
          It->second = nullptr;
    const auto Body = LowBodies.find(Entry);
    return Body == LowBodies.end() ? nullptr : Body->second;
  }

  // A direct jump to a routine returning int passes on its EAX result,
  // not an eight-byte C value. All exits must forward the same declared
  // import. Leave selected callers and their byte demands undisturbed.
  void bindImportedTail(MedFunc &Func, const State &S) const {
    if (!Dbg || S.NoValue || !S.Callers.empty() || !S.PathCallers.empty() ||
        !Func.ReturnType || Func.ReturnType->Size != TRI.FullRegWidth ||
        Func.DefinedReturnBytes || !Func.UnsafeIndirectBranchAddresses.empty())
      return;
    const auto Target = S.TailImport;
    const auto *Stub = Img.findImportStubAt(Target);
    if (!Stub || importOwnRoutine(Img, &Result.callArgumentSources(), Target))
      return;
    auto Declared = Dbg->resolveFunction(Target);
    if (!Declared || Declared->Addr != Target || !Declared->ReturnType)
      Declared = Dbg->resolvePrototype(
          cNameOfStatedName(Stub->Name, Img.Format, Img.Arch).str());
    if (!Declared || !Declared->ReturnType ||
        Declared->ReturnType->Kind != NdTypeKind::Int ||
        Declared->ReturnType->Size != 4)
      return;
    Func.ReturnType = Declared->ReturnType;
    Func.DefinedReturnBytes = Func.ReturnType->Size;
  }

  // On the zero edge of a comparison, return the tested
  // operand, never the predicate's register or a different subregister.
  static const MedVar *zeroEdge(const MedFunc &F, const MedBlock &B,
                                const MedBlock &Exit) {
    if (B.Succs.size() != 2 || !B.ExceptionalSuccs.empty() ||
        B.Ops.size() < 2 || llvm::count(B.Succs, Exit.Id) != 1)
      return nullptr;
    const auto &Jump = B.Ops.back(), &Cmp = B.Ops[B.Ops.size() - 2];
    if (Jump.Opcode != NdOp::COND_BR || Jump.NumInputs != 2 ||
        !Jump.Inputs[0].isConst() || Cmp.Output != Jump.Inputs[1] ||
        Cmp.NumInputs != 2 || !isScalarLiteral(Cmp.Inputs[1]) ||
        Cmp.Inputs[1].ConstVal || Cmp.Inputs[0].Size != Cmp.Inputs[1].Size)
      return nullptr;
    const int Other = B.Succs[0] == Exit.Id ? B.Succs[1] : B.Succs[0];
    if (static_cast<unsigned>(Other) >= F.Blocks.size())
      return nullptr;
    const auto Target = Jump.Inputs[0].ConstVal;
    const bool Taken = Target == Exit.StartAddr;
    if (Taken == (F.Blocks[Other].StartAddr == Target) ||
        Cmp.Opcode != (Taken ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL))
      return nullptr;
    return &Cmp.Inputs[0];
  }

  // A call can be the loop predicate itself. At low optimization levels
  // its comparison reads the immediately preceding stack spill instead.
  bool testedResult(llvm::ArrayRef<MedOp> Ops, const MedVar &Test,
                    const MedVar &Returned) const {
    if (Test.Size != Returned.Size)
      return false;
    if (Test == Returned)
      return true;
    if (Ops.size() < 4)
      return false;
    const auto Tail = Ops.take_back(4);
    const auto &A = Tail[0], &Store = Tail[1], &B = Tail[2], &Load = Tail[3];
    return A.Opcode == NdOp::INT_ADD && B.Opcode == NdOp::INT_ADD &&
           A.NumInputs == 2 && B.NumInputs == 2 &&
           A.Inputs[0].Kind == MedVar::Reg &&
           TRI.isFrameReg(A.Inputs[0].RegOff) && A.Inputs[0] == B.Inputs[0] &&
           A.Inputs[0].Size == 8 && B.Inputs[0].Size == 8 &&
           isScalarLiteral(A.Inputs[1]) && A.Inputs[1] == B.Inputs[1] &&
           A.Output.Size == 8 && B.Output.Size == 8 &&
           Store.Opcode == NdOp::STORE && Store.NumInputs == 2 &&
           Store.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Store.MemoryOrdering == NdMemoryOrdering::None &&
           Store.Inputs[0] == A.Output && Store.Inputs[1] == Returned &&
           Store.Inputs[1].Size == Returned.Size && Load.Opcode == NdOp::LOAD &&
           Load.NumInputs == 1 && Load.Inputs[0] == B.Output &&
           Load.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Load.MemoryOrdering == NdMemoryOrdering::None &&
           Load.Output == Test && Load.Output.Size == Test.Size;
  }

  bool exitsWithTestedZero(const MedFunc &Body) const {
    bool NameOnly = false;
    if (!Body.CompleteLiftCoverage || Body.SkippedSSA || Body.DoesNotReturn ||
        !Body.UnsafeIndirectBranchAddresses.empty() || !settles(Body) ||
        declaredNoValue(Body, NameOnly).has_value())
      return false;
    bool Found = false;
    for (const auto &B : Body.Blocks)
      for (const auto &Op : B.Ops) {
        if (Op.Opcode != NdOp::RETURN)
          continue;
        if (Found || Op.NumInputs != 1 || B.Preds.size() != 1 ||
            !B.ExceptionalPreds.empty() || B.isFunctionEntry(Body.Entry) ||
            static_cast<unsigned>(B.Preds.front()) >= Body.Blocks.size())
          return false;
        const auto &Pred = Body.Blocks[B.Preds.front()];
        const auto &V = Op.Inputs[0];
        const auto *Test = zeroEdge(Body, Pred, B);
        if (!Test || V.Size != TRI.FullRegWidth || V.Kind != MedVar::Reg ||
            V.RegOff != TRI.IntReturnReg ||
            !testedResult(llvm::ArrayRef(Pred.Ops).drop_back(2), *Test, V) ||
            !llvm::any_of(Pred.Ops, [&](const MedOp &Call) {
              return Call.Opcode == NdOp::CALL && Call.Output == V &&
                     Call.Output.Size == V.Size && !Call.IsTailCall &&
                     !Call.DoesNotReturn;
            }))
          return false;
        Found = true;
      }
    return Found;
  }

  // Match the two incoming SSA values, not just the number of branches.
  // The bypass contributes a zero-extended load *only* on its zero edge.
  const MedOp *guardedCall(const FunctionFacts &F) const {
    if (F.Returns.size() != 1 || !F.Returns.front().Value ||
        F.Returns.front().Value->isConst())
      return nullptr;
    const auto &Ret = F.Returns.front();
    const auto &Join = *Ret.Block;
    auto It = F.Phis.find(keyOf(*Ret.Value));
    if (It == F.Phis.end() || It->second.Block != &Join ||
        Join.Preds.size() != 2 || !Join.ExceptionalPreds.empty() ||
        Ret.Value->Size != TRI.FullRegWidth ||
        !hasCompleteOrdinaryPhiInputs(Join, *It->second.Phi,
                                      {Join.Preds.begin(), Join.Preds.end()}))
      return nullptr;
    const MedBlock *Arm = nullptr, *Check = nullptr;
    const MedOp *Call = nullptr;
    for (const auto &[Id, V] : It->second.Phi->Args) {
      if (static_cast<unsigned>(Id) >= F.Func->Blocks.size() ||
          V.Size != Ret.Value->Size || V.Kind != MedVar::Reg ||
          V.RegOff != TRI.IntReturnReg)
        return nullptr;
      const auto &B = F.Func->Blocks[Id];
      const MedOp *Def = F.Defs.lookup(keyOf(V));
      if (!Def || Def->Output.Size != V.Size)
        return nullptr;
      if (Def->Opcode == NdOp::CALL) {
        if (B.Ops.size() != 1 || &B.Ops.front() != Def || Def->IsTailCall ||
            !Def->NumInputs || !Def->Inputs[0].isConst() ||
            Def->DoesNotReturn ||
            Def->RegisterContract != CallRegisterContract::Platform ||
            Def->SourceCallHint || !B.ExceptionalPreds.empty() ||
            !B.ExceptionalSuccs.empty() || B.Preds.size() != 1 ||
            B.Succs.size() != 1 || B.Succs.front() != Join.Id)
          return nullptr;
        Call = Def;
        Arm = &B;
        continue;
      }
      const auto *Test = zeroEdge(*F.Func, B, Join);
      if (!Test || Test->isConst())
        return nullptr;
      const auto *Slice = F.Defs.lookup(keyOf(*Test));
      if (!Slice || Slice->Opcode != NdOp::SUBBYTES || Slice->NumInputs != 2 ||
          Slice->Output.Size != Test->Size || Slice->Inputs[0] != V ||
          Slice->Inputs[0].Size != V.Size ||
          !isScalarLiteral(Slice->Inputs[1]) || Slice->Inputs[1].ConstVal)
        return nullptr;
      while (Def && Def->Opcode == NdOp::INT_ZEXT && Def->NumInputs == 1 &&
             Def->Inputs[0].Size < Def->Output.Size &&
             !Def->Inputs[0].isConst())
        Def = F.Defs.lookup(keyOf(Def->Inputs[0]));
      if (!Def || Def->Opcode != NdOp::LOAD || Def->Output.Size != Test->Size)
        return nullptr;
      Check = &B;
    }
    return Arm && Check && Arm->Preds.front() == Check->Id ? Call : nullptr;
  }

  // Source-only: a counted loop can leave its last limit in the return
  // register. Require the same load and the same bits at the exit test,
  // not a reload after the branch or a value used to compute that limit.
  bool leavesLoopBound(const FunctionFacts &F) const {
    if (F.Returns.size() != 1 || F.SelectsReturnValue)
      return false;
    const auto &R = F.Returns.front();
    if (R.Origin != ReturnRegister::Origin::Definition || !R.Value ||
        R.Value->Kind != MedVar::Reg || R.Value->RegOff != TRI.IntReturnReg ||
        R.Value->Size != 8 || R.Block->Preds.size() != 1 ||
        !R.Block->ExceptionalPreds.empty() ||
        R.Block->isFunctionEntry(F.Func->Entry))
      return false;
    const auto &Blocks = F.Func->Blocks;
    const auto &B = Blocks[R.Block->Preds.front()];
    if (B.Succs.size() != 2 || B.Preds.size() != 2 ||
        !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
        B.Ops.size() < 2 || llvm::count(B.Succs, R.Block->Id) != 1)
      return false;
    const auto &Cmp = B.Ops[B.Ops.size() - 2], &Branch = B.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
        !Branch.Inputs[0].isConst() || Branch.Inputs[1] != Cmp.Output ||
        Cmp.NumInputs != 2 ||
        (Cmp.Opcode != NdOp::INT_LESS && Cmp.Opcode != NdOp::INT_SLESS &&
         Cmp.Opcode != NdOp::INT_LESSEQUAL &&
         Cmp.Opcode != NdOp::INT_SLESSEQUAL) ||
        Cmp.Inputs[0].isConst() || Cmp.Inputs[1].isConst() ||
        Cmp.Inputs[0].Size != 4 || Cmp.Inputs[1].Size != 4)
      return false;
    const auto *Ext = F.Defs.lookup(keyOf(*R.Value));
    if (!Ext || Ext->Opcode != NdOp::INT_ZEXT || Ext->NumInputs != 1 ||
        Ext->Inputs[0].Size != 4 || Ext->Output.Size != 8 ||
        Ext->Inputs[0].isConst())
      return false;
    const auto *Load = F.Defs.lookup(keyOf(Ext->Inputs[0]));
    if (!Load || Load->Opcode != NdOp::LOAD || Load->NumInputs != 1 ||
        Load->Output.Size != 4 ||
        Load->MemoryOrdering != NdMemoryOrdering::None ||
        Load->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !llvm::any_of(B.Ops, [&](const MedOp &Op) { return &Op == Load; }))
      return false;
    // Require a fixed image object, not a value returned by dereferencing
    // an argument, a frame slot or the cursor just advanced in the loop.
    const auto *Address = &Load->Inputs[0];
    if (!Address->isConst()) {
      const auto *Copy = F.Defs.lookup(keyOf(*Address));
      if (!Copy || Copy->Opcode != NdOp::COPY || Copy->NumInputs != 1)
        return false;
      Address = &Copy->Inputs[0];
    }
    if (!Address->isConst() || Address->Size != 8 ||
        !Img.readVA(Address->ConstVal, 4))
      return false;
    const auto IsBound = [&](const MedVar &Value) {
      if (Value == Load->Output)
        return true;
      const auto *Def = F.Defs.lookup(keyOf(Value));
      return Def && Def->Opcode == NdOp::SUBBYTES && Def->NumInputs == 2 &&
             Def->Inputs[0] == *R.Value && Def->Inputs[0].Size == 8 &&
             isScalarLiteral(Def->Inputs[1]) && !Def->Inputs[1].ConstVal;
    };
    // Compare the limit with a separate frame counter. A load that
    // leaves through a relational branch need not be a loop limit.
    const bool Left = IsBound(Cmp.Inputs[0]);
    if (Left == IsBound(Cmp.Inputs[1]))
      return false;
    const int Next = B.Succs[0] == R.Block->Id ? B.Succs[1] : B.Succs[0];
    const va_t Target = Branch.Inputs[0].ConstVal;
    // The counter increases. A comparison with the limit on the left
    // must therefore branch out, not back to the increment.
    if ((Target == R.Block->StartAddr) != Left ||
        (Target == Blocks[Next].StartAddr) == Left)
      return false;
    EntryStackOffsetProof Stack(*F.Func, Img.Arch, F.Format, F.Func->EntryKind);
    auto ReadSlot = [&](const MedVar &V) -> std::optional<int64_t> {
      if (V.isConst() || V.Size != 4)
        return std::nullopt;
      const auto *Read = F.Defs.lookup(keyOf(V));
      if (!Read || Read->Opcode != NdOp::LOAD || Read->NumInputs != 1 ||
          Read->Output.Size != 4 ||
          Read->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Read->MemoryOrdering != NdMemoryOrdering::None)
        return std::nullopt;
      return Stack.offset(Read->Inputs[0]);
    };
    const auto Slot = ReadSlot(Cmp.Inputs[Left ? 1 : 0]);
    if (!Slot || *Slot >= 0)
      return false;
    int Latch = -1;
    bool Initial = false;
    for (int I : B.Preds) {
      const auto &Pred = Blocks[I];
      if (Pred.Succs.size() != 1 || Pred.Succs.front() != B.Id ||
          !Pred.ExceptionalSuccs.empty())
        return false;
      bool Seen = false;
      for (const auto &Op : Pred.Ops) {
        if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
            Stack.offset(Op.Inputs[0]) != Slot)
          continue;
        if (Seen || Op.Inputs[1].Size != 4 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          return false;
        Seen = true;
        if (isScalarLiteral(Op.Inputs[1])) {
          Initial = true;
          continue;
        }
        const auto *Step = F.Defs.lookup(keyOf(Op.Inputs[1]));
        if (!Step || Step->Opcode != NdOp::INT_ADD || Step->NumInputs != 2 ||
            Step->Output.Size != 4 || !isScalarLiteral(Step->Inputs[1]) ||
            Step->Inputs[1].ConstVal != 1 || ReadSlot(Step->Inputs[0]) != Slot)
          return false;
        Latch = I;
      }
    }
    if (!Initial || Latch < 0)
      return false;
    // The arm that stays in the loop must reach the updating predecessor
    // without going through this test again.
    llvm::SmallVector<int, 8> Work = {Next};
    llvm::SmallDenseSet<int, 8> Seen;
    Seen.insert(B.Id);
    while (!Work.empty()) {
      int I = Work.pop_back_val();
      if (I == Latch)
        return true;
      if (Seen.insert(I).second)
        llvm::append_range(Work, Blocks[I].Succs);
    }
    return false;
  }

  bool thumbWord(const MedVar &V) const {
    return V.Kind == MedVar::Reg && V.RegOff == TRI.IntReturnReg &&
           V.Size == TRI.FullRegWidth;
  }

  bool thumbDirectTarget(const MedOp *Op) const {
    return Op && Op->Opcode == NdOp::CALL && Op->NumInputs &&
           Op->Inputs[0].isConst() && !Op->IsTailCall && !Op->DoesNotReturn &&
           Op->RegisterContract == CallRegisterContract::Platform &&
           !Op->SourceCallHint;
  }

  bool thumbDirect(const MedOp *Op) const {
    return thumbDirectTarget(Op) && thumbWord(Op->Output);
  }

  // Rebinding a floating result to S0 leaves R0 as a clobber of the
  // same call. Only that whole-word SSA value can feed the back edge.
  bool streamStepDefines(const MedFunc &Func, const MedOp &Call,
                         const MedVar &Word) const {
    if (!thumbDirectTarget(&Call))
      return false;
    if (thumbWord(Call.Output))
      return Call.Output == Word;
    if (!Call.CallSiteId || !TRI.hasFPReturnReg() ||
        Call.Output.Kind != MedVar::Reg ||
        Call.Output.RegOff != TRI.FPReturnReg ||
        Call.Output.Size != TRI.FullRegWidth)
      return false;
    return llvm::any_of(Func.CallClobbers, [&](const MedCallClobber &C) {
      return C.CallSiteId == Call.CallSiteId && !C.PreservedPrefixSize &&
             thumbWord(C.Value) && C.Value == Word;
    });
  }

  static const PhiNode *completePhi(const FunctionFacts &F, const MedVar &V,
                                    const MedBlock &B) {
    auto It = F.Phis.find(keyOf(V));
    if (It == F.Phis.end() || It->second.Block != &B ||
        !hasCompleteOrdinaryPhiInputs(B, *It->second.Phi,
                                      {B.Preds.begin(), B.Preds.end()}))
      return nullptr;
    return It->second.Phi;
  }

  const PhiNode *thumbExitChoice(const FunctionFacts &F) const {
    if (F.Returns.size() != 1 || F.SelectsReturnValue)
      return nullptr;
    const auto &R = F.Returns.front();
    const auto &Exit = *R.Block;
    if (R.Origin != ReturnRegister::Origin::Definition || !R.Value ||
        !thumbWord(*R.Value) || !Exit.ExceptionalPreds.empty() ||
        Exit.Preds.size() < 2 || Exit.Preds.size() > 3)
      return nullptr;
    return completePhi(F, *R.Value, Exit);
  }

  // The same exit joins a rejected predicate and the last iteration of
  // a counted walk. A call writes the word at the SSA level on each side,
  // but on the backedge that word may just be the address passed to it.
  const MedOp *guardedStreamAction(const FunctionFacts &F,
                                   const PhiNode &Returned) const {
    const auto &Blocks = F.Func->Blocks;
    const auto &Exit = *F.Returns.front().Block;
    const auto *Guard = zeroEdge(*F.Func, Blocks.front(), Exit);
    if (!Guard || !thumbWord(*Guard) ||
        !thumbDirect(F.Defs.lookup(keyOf(*Guard))))
      return nullptr;
    const MedBlock *Header = nullptr;
    const PhiNode *Carried = nullptr;
    for (auto &[Pred, V] : Returned.Args) {
      if (!thumbWord(V))
        return nullptr;
      if (V == *Guard)
        continue;
      if (Header || static_cast<unsigned>(Pred) >= Blocks.size())
        return nullptr;
      auto *From = &Blocks[Pred];
      if (From->Ops.size() == 1 && From->Ops.front().Opcode == NdOp::BRANCH &&
          From->Preds.size() == 1 && From->Succs.size() == 1 &&
          From->ExceptionalPreds.empty() && From->ExceptionalSuccs.empty() &&
          static_cast<unsigned>(From->Preds.front()) < Blocks.size())
        From = &Blocks[From->Preds.front()];
      if (From->Preds.size() != 2 || From->Succs.size() != 2 ||
          !From->ExceptionalPreds.empty() || !From->ExceptionalSuccs.empty() ||
          From->Ops.size() != 2)
        return nullptr;
      Carried = completePhi(F, V, *From);
      if (!Carried)
        return nullptr;
      Header = From;
    }
    if (!Header)
      return nullptr;
    // A zero-based unit step below a positive bound takes the backedge
    // at least once. The loop cannot leave the preheader's word.
    auto &Cmp = Header->Ops.front(), &Br = Header->Ops.back();
    if (Br.Opcode != NdOp::COND_BR || Br.NumInputs != 2 ||
        Br.Inputs[1] != Cmp.Output || !Br.Inputs[0].isConst() ||
        Cmp.NumInputs != 2 ||
        (Cmp.Opcode != NdOp::INT_SLESSEQUAL &&
         Cmp.Opcode != NdOp::INT_LESSEQUAL && Cmp.Opcode != NdOp::INT_SLESS &&
         Cmp.Opcode != NdOp::INT_LESS) ||
        Cmp.Inputs[0].isConst() || Cmp.Inputs[0].Size != 4 ||
        !isScalarLiteral(Cmp.Inputs[1]) || Cmp.Inputs[1].Size != 4 ||
        !Cmp.Inputs[1].ConstVal || Cmp.Inputs[1].ConstVal >= INT32_MAX)
      return nullptr;
    const auto *Index = completePhi(F, Cmp.Inputs[0], *Header);
    if (!Index)
      return nullptr;
    const MedBlock *Latch = nullptr;
    for (auto &[Id, Val] : Index->Args) {
      if (Val.Size != 4)
        return nullptr;
      if (isScalarLiteral(Val) && !Val.ConstVal)
        continue;
      if (Latch || Val.isConst() || static_cast<unsigned>(Id) >= Blocks.size())
        return nullptr;
      const auto &B = Blocks[Id];
      if (B.Preds.size() != 1 || B.Preds.front() != Header->Id ||
          B.Succs.size() != 1 || B.Succs.front() != Header->Id ||
          B.StartAddr != Br.Inputs[0].ConstVal || !B.ExceptionalPreds.empty() ||
          !B.ExceptionalSuccs.empty())
        return nullptr;
      const auto *Step = F.Defs.lookup(keyOf(Val));
      if (!Step || Step->Opcode != NdOp::INT_ADD || Step->NumInputs != 2 ||
          Step->Inputs[0] != Index->Output || Step->Inputs[0].Size != 4 ||
          !isScalarLiteral(Step->Inputs[1]) || Step->Inputs[1].ConstVal != 1)
        return nullptr;
      Latch = &B;
    }
    if (!Latch)
      return nullptr;
    // Require the address actually left in R0 at the call to use the
    // counter. An unrelated index calculation before a reload is not enough.
    for (auto &[Pred, V] : Carried->Args)
      if (Pred == Latch->Id && thumbWord(V)) {
        const MedOp *Address = nullptr;
        bool Indexed = false;
        for (auto &Op : Latch->Ops) {
          if (Op.Opcode == NdOp::CALL)
            return Address && Address->Opcode == NdOp::INT_ADD && Indexed &&
                           streamStepDefines(*F.Func, Op, V)
                       ? &Op
                       : nullptr;
          if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC)
            return nullptr;
          if (thumbWord(Op.Output)) {
            if (Op.NumInputs != 2 ||
                (Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_LEFT &&
                 Op.Opcode != NdOp::INT_MULT))
              return nullptr;
            bool Used = false;
            for (unsigned I = 0; I < Op.NumInputs; ++I)
              if (Op.Inputs[I].Size == 4 &&
                  (Op.Inputs[I] == Index->Output ||
                   (Indexed && Address && Op.Inputs[I] == Address->Output)))
                Used = true;
            Indexed = Used;
            Address = &Op;
          }
        }
      }
    return nullptr;
  }

  bool advancesFrameCount(const FunctionFacts &F, const MedOp &Guard,
                          const MedBlock &Header, const MedVar &Old) const {
    // Follow the actual argument to the call, not an address that
    // happened to be calculated before it.
    EntryStackOffsetProof Frame(*F.Func, Img.Arch, F.Format, F.Func->EntryKind);
    std::optional<int64_t> Out;
    for (const auto &Op : F.Func->Blocks.front().Ops) {
      if (&Op == &Guard)
        break;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC)
        return false;
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.IntParamRegs[1])
        Out = Op.Output.Size == 4 ? Frame.offset(Op.Output) : std::nullopt;
    }
    if (!Out || *Out > -4 || *Out % 4)
      return false;
    bool Read = false, Written = false;
    for (const auto &Op : Header.Ops) {
      switch (Op.Opcode) {
      case NdOp::LOAD:
        if (Read || Op.NumInputs != 1 || Op.Output != Old ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Frame.offset(Op.Inputs[0]) != Out)
          return false;
        Read = true;
        break;
      case NdOp::STORE: {
        if (!Read || Written || Op.NumInputs != 2 || Op.Inputs[1].isConst() ||
            Op.Inputs[1].Size != 4 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Frame.offset(Op.Inputs[0]) != Out)
          return false;
        const auto *Add = F.Defs.lookup(keyOf(Op.Inputs[1]));
        if (!Add || Add->Opcode != NdOp::INT_ADD || Add->NumInputs != 2 ||
            Add->Inputs[0] != Old || Add->Inputs[0].Size != 4 ||
            !isScalarLiteral(Add->Inputs[1]) || Add->Inputs[1].ConstVal != 1)
          return false;
        Written = true;
        break;
      }
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::INTRINSIC:
        return false;
      default:
        break;
      }
    }
    return Written;
  }

  // A call supplies a frame count through R1, and its return word gates a
  // loop on that count. The join carries either this status or the result
  // of the last action, not a status computed by the loop itself.
  bool guardedCount(const FunctionFacts &F, const PhiNode &Returned) const {
    const auto &R = F.Returns.front();
    const auto &Blocks = F.Func->Blocks;
    const auto &First = Blocks.front(), &Exit = *R.Block;
    if (First.Succs.size() != 2 || First.Ops.size() < 3 ||
        !First.Preds.empty() || Exit.Preds.size() != 2)
      return false;
    const auto &Guard = First.Ops[First.Ops.size() - 3];
    if (!thumbDirect(&Guard))
      return false;
    // One-in/one-out trampolines include split conditional edges. Retain
    // the predecessor at each join for matching the corresponding phi.
    auto Skip = [&](const MedBlock &Start, int &Pred) -> const MedBlock * {
      const auto *B = &Start;
      for (;;) {
        if (!B->ExceptionalPreds.empty() || !B->ExceptionalSuccs.empty())
          return nullptr;
        if (B->Preds.size() != 1 || B->Succs.size() != 1 ||
            (!B->Ops.empty() &&
             (B->Ops.size() != 1 || B->Ops.front().Opcode != NdOp::BRANCH)))
          return B;
        if (B->Preds.front() != Pred)
          return nullptr;
        Pred = B->Id;
        B = &Blocks[B->Succs.front()];
      }
    };
    int Before = First.Id, Failure = First.Id;
    const MedBlock *Start = &Blocks[First.Succs[0]],
                   *Alternate = &Blocks[First.Succs[1]];
    const auto *Test = zeroEdge(*F.Func, First, *Start);
    if (!Test) {
      std::swap(Start, Alternate);
      Test = zeroEdge(*F.Func, First, *Start);
    }
    if (!Test || *Test != Guard.Output || Skip(*Alternate, Failure) != &Exit)
      return false;
    const auto *Header = Skip(*Start, Before);
    if (!Header || Header->Preds.size() != 2 || Header->Succs.size() != 2 ||
        Header->Ops.size() < 5)
      return false;
    const auto &Br = Header->Ops.back(),
               &Cmp = Header->Ops[Header->Ops.size() - 2];
    if (Br.Opcode != NdOp::COND_BR || Br.NumInputs != 2 ||
        !Br.Inputs[0].isConst() || Br.Inputs[1] != Cmp.Output ||
        Cmp.NumInputs != 2)
      return false;
    // Exit on 0 < old, or take the backedge on old <= 0.
    const bool Positive = Cmp.Opcode == NdOp::INT_SLESS;
    if (!Positive && Cmp.Opcode != NdOp::INT_SLESSEQUAL)
      return false;
    const auto &Zero = Cmp.Inputs[Positive ? 0 : 1],
               &Old = Cmp.Inputs[Positive ? 1 : 0];
    if (!isScalarLiteral(Zero) || Zero.ConstVal || Zero.Size != 4 ||
        Old.isConst() || Old.Size != 4)
      return false;
    auto *End = &Blocks[Header->Succs.front()],
         *Stay = &Blocks[Header->Succs.back()];
    if ((Br.Inputs[0].ConstVal == End->StartAddr) != Positive)
      std::swap(End, Stay);
    if ((Br.Inputs[0].ConstVal == End->StartAddr) != Positive ||
        (Br.Inputs[0].ConstVal == Stay->StartAddr) == Positive)
      return false;
    int Done = Header->Id, From = Header->Id;
    if (Skip(*End, Done) != &Exit)
      return false;
    const auto *Step = Skip(*Stay, From);
    if (!Step || Step->Preds.size() != 1 || Step->Preds.front() != From ||
        Step->Succs.size() != 1 || Step->Succs.front() != Header->Id ||
        Step->Ops.empty())
      return false;
    const auto &Action = Step->Ops.back();
    if (!thumbDirect(&Action))
      return false;
    auto Input = [](const PhiNode &P, int Pred) -> const MedVar * {
      for (auto &[Id, V] : P.Args)
        if (Id == Pred)
          return &V;
      return nullptr;
    };
    auto *Passed = Input(Returned, Failure), *Final = Input(Returned, Done);
    if (!Passed || *Passed != Guard.Output || !Final || !thumbWord(*Final))
      return false;
    auto *Carried = completePhi(F, *Final, *Header);
    if (!Carried)
      return false;
    auto *Initial = Input(*Carried, Before), *Last = Input(*Carried, Step->Id);
    if (!Initial || *Initial != Guard.Output || !Last || *Last != Action.Output)
      return false;
    return advancesFrameCount(F, Guard, *Header, Old);
  }

  // MedIR may have folded the entire address. Check that the original
  // store used the proposed bank, not merely a nearby constant.
  static bool storesInBank(const LowBlock &Block, va_t At,
                           uint64_t Displacement, unsigned Bytes) {
    const auto &Low = Block.Ops;
    for (size_t J = 2; J < Low.size(); ++J) {
      const auto &Write = Low[J], &Add = Low[J - 1], &Base = Low[J - 2];
      if (Write.Addr != At || Write.Opcode != NdOp::STORE)
        continue;
      if (Base.Addr == Write.Addr && Add.Addr == Write.Addr &&
          Base.Opcode == NdOp::COPY && Base.NumInputs == 1 &&
          Base.Output.isTemp() && Base.Inputs[0].isReg() &&
          Base.Inputs[0].Size == 4 && Add.Opcode == NdOp::INT_ADD &&
          Add.NumInputs == 2 && Add.Output.isTemp() &&
          Add.Inputs[0] == Base.Output && Add.Inputs[1].isConst() &&
          Add.Inputs[1].Offset == Displacement && Write.NumInputs == 2 &&
          Write.Inputs[0] == Add.Output && Write.Inputs[1].Size == Bytes)
        return true;
    }
    return false;
  }

  // A setup routine can pass a packed (bank, bit) and a mode, then
  // independently write that very bit to a register in the same bank.
  // Verify the actual base used by the store before associating the two.
  // Neither the callee's contract nor the physical return is affected.
  std::optional<pipeline_detail::ThumbBankSelector>
  setupBitStore(const FunctionFacts &F) {
    if (F.Func->Blocks.size() != 1 || !F.Func->Params.empty() ||
        F.Returns.size() != 1 || F.SelectsReturnValue ||
        !Img.BytePatchRanges.empty())
      return std::nullopt;
    const auto &R = F.Returns.front();
    if (R.Origin != ReturnRegister::Origin::Definition || !R.Value ||
        !thumbWord(*R.Value))
      return std::nullopt;
    const auto *Call = F.Defs.lookup(keyOf(*R.Value));
    if (!thumbDirect(Call) || Call->NumInputs != 1)
      return std::nullopt;
    const auto &B = *R.Block;
    if (!B.Preds.empty() || !B.Succs.empty() || !B.ExceptionalPreds.empty() ||
        !B.ExceptionalSuccs.empty())
      return std::nullopt;
    const auto Ops = llvm::ArrayRef(B.Ops);
    const size_t I = Call - Ops.data();
    if (I < 2 || I + 1 >= Ops.size())
      return std::nullopt;
    auto Sets = [&](const MedOp &Op, unsigned Slot) {
      return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
             Op.Inputs[0].isConst() && Op.Inputs[0].Size == 4 &&
             Op.Output.Kind == MedVar::Reg && Op.Output.Size == 4 &&
             Op.Output.RegOff == TRI.IntParamRegs[Slot];
    };
    if (!Sets(Ops[I - 2], 0) || !Sets(Ops[I - 1], 1))
      return std::nullopt;
    const auto Packed = Ops[I - 2].Inputs[0].ConstVal;
    auto After = Ops.drop_front(I + 1);
    const auto *Copy =
        After.front().Opcode == NdOp::COPY ? &After.front() : nullptr;
    if (Copy)
      After = After.drop_front();
    if (After.empty())
      return std::nullopt;
    const auto &Store = After.front();
    if (Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
        Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Store.MemoryOrdering != NdMemoryOrdering::None)
      return std::nullopt;
    if (Copy && (Copy->NumInputs != 1 || Copy->Output != Store.Inputs[0] ||
                 Copy->Output.Kind != MedVar::Temp))
      return std::nullopt;
    const auto &Address = Copy ? Copy->Inputs[0] : Store.Inputs[0];
    const auto &Mask = Store.Inputs[1];
    if (!Address.isConst() || Address.Size != 4 || !isScalarLiteral(Mask) ||
        (Mask.Size != 1 && Mask.Size != 2 && Mask.Size != 4) ||
        !std::has_single_bit(Mask.ConstVal))
      return std::nullopt;
    const unsigned Bit = std::countr_zero(Mask.ConstVal);
    const unsigned Bits = Mask.Size * 8;

    if (Packed <= Bit || Bit >= Bits || Packed % Bits != Bit)
      return std::nullopt;
    const auto Bank = Packed - Bit;
    if (Address.ConstVal < Bank || Address.ConstVal % Mask.Size)
      return std::nullopt;
    // Only private frame saves and restores may surround the operation.
    EntryStackOffsetProof Stack(*F.Func, Img.Arch, F.Format, F.Func->EntryKind);
    for (const auto &Op : Ops) {
      if (&Op == &Store || &Op == Call)
        continue;
      if (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) {
        const bool Save = Op.Opcode == NdOp::STORE;
        if (Op.NumInputs != (Save ? 2 : 1) || Save != (&Op < Call) ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          return std::nullopt;
        auto Off = Stack.offset(Op.Inputs[0]);
        const int64_t Width = Save ? Op.Inputs[1].Size : Op.Output.Size;
        if (!Off || !Width || *Off > -Width)
          return std::nullopt;
      } else if (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ADD &&
                 Op.Opcode != NdOp::INT_SUB && Op.Opcode != NdOp::RETURN)
        return std::nullopt;
    }
    const LowFunc *Body = lowBody(F.Func->Entry);
    if (!Body || Body->Blocks.size() != 1)
      return std::nullopt;
    if (!storesInBank(Body->Blocks.front(), Store.Addr, Address.ConstVal - Bank,
                      Mask.Size))
      return std::nullopt;
    return pipeline_detail::ThumbBankSelector{Call->Inputs[0].ConstVal,
                                              Bits - 1};
  }

  void checkThumbSourceResults() {
    std::map<va_t, pipeline_detail::ThumbBankSelector> Setups;
    std::set<va_t> Counts;
    std::map<va_t, va_t> Actions;
    for (const auto &S : States) {
      const auto &F = *S.Func;
      auto Entry = F.Entry;
      if (!S.Settles || !S.IntegerResult || F.SkippedSSA || F.AnalysisOnly ||
          F.IsVariadic || F.CC != CallingConv::ARM_AAPCS ||
          !F.CompleteLiftCoverage || F.DefinedReturnBytes ||
          !F.UnsafeIndirectBranchAddresses.empty() || Entry == Img.Entry ||
          Img.functionHasBytePatch(Entry) || Img.findExportAt(Entry) ||
          Result.CallUserPrototypes.count(Entry) ||
          Result.CallPrototypeArguments.count(Entry) ||
          Img.instructionModeAt(Entry) != InstructionMode::Thumb)
        continue;
      const auto *Choice = thumbExitChoice(S.Facts);
      if (!Choice) {
        if (auto Setup = setupBitStore(S.Facts))
          Setups.emplace(Entry, *Setup);
        continue;
      }
      const auto *Call = guardedStreamAction(S.Facts, *Choice);
      if (Call || guardedCount(S.Facts, *Choice)) {
        if (!Img.BytePatchRanges.empty() &&
            llvm::any_of(F.Blocks, [&](const MedBlock &B) {
              return Img.hasBytePatchIn(B.StartAddr, B.EndAddr - B.StartAddr);
            }))
          continue;
        if (Dbg)
          if (const auto D = Dbg->resolveFunction(Entry);
              D && D->enteredAt(Entry) && D->ReturnType)
            continue;
        if (Call)
          Actions.emplace(Entry, Call->Inputs[0].ConstVal);
        else
          Counts.insert(Entry);
      }
    }
    if (Actions.empty() && Counts.empty() && Setups.empty())
      return;
    for (const auto &F : Result.MedFuncs)
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          for (unsigned I = Op.Opcode == NdOp::CALL; I < Op.NumInputs; ++I)
            if (Op.Inputs[I].isConst()) {
              const auto Target = Op.Inputs[I].ConstVal & ~va_t(1);
              Actions.erase(Target);
              Counts.erase(Target);
              Setups.erase(Target);
            }
    if (!Counts.empty() &&
        pipeline_detail::thumbCallersDiscardResult(Img, Result, Dbg, Counts))
      for (auto E : Counts)
        States[IndexOf.at(E)].DiscardedWord = true;
    if (!Setups.empty())
      for (auto E :
           pipeline_detail::discardedThumbSetups(Img, Result, Dbg, Setups))
        States[IndexOf.at(E)].DiscardedWord = true;
    if (!Actions.empty())
      for (auto E :
           pipeline_detail::discardedThumbStreamResults(Img, Result, Actions))
        States[IndexOf.at(E)].DiscardedWord = true;
  }

  // A guarded action can return the zero which skipped the action
  // or the zero which terminated its callee. Neither arm materializes a
  // status. This is a source hint, and only if the directly observed
  // callers actually replace that word without reading it.
  void checkDiscardedPredicates() {
    std::set<va_t> Guards, Targets, Bounds;
    std::map<va_t, va_t> Drains;
    for (const auto &S : States) {
      auto Entry = S.Func->Entry;
      if (!S.Settles || !S.IntegerResult || S.Func->SkippedSSA ||
          !S.Func->CompleteLiftCoverage || S.Func->DefinedReturnBytes ||
          !S.Func->UnsafeIndirectBranchAddresses.empty() ||
          Entry == Img.Entry || Img.functionHasBytePatch(Entry))
        continue;
      if (!Img.findExportAt(Entry) && !Result.CallUserPrototypes.count(Entry) &&
          leavesLoopBound(S.Facts)) {
        Guards.insert(Entry);
        Bounds.insert(Entry);
        continue;
      }
      const auto *Call = guardedCall(S.Facts);
      if (!Call || Img.findExportAt(Entry))
        continue;
      const auto Drain = Call->Inputs[0].ConstVal;
      if (Img.functionHasBytePatch(Drain) || importAt(Drain))
        continue;
      Guards.insert(Entry);
      Drains.emplace(Entry, Drain);
    }
    if (Guards.empty())
      return;
    // A known address use leaves open a different way to observe it.
    for (const auto &F : Result.MedFuncs)
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          for (unsigned I = Op.Opcode == NdOp::CALL; I < Op.NumInputs; ++I)
            if (Op.Inputs[I].isConst())
              Guards.erase(Op.Inputs[I].ConstVal);
    const auto Dropped =
        pipeline_detail::overwrittenDirectResults(Img, Result, Guards, Bounds);
    if (Dropped.empty())
      return;
    for (va_t Entry : Dropped) {
      if (Bounds.contains(Entry))
        States[IndexOf.at(Entry)].DiscardedWord = true;
      else
        Targets.insert(Drains.at(Entry));
    }
    if (Targets.empty())
      return;
    std::set<va_t> Proven;
    for (const auto &S : States)
      if (Targets.erase(S.Func->Entry) && exitsWithTestedZero(*S.Func))
        Proven.insert(S.Func->Entry);
    visitOmittedReturnBodies(Img, Result, std::move(Targets),
                             [&](const MedFunc &Body) {
                               if (exitsWithTestedZero(Body))
                                 Proven.insert(Body.Entry);
                             });
    for (va_t Entry : Dropped)
      if (!Bounds.contains(Entry) && Proven.contains(Drains.at(Entry)))
        States[IndexOf.at(Entry)].DiscardedWord = true;
  }

  // A signature summary can already account for all the arguments. It
  // says nothing about the word in the result register. Look at the
  // definition only for a direct tail that hands that word straight back.
  std::set<const MedOp *> GuardTails;
  void checkTailReturns() {
    std::map<va_t, llvm::SmallVector<const MedOp *, 1>> Calls;
    std::set<va_t> Targets;
    for (auto &S : States) {
      if (!S.Settles || !S.IntegerResult || S.Func->SkippedSSA ||
          !S.Func->CompleteLiftCoverage ||
          Img.functionHasBytePatch(S.Func->Entry))
        continue;
      size_t Imports = 0;
      va_t Stub = InvalidVA;
      for (const auto &Ret : S.Facts.Returns) {
        if (!Ret.Value || Ret.Value->isConst())
          continue;
        const auto Def = S.Facts.Defs.find(keyOf(*Ret.Value));
        if (Def == S.Facts.Defs.end())
          continue;
        const auto &Call = *Def->second;
        if (Call.Opcode != NdOp::CALL || !Call.IsTailCall ||
            Call.DoesNotReturn || !Call.NumInputs ||
            !Call.Inputs[0].isConst() || Call.SourceCallHint ||
            Call.RegisterContract != CallRegisterContract::Platform)
          continue;
        const auto Target = Call.Inputs[0].ConstVal;
        if (IndexOf.contains(Target) || Img.functionHasBytePatch(Target))
          continue;
        if (importAt(Target)) {
          if (!Imports || Stub == Target) {
            Stub = Target;
            ++Imports;
          }
          continue;
        }
        Targets.insert(Target);
        Calls[Target].push_back(&Call);
      }
      if (Imports && Imports == S.Facts.Returns.size())
        S.TailImport = Stub;
    }
    visitOmittedReturnBodies(
        Img, Result, std::move(Targets), [&](const MedFunc &Body) {
          bool NameOnly = false;
          if (!Body.CompleteLiftCoverage || Body.SkippedSSA ||
              Body.DoesNotReturn ||
              !Body.UnsafeIndirectBranchAddresses.empty() || !settles(Body) ||
              declaredNoValue(Body, NameOnly).has_value())
            return;
          const MedStackGuard Guard(Body, Img);
          if (Guard.empty())
            return;
          // An unresolved exit must not disappear from the proof. Inspect
          // every RETURN rather than filtering out unknown register values.
          bool SawReturn = false;
          for (const auto &Block : Body.Blocks)
            for (const auto &Op : Block.Ops)
              if (Op.Opcode == NdOp::RETURN) {
                if (Op.NumInputs != 1 || !Guard.holds(Op.Inputs[0]))
                  return;
                SawReturn = true;
              }
          if (SawReturn)
            for (auto *Tail : Calls.at(Body.Entry))
              GuardTails.insert(Tail);
        });
  }

  /// What each declared function's declaration says: true for none.
  std::map<va_t, bool> Declared;
  std::map<va_t, std::string> Names;
  /// The functions the exception directory names as termination handlers,
  /// as filters, and as C++ unwind funclets.
  std::set<va_t> TerminationHandlers;
  std::set<va_t> ExceptionFilters;
  std::set<va_t> CxxUnwindFunclets;

  /// MOV AL after a call normally establishes a byte result. A wider
  /// use outside the wrapper also needs the bytes the call supplied.
  /// Check both boundaries before discounting any such call as unread.
  void keepObservedCallBytes(const std::map<va_t, va_t> &ArgumentSources,
                             MedStackProjection Projection) {
    std::map<va_t, MedByteMask> Observed;
    for (const auto &S : States)
      for (const auto &[Target, Use] : S.Facts.CallResults)
        if (Use.IntegerBytes)
          Observed[Target] |= Use.IntegerBytes;
    const auto Defined =
        [&](const State &S,
            const std::map<va_t, uint16_t> &Callees) -> uint16_t {
      if (!S.Settles || !S.IntegerResult || !S.Func->ReturnType ||
          S.Func->DoesNotReturn || S.Func->ReturnsNoValue)
        return 0;
      llvm::SmallVector<MedVar, 4> Values;
      for (const auto &Ret : S.Facts.Returns) {
        if (!Ret.Value || Ret.Origin != ReturnRegister::Origin::Definition)
          return 0;
        Values.push_back(*Ret.Value);
      }
      return definedIntegerResultBytes(*S.Func, Img.Arch, Values, Callees);
    };

    // A call cannot justify its own width around a cycle. Establish
    // each inner result with all calls contributing zero known bytes.
    std::map<va_t, uint16_t> Proven;
    std::vector<std::pair<size_t, uint16_t>> Wider;
    for (const auto &[Entry, Mask] : Observed) {
      const auto Target = IndexOf.find(Entry);
      if (Target == IndexOf.end())
        continue;
      const auto &S = States[Target->second];
      const auto &F = *S.Func;
      const auto Low = F.DefinedReturnBytes;
      if (!Low || !S.Settles || !F.ReturnType || F.ReturnType->Size != Low ||
          Low >= TRI.FullRegWidth || !(Mask >> Low) ||
          S.Facts.CallResults.empty())
        continue;
      const uint16_t Width = std::bit_ceil(unsigned(std::bit_width(Mask)));
      if (Width > TRI.FullRegWidth || Defined(S, {}) >= Width)
        continue;
      std::map<va_t, uint16_t> Inputs;
      for (const auto &[Callee, Use] : S.Facts.CallResults) {
        const auto Inner = IndexOf.find(Callee);
        if (Inner == IndexOf.end() || Callee == Entry)
          continue;
        auto [It, New] = Proven.try_emplace(Callee, 0);
        if (New) {
          const State &Body = States[Inner->second];
          if (const auto Bytes = Defined(Body, {}))
            It->second = std::min(Bytes, Body.Func->ReturnType->Size);
        }
        if (It->second)
          Inputs.emplace(Callee, It->second);
      }
      if (!Inputs.empty() && Defined(S, Inputs) >= Width)
        Wider.emplace_back(Target->second, Width);
    }
    // Decide against one snapshot, then recompute the byte demand of
    // every changed wrapper before constructing the call graph.
    for (const auto &[Index, Width] : Wider) {
      auto &S = States[Index];
      auto &F = Result.MedFuncs[S.Function];
      F.DefinedReturnBytes = Width == TRI.FullRegWidth ? 0 : Width;
      F.ReturnType = NdType::makeInt(Width);
      S.Facts = collectFacts(F, TRI, Img, ArgumentSources, nullptr, Projection);
    }
  }

  // The first regparm argument can reach RET in EAX unchanged while another
  // edge leaves scratch data. A join on AMD64 can likewise merge unrelated
  // call clobbers. Only a matching C definition can settle such a return
  // from embedded debug data. Never change the machine projection.
  void bindEmbeddedReturns() {
    if (Dbg || (Img.Arch != Arch::X86 && Img.Arch != Arch::X64) ||
        !Img.hasSection(".debug_aranges") || !isLinuxKernelTypeImage(Img))
      return;
    std::vector<va_t> Entries;
    for (auto [Entry, Index] : IndexOf) {
      const State &S = States[Index];
      // A kernel definition can share a name with a userspace library
      // function. A matching definition outranks that spelling, including
      // for a tail transfer with no independent return instruction.
      if (S.NameOnly && S.Declared == false && settles(*S.Func)) {
        Entries.push_back(Entry);
        continue;
      }
      if (!S.Settles)
        continue;
      // A specialized void definition can consist entirely of tail exits.
      // There need not be a return site to nominate it for the DWARF check.
      if (!constantPropagationParent(S.Func->Name).empty()) {
        Entries.push_back(Entry);
        continue;
      }
      // An i386 callee can overwrite its first argument with a literal
      // used for a machine side effect. That final EAX is not necessarily
      // a result. Ask the same embedded definition that proved the inputs.
      if (Img.Arch == Arch::X86 &&
          Result.CallEntryArgumentCounts.contains(Entry)) {
        Entries.push_back(Entry);
        continue;
      }
      if (llvm::any_of(S.Facts.Returns, [&](const auto &Site) {
            if (Site.Origin == ReturnRegister::Origin::Entry ||
                Site.Origin == ReturnRegister::Origin::Unresolved)
              return true;
            if (!Site.Value || Site.Value->isConst())
              return false;
            const auto Key = keyOf(*Site.Value);
            if (Site.Value->Kind == MedVar::Reg || S.Facts.Phis.count(Key))
              return true;
            // Copy propagation can leave the LOAD temporary of a cleanup
            // POP in place of RAX. A caller may also pop a real result:
            // this nominates a definition, it does not decide its type.
            if (Img.Arch != Arch::X64 || Site.Value->Size != TRI.PointerSize)
              return false;
            const MedOp *Load = S.Facts.Defs.lookup(Key);
            return Load && Load->Opcode == NdOp::LOAD && Load->NumInputs == 1 &&
                   Load->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                   Load->Inputs[0].Kind == MedVar::Reg &&
                   Load->Inputs[0].RegOff == TRI.StackPointer;
          }))
        Entries.push_back(Entry);
    }
    // An omitted callee has no State. Its directly forwarded result is
    // still governed by the same definition as in a joint selection.
    if (Img.Arch == Arch::X86 && !Result.CallEntryArgumentCounts.empty()) {
      for (const auto &[Entry, Count] : Result.CallEntryArgumentCounts)
        if (!IndexOf.contains(Entry))
          Entries.push_back(Entry);
      llvm::sort(Entries);
    }
    for (va_t Entry :
         DWARFDebugContext::embeddedVoidDefinitions(Img, Entries)) {
      Declared.insert_or_assign(Entry, true);
      if (const auto It = IndexOf.find(Entry); It != IndexOf.end()) {
        State &S = States[It->second];
        S.Declared = true;
        S.NameOnly = false;
        S.Settles = false;
      }
    }
  }

  // In a leaf with a normal and an SEH entry into a shared epilogue,
  // ReturnRegisterLookup cannot walk through the dispatch edge. On ARM64
  // RET reads the link, not X0. If no path defines X0, dispatch does not
  // by itself prove an integer result. Still respect a caller reading it.
  bool unwrittenSEHResult(const FunctionFacts &F) const {
    const MedFunc &Func = *F.Func;
    if (Img.Arch != Arch::AArch64 || Img.abiFormat() != BinaryFormat::COFF ||
        F.WritesReturnRegister || !Func.CompleteLiftCoverage ||
        Func.SkippedSSA || !Func.UnsafeIndirectBranchAddresses.empty() ||
        !Func.ExceptionMetadata || !Func.ExceptionMetadata->SEH ||
        Func.ExceptionMetadata->Personality !=
            ExceptionPersonality::CSpecificHandler ||
        Func.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete ||
        entersReturnRegister(Func))
      return false;
    bool Handler = false;
    for (const MedBlock &Block : Func.Blocks) {
      for (const auto &Edge : Block.ExceptionalPreds) {
        if (Edge.Kind != ExceptionalEdgeKind::SEHHandler ||
            !llvm::any_of(Func.ExceptionMetadata->SEH->Scopes,
                          [&](const SEHScopeRecord &Scope) {
                            return Scope.ParseStatus ==
                                       ExceptionParseStatus::Complete &&
                                   Scope.Kind != SEHScopeKind::Finally &&
                                   Scope.HandlerVA &&
                                   Scope.HandlerVA == Block.StartAddr;
                          }))
          return false;
        Handler = true;
      }
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
          return false;
    }
    return Handler;
  }

  bool returnsColdParentWord(const FunctionFacts &F,
                             const FunctionFacts::ReturnSite &Site) const {
    // A cold continuation is not a new C frame. A nonvolatile value
    // explicitly copied into EAX at the parent's exit belongs to the
    // parent, even when copy propagation leaves only RET <entry GPR>.
    const MedVar &V = *Site.Value;
    if (Img.Arch != Arch::X86 || V.Kind != MedVar::Reg || V.SSAVer != 0 ||
        V.Size != TRI.PointerSize || !TRI.isCalleeSaveReg(V.RegOff) ||
        TRI.isFramePointer(V.RegOff) || TRI.isStackPointer(V.RegOff))
      return false;
    const auto &Exit = Site.Block->Ops.back();
    if (Exit.Opcode != NdOp::RETURN || !Exit.NumInputs ||
        Site.Value != &Exit.Inputs[0])
      return false;
    const auto *Part = x86LinuxColdPart(Img, F.Func->Entry);
    return Part && Exit.Addr - Part->Parent < Part->ParentSize;
  }

  /// A narrow use of W0 on entry does not establish that the caller's high
  /// bits were zero. Where a full-width return phi directly carries the
  /// incoming X0, prove the physical register is intact before admitting
  /// those bits in the source parameter. A call or an exceptional edge
  /// can leave an equally undefined SSA input without preserving X0.
  bool returnsIncomingX0(const FunctionFacts &F) {
    const MedFunc &Func = *F.Func;
    if (Img.Arch != Arch::AArch64 ||
        (Img.abiFormat() != BinaryFormat::COFF && !Img.AArch64LinuxKernel) ||
        F.Returns.empty() || F.Phis.empty() || Func.Params.empty() ||
        Func.Params.front().Kind != MedVar::Param ||
        Func.Params.front().RegOff != TRI.IntReturnReg ||
        !Func.Params.front().Size ||
        Func.Params.front().Size >= TRI.FullRegWidth ||
        !Func.CompleteLiftCoverage || Func.IsVariadic || !Func.ReturnType ||
        Func.ReturnType->Size != TRI.FullRegWidth ||
        Func.TypedParams.size() != Func.Params.size() ||
        !Func.TypedParams.front().Type ||
        Func.TypedParams.front().Type->Kind != NdTypeKind::Int ||
        Img.functionHasBytePatch(Func.Entry))
      return false;
    // A separate out-of-range return can set W0 directly. That does not
    // narrow the input needed on the bypass of the joined return. Only
    // the join itself may accept an incoming register, and only after
    // checking its physical predecessors below.
    const FunctionFacts::Join *ReturnJoin = nullptr;
    for (const auto &Exit : F.Returns) {
      if (Exit.Origin != ReturnRegister::Origin::Definition || !Exit.Value ||
          Exit.Value->Kind != MedVar::Reg ||
          Exit.Value->RegOff != TRI.IntReturnReg ||
          Exit.Value->Size != TRI.FullRegWidth)
        return false;
      const auto Key = keyOf(*Exit.Value);
      if (const auto Found = F.Phis.find(Key); Found != F.Phis.end()) {
        if (ReturnJoin || Found->second.Block != Exit.Block ||
            Found->second.Phi->ExceptionalEntry)
          return false;
        ReturnJoin = &Found->second;
        continue;
      }
      const auto Def = F.Defs.find(Key);
      if (Def == F.Defs.end() || Def->second->Opcode == NdOp::CALL ||
          Def->second->Opcode == NdOp::INDIR_CALL ||
          !writesReturnRegister(*Def->second, Def->second->Output, TRI))
        return false;
    }
    if (!ReturnJoin)
      return false;
    const PhiNode &Phi = *ReturnJoin->Phi;
    const auto Incoming = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && V.RegOff == TRI.IntReturnReg &&
             V.Size == TRI.FullRegWidth && V.SSAVer == -1;
    };
    if (llvm::none_of(Phi.Args,
                      [&](const auto &A) { return Incoming(A.second); }))
      return false;
    const LowFunc *Body = lowBody(Func.Entry);
    if (!Body || !Body->hasCompleteLiftCoverage())
      return false;
    std::map<int, const LowBlock *> Blocks;
    for (const LowBlock &B : Body->Blocks)
      if (!Blocks.emplace(B.Id, &B).second)
        return false;
    auto Keeps = [&](const LowBlock &B) {
      if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty())
        return false;
      for (const LowOp &Op : B.Ops) {
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            (Op.Output.isReg() && Op.Output.Offset == TRI.IntReturnReg))
          return false;
        if (Op.Opcode != NdOp::INTRINSIC ||
            lowIntrinsicHasOnlyValueEffects(Op) ||
            lowAArch64AddressLoadShapeIsValid(Op))
          continue;
        // A shrink-wrapped return can sign or authenticate LR on only one
        // path. This preserves X0; it does not make authentication removable.
        if (!Op.Output.isReg() || !TRI.isLinkRegister(Op.Output.Offset) ||
            !lowAArch64PAuthShapeIsValid(Op))
          return false;
      }
      return true;
    };
    // MedIR can fold a jump-only predecessor and renumber the blocks.
    // Match by instruction address, requiring a unique low edge for
    // each incoming arm.
    const auto &Low = *Body;
    const auto Join = llvm::find_if(Low.Blocks, [&](const LowBlock &B) {
      return B.StartAddr == ReturnJoin->Block->StartAddr;
    });
    if (Join == Low.Blocks.end() || !Keeps(*Join) ||
        Join->Preds.size() != Phi.Args.size() || !Join->Succs.empty())
      return false;
    std::map<va_t, const LowBlock *> IncomingEdges;
    for (int Id : Join->Preds) {
      if (!Blocks.count(Id))
        return false;
      const LowBlock *Edge = Blocks.at(Id);
      if (!IncomingEdges.emplace(Edge->StartAddr, Edge).second)
        return false;
      if (Edge->Ops.size() == 1 && Edge->Ops.front().Opcode == NdOp::BRANCH &&
          Edge->Preds.size() == 1 && Edge->Succs.size() == 1 &&
          Blocks.count(Edge->Preds.front()))
        if (!IncomingEdges
                 .emplace(Blocks.at(Edge->Preds.front())->StartAddr, Edge)
                 .second)
          return false;
    }
    std::map<int, va_t> Starts;
    for (const MedBlock &B : Func.Blocks)
      if (!Starts.emplace(B.Id, B.StartAddr).second)
        return false;
    int Remaining = limits::ir::kMaxReturnRegisterWriteSearchBlocks;
    std::set<const LowBlock *> Matched;
    for (const auto &[Id, Arg] : Phi.Args) {
      if (!Starts.count(Id))
        return false;
      auto Match = IncomingEdges.find(Starts.at(Id));
      if (Match == IncomingEdges.end() || !Matched.insert(Match->second).second)
        return false;
      if (!Incoming(Arg))
        continue;
      const LowBlock *B = Match->second;
      while (true) {
        if (Remaining-- == 0 || !Keeps(*B))
          return false;
        if (B->StartAddr == Func.Entry && B->Preds.empty())
          break;
        if (B->Preds.size() != 1 || !Blocks.count(B->Preds.front()))
          return false;
        B = Blocks.at(B->Preds.front());
      }
    }
    return true;
  }

  /// Works out what each path to a return of \p S hands back, once: only a
  /// callee's answer changes it afterwards (ReturnedValue::CalleeResult).
  void summarize(State &S, const MedByteDemand *OmittedBodyDemand) {
    FunctionFacts &F = S.Facts;
    if (S.Settles) {
      ReturnClassification Classification(F.Paths, OmittedBodyDemand);
      const ReturnUse Use =
          OmittedBodyDemand ? ReturnUse::IdlePoll : ReturnUse::Value;
      const bool UnwrittenSEH = unwrittenSEHResult(F);
      for (const auto &Site : F.Returns)
        switch (Site.Origin) {
        case ReturnRegister::Origin::Definition:
        case ReturnRegister::Origin::Entry:
          if (F.ScratchResult)
            F.Paths.push_back(*F.ScratchResult);
          else if (Site.Origin == ReturnRegister::Origin::Entry)
            F.Paths.push_back(
                !entersReturnRegister(*S.Func) ? ReturnedValue::Unwritten
                : F.WritesReturnRegister       ? ReturnedValue::Other
                                               : ReturnedValue::Incoming);
          else if (returnsColdParentWord(F, Site))
            F.Paths.push_back(ReturnedValue::Other);
          else
            classify(F, *Site.Value, Classification, Use, 0);
          break;
        case ReturnRegister::Origin::RestoredPrefix:
          F.Paths.push_back(entersReturnRegister(*S.Func)
                                ? ReturnedValue::Other
                                : ReturnedValue::RestoredPrefix);
          break;
        case ReturnRegister::Origin::VoidCall:
          F.Paths.push_back(ReturnedValue::Nothing);
          break;
        case ReturnRegister::Origin::Runtime:
          F.Paths.push_back(ReturnedValue::RuntimeResult);
          break;
        case ReturnRegister::Origin::Unresolved:
          if (F.ScratchResult) {
            F.Paths.push_back(*F.ScratchResult);
            break;
          }
          if (!Site.Call && UnwrittenSEH) {
            F.Paths.push_back(ReturnedValue::Incoming);
            break;
          }
          // A call whose declared result returns elsewhere (the vector bank)
          // or not at all leaves nothing the function defined there.
          F.Paths.push_back(Site.Call && !resultInIntegerRegister(F, *Site.Call)
                                ? ReturnedValue::Nothing
                                : ReturnedValue::Other);
          break;
        }
      if (Classification.IdlePollRecurs &&
          !idlePollPhisHaveOrigins(F, Classification))
        F.Paths.emplace_back(ReturnedValue::Other);
      // A common write can hide an entire choice behind one classified path.
      if ((F.Returns.size() >= 3 || (F.Paths.size() >= 2 && !F.Phis.empty())) &&
          llvm::any_of(F.Paths, [](const ReturnPath &P) {
            return P.Kind == ReturnedValue::Unwritten ||
                   P.Kind == ReturnedValue::Nothing ||
                   P.Kind == ReturnedValue::CalleeResult;
          }))
        F.SelectsReturnValue = selectsLiteralReturns(F, TRI);
      if (llvm::any_of(F.Paths,
                       [](const ReturnPath &P) {
                         return P.Kind == ReturnedValue::Undefined ||
                                P.Kind == ReturnedValue::Nothing ||
                                P.Kind == ReturnedValue::CalleeResult;
                       }) &&
          llvm::any_of(F.Paths, [](const ReturnPath &P) {
            return P.Kind == ReturnedValue::Other;
          }))
        if (const LowFunc *Low = lowBody(S.Func->Entry))
          F.ComputesReturnValue = computesResultForReturn(*Low, TRI);
      // No ordinary RETURN is not a proof of no return: an external catch
      // funclet can resume its parent and supply a value after attachment.
      // Use the shared proof, which includes exceptional edges and missing
      // handlers.
      if (F.Paths.empty())
        F.NeverReturns = S.Func->DoesNotReturn ||
                         hasProvenNoReturnExit(*S.Func, Img.Arch, &Img);
      // Asked only where it decides an answer: of a function without
      // stack results in an image whose compiled code follows the stack ABI.
      if (const auto &Go = Img.ExceptionMetadata.GoModule;
          S.Func->StackArgumentsOnly && S.Func->GoStackResults.empty() && Go &&
          Go->StackArguments)
        F.LeavesItsStack = goLeavesItsStack(*S.Func, Img.Arch, Img.abiFormat());
    }
    for (const MedOp *Call : F.UnreadCalls) {
      const ReturnPath Path = callPath(F, *Call);
      if (Path.Kind == ReturnedValue::Undefined ||
          Path.Kind == ReturnedValue::Nothing ||
          Path.Kind == ReturnedValue::CalleeResult)
        F.UnreadResults.emplace_back(Call->Output, Path);
    }
    F.UnreadCalls = {};
    F.Defs = ValueMap<const MedOp *>();
    F.IntrinsicOutputDefs = ValueMap<const MedOp *>();
    F.VoidCallClobbers.clear();
    F.RuntimeResults.clear();
    F.Phis = decltype(F.Phis)();
    S.Scrubbed = S.Settles && clearsEveryResult(F);
    F.Returns = {};
  }

  /// A call that returns no value leaves no result to read, and the C shows
  /// a read of one as unknown.  Where an operation reads such a result but
  /// nothing depends on a byte of it (MedByteDemand), the operation reads zero
  /// instead: the bytes it took from the result reach nothing.
  void zeroUnreadResults() {
    for (State &S : States) {
      ValueMap<bool> Unread;
      for (const auto &[Value, Path] : S.Facts.UnreadResults)
        if (Path.Kind != ReturnedValue::CalleeResult ||
            States[Path.Callee].NoValue)
          Unread.try_emplace(keyOf(Value), true);
      if (Unread.empty())
        continue;
      for (MedBlock &Block : Result.MedFuncs[S.Function].Blocks)
        for (MedOp &Op : Block.Ops) {
          if (Op.Opcode == NdOp::RETURN)
            continue;
          for (uint8_t I = 0; I < Op.NumInputs; ++I)
            if (!Op.Inputs[I].isConst() && Unread.count(keyOf(Op.Inputs[I])))
              Op.Inputs[I] = MedVar::makeConst(0, Op.Inputs[I].Size);
        }
    }
  }

  /// Whether \p S hands back nothing a caller could read whatever its
  /// returns hold: it returns no value, or returns one in another register.
  static bool handsBackNothing(const State &S) {
    return S.NoValue || !S.IntegerResult;
  }

  /// Marks each function whose result something reads while the assumption
  /// stands: a caller reads it, or hands it back and is taken to return a
  /// value, or hands it back and has its own result read.
  void passReadsDown() {
    std::vector<unsigned> Work;
    for (size_t I = 0; I < States.size(); ++I) {
      State &S = States[I];
      S.ReadDown = llvm::any_of(S.Callers, [&](const Caller &C) {
        return C.Use.Read || (C.Use.Returned && !States[C.Index].Assumed);
      });
      if (S.ReadDown)
        Work.push_back(static_cast<unsigned>(I));
    }
    while (!Work.empty()) {
      const unsigned Reader = Work.back();
      Work.pop_back();
      // What is read of a function that returns in another register is not
      // the integer register it hands back.
      if (!States[Reader].IntegerResult)
        continue;
      for (unsigned Callee : States[Reader].HandsBack)
        if (!States[Callee].ReadDown) {
          States[Callee].ReadDown = true;
          Work.push_back(Callee);
        }
    }
  }

  /// Settles which of \p Candidates return no value, from the paths up: a
  /// function joins once its own paths, the callees already settled and the
  /// callers that read it show it.  An answer changes what the callers that
  /// hand the function's result back return and what the callees whose
  /// result it hands back are read by.
  void ground(const std::vector<unsigned> &Candidates) {
    for (unsigned I : Candidates)
      States[I].NoValue = States[I].Shown = false;
    std::vector<unsigned> Work(Candidates.rbegin(), Candidates.rend());
    while (!Work.empty()) {
      State &S = States[Work.back()];
      Work.pop_back();
      if (!S.Settles)
        continue;
      const Answer Now = answer(S);
      if (Now.NoValue == S.NoValue && Now.Shown == S.Shown)
        continue;
      S.NoValue = Now.NoValue;
      S.Shown = Now.Shown;
      for (unsigned Reader : S.PathCallers)
        Work.push_back(Reader);
      for (unsigned Callee : S.HandsBack)
        Work.push_back(Callee);
    }
  }

  /// Whether what \p Func returns may be what the integer return register
  /// holds.  Not where its result is a floating-point or vector value on a
  /// target that returns those in a register of their own (x86-64 XMM0,
  /// AArch64 V0): a return of such a function hands the integer register
  /// back as the last call left it (`sqlite3_column_double` after
  /// `sqlite3_mutex_leave`), which reads nothing.
  /// Whether the AArch64 call \p Call hands its result back in the integer
  /// return register, as its declaration says: its bound source signature,
  /// else the debug information of its callee or the program's prototype of
  /// the import it reaches. Not where it returns nothing, a floating or
  /// vector value or an HFA, which AArch64 returns in the vector bank; yes
  /// where nothing declares it.
  bool resultInIntegerRegister(const FunctionFacts &F,
                               const MedOp &Call) const {
    TypeRef Result;
    if (Call.SourceCallHint) {
      Result = Call.SourceCallHint->Signature.ReturnType;
    } else if (Dbg && Call.NumInputs >= 1) {
      const CallAddress Address = callAddressOf(*F.Func, Call, F.Defs);
      if (Address.Target)
        if (const auto Debug = Dbg->resolveFunction(*Address.Target);
            Debug && Debug->Addr == *Address.Target)
          Result = Debug->ReturnType;
      if (!Result)
        if (const Import *Imp =
                importAt(Address.Target ? *Address.Target
                                        : Address.Slot.value_or(InvalidVA)))
          if (const std::optional<FunctionSym> Declared = Dbg->resolvePrototype(
                  cNameOfStatedName(Imp->Name, Img.Format, Img.Arch).str()))
            Result = Declared->ReturnType;
    }
    if (!Result)
      return true;
    if (Result->Kind == NdTypeKind::Void || Result->Kind == NdTypeKind::Float ||
        Result->Kind == NdTypeKind::Vector)
      return false;
    if (Result->Kind != NdTypeKind::Struct || Result->IsEnum ||
        Result->Passing != NdRecordPassing::ByValue)
      return true;
    const auto Leaves = aapcs64FloatingAggregate(Result);
    return !Leaves || Leaves->empty();
  }

  bool returnsInIntegerRegister(const MedFunc &Func) const {
    if (Img.Arch != Arch::X64 && Img.Arch != Arch::AArch64)
      return true;
    TypeRef Type = Func.ReturnType;
    if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType)
      Type = Func.SourceTypeHint->ReturnType;
    else if (Dbg)
      if (const auto Debug = Dbg->resolveFunction(Func.Entry);
          Debug && Debug->ReturnType)
        Type = Debug->ReturnType;
    return !Type || (Type->Kind != NdTypeKind::Float &&
                     Type->Kind != NdTypeKind::Vector);
  }

  // These definitions return void, but their parameter lists are not
  // stable. IMA hooks can receive a user namespace or an idmap. The
  // per-CPU allocator writes the offset and length through pointers;
  // a specialized clone can drop inputs, not return the scan cursor.
  static bool linuxVoidDefinition(llvm::StringRef Name) {
    if (Name == "ima_post_create_tmpfile" || Name == "ima_inode_post_setattr" ||
        Name == "pcpu_next_fit_region")
      return true;
    // arch/x86/kernel/nmi.c: the reason byte consumed by OUT is not a
    // result. GCC can split off the body after the early handler check.
    // The return type is stable; do not prescribe the clone's inputs.
    const auto [Parent, Part] = Name.rsplit(".part.");
    const auto Owner = !Part.empty() && Part.find_first_not_of("0123456789") ==
                                            llvm::StringRef::npos
                           ? Parent
                           : Name;
    if (Owner == "pci_serr_error" || Owner == "io_check_error" ||
        Owner == "unknown_nmi_error")
      return true;
    return constantPropagationParent(Name) == "pcpu_next_fit_region";
  }

  /// Whether \p Func's declaration says it returns nothing, as the C
  /// writers read it: a bound source signature, else debug information, else
  /// the target ABI/runtime prototype of an unpatched definition. None when
  /// nothing declares it.
  std::optional<bool> declaredNoValue(const MedFunc &Func,
                                      bool &NameOnly) const {
    if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType)
      return Func.SourceTypeHint->ReturnType->Kind == NdTypeKind::Void;
    if (Dbg)
      if (const auto Debug = Dbg->resolveFunction(Func.Entry);
          Debug && Debug->ReturnType)
        return Debug->ReturnType->Kind == NdTypeKind::Void;
    const bool Termination = TerminationHandlers.contains(Func.Entry);
    const bool Filter = ExceptionFilters.contains(Func.Entry);
    if (isMsvcDestructorName(Func.Name) || (Termination && !Filter) ||
        (CxxUnwindFunclets.contains(Func.Entry) && !Filter))
      return true;
    if (Filter && !Termination)
      return false;
    // The program's prototype of a definition is resolveFunction's, which
    // refuses one an alias the linker folded with it contradicts (KeClearEvent
    // and KeResetEvent): the name alone does not choose between them.
    if (!Img.functionHasBytePatch(Func.Entry)) {
      if (isX86LinuxPreemptDefinition(Img, Func.Entry, Func.Name))
        return true;
      if ((Img.Arch == Arch::X86 || Img.Arch == Arch::X64) &&
          (x86LinuxVoidParameters(Func.Name, Img.Arch) ||
           (Img.X86LinuxSites && Img.X86LinuxSites->isVoidLogger(Func.Entry)) ||
           linuxVoidDefinition(Func.Name)) &&
          isLinuxKernelTypeImage(Img)) {
        const auto *S = Img.findSymbolAt(Func.Entry);
        if (S && S->Name == Func.Name && S->IsFunc && S->Size &&
            !S->IsBoundaryGuess && S->Origin == NameOrigin::Stated &&
            Img.isCodeRange(S->Addr, S->Size))
          return true;
      }
      // ARM PLT stubs may be lifted as anonymous functions. The final
      // load into pc can address the slot through ip, without a constant
      // operand for callAddressOf. Use the loader's exact stub identity.
      if (Img.Arch == Arch::ARM && Img.Format == BinaryFormat::ELF)
        if (const Import *Stub = Img.findImportStubAt(Func.Entry))
          if (auto None = namedNoValue(Stub->Name))
            return None;
      auto Result = namedNoValue(Func.Name, /*ByProgramPrototype=*/false);
      NameOnly = Result.has_value();
      return Result;
    }
    return std::nullopt;
  }

  /// Whether a routine called \p Name returns nothing by its prototype, the
  /// libc tables' or, with \p ByProgramPrototype, one the program's types
  /// declare, or as an MSVC destructor.  None when none knows it.
  std::optional<bool> namedNoValue(llvm::StringRef Name,
                                   bool ByProgramPrototype = true) const {
    if (Name.empty())
      return std::nullopt;
    if (isMsvcDestructorName(Name))
      return true;
    // The generic and AArch64 ELF C++ ABIs declare these as void. ARM32
    // and Apple ARM64 instead have a machine `this` result; leave those to
    // their own contracts. A substring such as D1 in a normal name is not
    // a destructor: require a complete mangling parse.
    if (Img.Format == BinaryFormat::ELF &&
        (Img.Arch == Arch::AArch64 || Img.Arch == Arch::X64 ||
         Img.Arch == Arch::X86) &&
        isItaniumConstructorOrDestructor(Name))
      return true;
    const std::string CName =
        cNameOfStatedName(Name, Img.Format, Img.Arch).str();
    if (const std::optional<bool> Returns =
            libc::libcReturnsValue(CName, libc::libcVariantOf(Img)))
      return !*Returns;
    if (Dbg && ByProgramPrototype)
      if (const std::optional<FunctionSym> Declared =
              Dbg->resolvePrototype(CName);
          Declared && Declared->ReturnType)
        return Declared->ReturnType->Kind == NdTypeKind::Void;
    return std::nullopt;
  }

  /// Whether this settles the function's return type: an integer one the lift
  /// inferred, not a declaration's, a floating-point or an aggregate one.
  static bool settles(const MedFunc &Func) {
    return !Func.SourceTypeHint && !Func.SourceParametersBound &&
           Func.MultiReturn.empty() && !Func.FPReturnViaX87 &&
           (!Func.ReturnType || Func.ReturnType->Kind == NdTypeKind::Int);
  }

  /// A tail forwarder can lack its own stores. Give a proven omitted
  /// writer the same conditional answer as a selected writer: a read of
  /// X0, including one through a chain of callers, still takes precedence.
  void bindOmittedStorage() {
    if (!Img.AArch64LinuxKernel || !Result.OmittedCallees)
      return;
    llvm::SmallDenseSet<va_t, 4> Targets;
    for (const MedFunc &Caller : Result.MedFuncs)
      for (const auto &Call : Caller.CallInfos)
        if (Call.IndirectResultArgument && !Call.IsIndirect &&
            !Call.SourceCallHint && !Call.SourceCalleeType &&
            !Call.ArgumentsFromPrototype && !Call.Args.empty() &&
            Call.Args.back().Kind != MedVar::Unspecified)
          Targets.insert(Call.TargetAddr);
    if (Targets.empty())
      return;
    for (const auto &Body : Result.OmittedCallees->Bodies) {
      const MedFunc &F = *Body;
      bool NameOnly = false;
      if (!Targets.contains(F.Entry) || IndexOf.contains(F.Entry) ||
          !settles(F) || declaredNoValue(F, NameOnly) ||
          !ReturnRegisterLookup(F, TRI, Img).returnsInStorage(nullptr))
        continue;
      IndexOf.emplace(F.Entry, States.size());
      State &S = States.emplace_back();
      S.Func = &F;
      S.Settles = true;
      S.Facts.Paths.emplace_back(ReturnedValue::Scratch);
    }
  }

  /// The import a call reaches through \p Slot or the stub at it, if any.
  const Import *importAt(va_t Address) const {
    if (const Import *Imp = Img.findImportAt(Address))
      return Imp;
    return Img.findImportStubAt(Address);
  }

  /// What the call \p Call hands back: nothing defined where it does not
  /// return or its callee is declared to return none, a value where the
  /// callee is declared to return one, and the callee's own answer where
  /// this pass settles it.
  ReturnPath callPath(const FunctionFacts &F, const MedOp &Call) const {
    const auto Known = [](bool NoValue) {
      return ReturnPath(NoValue ? ReturnedValue::Nothing
                                : ReturnedValue::Other);
    };
    // A call that does not return leaves nothing, and shows nothing of the
    // function: no return follows it.
    if (Call.DoesNotReturn)
      return ReturnPath(ReturnedValue::Undefined);
    if (Call.NumInputs < 1)
      return Known(false);
    const CallAddress Address = callAddressOf(*F.Func, Call, F.Defs);
    std::optional<va_t> Target = Address.Target, Slot = Address.Slot;
    // A call through the stub or slot of an import the loader starts at
    // this image's own routine calls that routine, as the C prints it.
    if (const std::optional<va_t> Own =
            ownRoutineOf(Img, Result.callArgumentSources(), Address)) {
      Target = Own;
      Slot.reset();
    }
    // A callee's declaration decides, then what its name says, then what
    // this pass settled for it; the program's prototype of a definition is
    // its declaration's.  One this pass does not decompile is declared as the
    // C writers read it, by the debug information or a prototype of its
    // name: the call they print returns nothing then.
    if (Target) {
      const auto Function = IndexOf.find(*Target);
      if (const auto Declaration = Declared.find(*Target);
          Declaration != Declared.end())
        return Known(Declaration->second);
      if (Dbg && Function == IndexOf.end())
        if (const auto Debug = Dbg->resolveFunction(*Target);
            Debug && Debug->Addr == *Target && Debug->ReturnType)
          return Known(Debug->ReturnType->Kind == NdTypeKind::Void);
      if (const auto Name = Names.find(*Target);
          Name != Names.end() && !Img.functionHasBytePatch(*Target))
        if (const std::optional<bool> None =
                namedNoValue(Name->second, /*ByProgramPrototype=*/false))
          return Known(*None);
      if (GuardTails.contains(&Call))
        return Known(true);
      // A function whose type is not this pass's to settle returns a value.
      if (Function != IndexOf.end())
        return States[Function->second].Settles
                   ? ReturnPath(ReturnedValue::CalleeResult,
                                static_cast<unsigned>(Function->second))
                   : Known(false);
    }
    if (const Import *Imp =
            importAt(Target ? *Target : Slot.value_or(InvalidVA)))
      return Known(namedNoValue(Imp->Name).value_or(false));
    // A loaded GOT slot names its import through the canonical storage view
    // (`mov rax, [slot]; jmp rax`).
    if (Slot) {
      const ImportStorageSlotCollection Storage =
          Img.collectImportStorageSlot(*Slot);
      if (const auto It = Storage.Slots.find(*Slot);
          It != Storage.Slots.end() && !Storage.Conflicts.count(*Slot) &&
          It->second.Addend == 0)
        return Known(namedNoValue(It->second.Name).value_or(false));
    }
    return ReturnPath(ReturnedValue::UnknownCall);
  }

  /// The numbers the i386 PC-rooted proof gives the values of the function
  /// last asked about (MedToHighConverter::i386PcRootedNumbers).
  mutable const MedFunc *PcRootedFunc = nullptr;
  mutable std::map<VarKey, uint32_t> PcRootedNumbers;

  /// How \p Value is the linked GOT's address that an authenticated i386
  /// get-PC sequence computes (`call 1f; 1: pop %eax; add $GOT-1b, %eax`),
  /// the base the function addresses its data from: computed from the PC
  /// alone, or reloaded from a frame slot every write of which stores it.
  enum class GOTAddressKind : uint8_t { None, Computed, Reloaded };
  GOTAddressKind i386GOTAddress(const FunctionFacts &F,
                                const MedVar &Value) const {
    if (Img.Arch != Arch::X86 || !F.Func || F.Func->I386GetPcModels.empty())
      return GOTAddressKind::None;
    const std::optional<va_t> GOT = Img.linkedI386GlobalOffsetTable();
    if (!GOT)
      return GOTAddressKind::None;
    const std::optional<uint64_t> Folded = foldI386PicAddress(
        *F.Func, Value, [&](const MedVar &Each) -> const MedOp * {
          const auto Def = F.Defs.find(keyOf(Each));
          return Def == F.Defs.end() ? nullptr : Def->second;
        });
    if (Folded)
      return uint32_t(*Folded) == uint32_t(*GOT) ? GOTAddressKind::Computed
                                                 : GOTAddressKind::None;
    // clang -O0 spills the GOT address and reloads it: the reload is the
    // address by the proof the HighIR route reads it with.
    if (PcRootedFunc != F.Func) {
      PcRootedFunc = F.Func;
      PcRootedNumbers =
          MedToHighConverter::i386PcRootedNumbers(*F.Func, Img.Arch, &Img);
    }
    const auto Number = PcRootedNumbers.find(varKey(Value));
    return Number != PcRootedNumbers.end() && Number->second == uint32_t(*GOT)
               ? GOTAddressKind::Reloaded
               : GOTAddressKind::None;
  }

  /// An omitted arm64 Linux idle poll can leave an address or trace test
  /// operand in x0. The value must have a use independent of the return.
  /// Only full-width writes qualify. A normal copy or w0 write can still
  /// install a result, even if the value it reads had other uses.
  bool isIdlePollScratch(const FunctionFacts &F, const MedVar &Value,
                         const MedOp &Op, const MedByteDemand &Demand) const {
    if (Value.Kind != MedVar::Reg || Value.RegOff != TRI.IntReturnReg ||
        Value.Size != TRI.FullRegWidth)
      return false;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
      const MedVar &Input = Op.Inputs[0];
      // A tracepoint range check can leave its relocated address in x0.
      // Propagation folds the address arithmetic to a COPY but retains
      // its provenance. A scalar with the same bits is not an address.
      if (Input.isConst() && Input.Size == Value.Size &&
          isExactAddressProvenance(Input.Provenance))
        return Demand.reads(Value);
      // GCC can hoist the trace address to a kept register. The
      // indexed load still reads that definition, while only the
      // machine return sees its full-width copy in x0.
      if (Input.Kind == MedVar::Reg && Input.Size == Value.Size) {
        const auto Def = F.Defs.find(keyOf(Input));
        if (Def != F.Defs.end() && Def->second->Opcode == NdOp::COPY &&
            Def->second->NumInputs == 1) {
          const auto &Base = Def->second->Inputs[0];
          return Base.isConst() && Base.Size == Value.Size &&
                 isExactAddressProvenance(Base.Provenance) &&
                 Demand.reads(Input);
        }
      }
      // A load through a lifter temporary can have its other uses
      // propagated to that temporary. Only accept the load's own copy.
      if (Input.Kind != MedVar::Temp || Input.Size != Value.Size)
        return false;
      const auto Def = F.Defs.find(keyOf(Input));
      return Def != F.Defs.end() && Def->second->Addr == Op.Addr &&
             Def->second->Opcode == NdOp::LOAD && Demand.reads(Input);
    }
    return (Op.Opcode == NdOp::LOAD || return_contract::isScalarShift(Op) ||
            (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
             Op.Inputs[0].isConst() &&
             static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
                 Intrinsic::Mrs)) &&
           Demand.reads(Value);
  }

  /// Each PHI in a loop-carried return must reach a non-PHI origin. Start
  /// with directly supplied values and follow users through the forwarding
  /// graph. The ordinary classification checks what the origins can return.
  static bool idlePollPhisHaveOrigins(const FunctionFacts &F,
                                      const ReturnClassification &C) {
    llvm::SmallPtrSet<const PhiNode *, 8> Seen, WithOrigin;
    llvm::SmallDenseMap<const PhiNode *, llvm::SmallVector<const PhiNode *, 2>,
                        8>
        Users;
    llvm::SmallVector<const PhiNode *, 8> Work;
    const auto AddOrigin = [&](const PhiNode *Phi) {
      if (WithOrigin.insert(Phi).second)
        Work.push_back(Phi);
    };
    for (const auto &[View, Visit] : C.Visits) {
      if (!Visit.Completed[static_cast<size_t>(ReturnUse::IdlePoll)].any())
        continue;
      const auto At = F.Phis.find(View.first);
      if (At == F.Phis.end())
        continue;
      const auto &[Phi, Block] = At->second;
      if (!Seen.insert(Phi).second)
        continue;
      if (!Block->ExceptionalPreds.empty() ||
          !hasCompleteOrdinaryPhiInputs(
              *Block, *Phi, {Block->Preds.begin(), Block->Preds.end()}))
        return false;
      for (const auto &[Pred, Arm] : Phi->Args) {
        (void)Pred;
        const auto From = F.Phis.find(keyOf(Arm));
        if (From == F.Phis.end())
          AddOrigin(Phi);
        else
          Users[From->second.Phi].push_back(Phi);
      }
    }
    while (!Work.empty()) {
      if (const auto It = Users.find(Work.pop_back_val()); It != Users.end())
        for (const PhiNode *User : It->second)
          AddOrigin(User);
    }
    return WithOrigin.size() == Seen.size();
  }

  /// Record the possible return values. A deliberateness query evaluates the
  /// same graph without contributing paths to the function's return contract.
  /// Only that query uses the Boolean result.
  bool classify(const FunctionFacts &F, const MedVar &Value,
                ReturnClassification &Classification, ReturnUse Use,
                unsigned Depth) const {
    if (Value.isConst())
      return Classification.record(Use, ReturnedValue::Deliberate);
    if (Value.Kind == MedVar::Unspecified)
      return Classification.record(Use, ReturnedValue::Undefined);
    const auto Key = keyOf(Value);
    if (Depth > ReturnClassification::MaxDepth)
      return classifyValue(F, Value, Key, Classification, Use, Depth);

    // Only a full-width x0 read can still be idle-poll scratch.
    const ReturnClassification::ViewKey View{Key, Value.Size};
    const size_t Context = static_cast<size_t>(Use);
    auto &Visit = Classification.Visits[View];
    if (Visit.Active) {
      // Idle-poll recursion follows only PHI inputs. Check the origins
      // of that forwarding graph once all alternatives are known.
      if (Use == ReturnUse::IdlePoll) {
        Classification.IdlePollRecurs = true;
        return false;
      }
      return Classification.record(Use, ReturnedValue::Other);
    }
    if (Visit.Completed[Context][Depth])
      return Use == ReturnUse::DeliberateTest && Visit.Deliberate[Depth];
    Visit.Active = true;
    const bool Deliberate =
        classifyValue(F, Value, Key, Classification, Use, Depth);
    // Descending through a value can grow the map.
    auto &Result = Classification.Visits.find(View)->second;
    Result.Active = false;
    Result.Completed[Context][Depth] = true;
    if (Use == ReturnUse::DeliberateTest)
      Result.Deliberate[Depth] = Deliberate;
    return Deliberate;
  }

  bool classifyValue(const FunctionFacts &F, const MedVar &Value,
                     const ValueKey &Key, ReturnClassification &Classification,
                     ReturnUse Use, unsigned Depth) const {
    const auto Record = [&](ReturnPath Path) {
      return Classification.record(Use, Path);
    };
    if (!F.VoidCallClobbers.empty() && F.VoidCallClobbers.count(Key)) {
      return Record(ReturnedValue::Nothing);
    }
    if (F.RuntimeResults.count(Key))
      return Record(ReturnedValue::RuntimeResult);
    // What a stack protector check leaves in the register shows the
    // function means no value: a compiler makes the check there only where
    // the register holds no result.
    if (F.StackGuard.holds(Value))
      return Record(Img.Arch == Arch::ARM ? ReturnedValue::ARMGuard
                                          : ReturnedValue::Unwritten);
    // The GOT address computed from the PC is nothing the function means.
    switch (i386GOTAddress(F, Value)) {
    case GOTAddressKind::Computed:
      return Record(ReturnedValue::Undefined);
    case GOTAddressKind::Reloaded:
      return Record(ReturnedValue::ReloadedGOTAddress);
    case GOTAddressKind::None:
      break;
    }
    // The parameter that arrived in the return register, handed back by a
    // function that never writes the register: Go passes its first argument
    // there, and a function with no result returns with it as it came.
    if (Value.Kind == MedVar::Param && Value.RegOff == TRI.IntReturnReg &&
        !F.WritesReturnRegister) {
      return Record(ReturnedValue::Incoming);
    }
    if (Value.Kind == MedVar::Param || Depth > ReturnClassification::MaxDepth)
      return Record(ReturnedValue::Other);
    if (const auto Phi = F.Phis.find(Key); Phi != F.Phis.end()) {
      const auto &Arms = Phi->second.Phi->Args;
      if (Arms.empty())
        return Record(ReturnedValue::Other);
      for (const auto &[Predecessor, Arm] : Arms) {
        // Account for both PHIs and the select. Do not cache a constrained
        // result as the classification of the inner PHI on unrelated paths.
        if (Use == ReturnUse::Value && !Classification.OmittedBodyDemand &&
            Depth + 3 <= ReturnClassification::MaxDepth)
          if (const auto *Input =
                  guardedReturnInput(F, Phi->second, Predecessor, Arm,
                                     /*RequireAvailable=*/false)) {
            classify(F, *Input, Classification, Use, Depth + 3);
            continue;
          }
        if (!classify(F, Arm, Classification, Use, Depth + 1) &&
            Use == ReturnUse::DeliberateTest)
          return false;
      }
      return true;
    }
    // A residual SMCCC status in X0/R0 needs caller demand. Returning a
    // different bound output requires an explicit transfer to X0/R0,
    // including MOV W0,W1 after the wrapper has tested the status.
    if (const auto Bound = F.IntrinsicOutputDefs.find(Key);
        Bound != F.IntrinsicOutputDefs.end() && Bound->second->NumInputs >= 1 &&
        Bound->second->Inputs[0].isConst() &&
        intrinsicReturnsSmcccResults(
            static_cast<Intrinsic>(Bound->second->Inputs[0].ConstVal))) {
      const auto &Outputs = Bound->second->IntrinsicOutputs;
      if (Outputs.size() == kSmcccResultCount && keyOf(Outputs.front()) != Key)
        return Record(ReturnedValue::Other);
      return Record(ReturnedValue::SystemCallResult);
    }
    const auto Def = F.Defs.find(Key);
    if (Def == F.Defs.end() ||
        (Def->second->Opcode == NdOp::COPY && Def->second->NumInputs == 1 &&
         keyOf(Def->second->Inputs[0]) == Key)) {
      // A register as the function entered it: no value, unless a
      // parameter arrives in it.  Only the return register itself shows the
      // function means none: another register's entry value was copied
      // there, by code whose reason this pass does not know.  A parameter
      // that arrived in the return register of a function that never writes
      // it is a value where a caller reads it.  A join's arm no write
      // reaches names that value at version -1 where no entry seed defines
      // version 0, as in a function that takes no parameter there.
      if (Value.Kind != MedVar::Reg ||
          (Value.SSAVer != 0 && Value.SSAVer != -1)) {
        return Record(ReturnedValue::Other);
      }
      // The frame pointer Go code was entered with is its caller's frame,
      // which Go keeps on amd64 and arm64: `runtime.getfp` is `mov rax,
      // rbp; ret`, and its callers walk the frames from what it returns.
      if (TRI.FramePointer && TRI.isFramePointer(Value.RegOff) &&
          isGoCode(Img, F.Func->Entry)) {
        return Record(ReturnedValue::Other);
      }
      const bool Parameter = llvm::any_of(F.Func->Params, [&](const MedVar &P) {
        return P.RegOff == Value.RegOff;
      });
      const bool ReturnRegister = Value.RegOff == TRI.IntReturnReg;
      return Record(Parameter        ? ReturnRegister && !F.WritesReturnRegister
                                           ? ReturnedValue::Incoming
                                           : ReturnedValue::Other
                    : ReturnRegister ? ReturnedValue::Unwritten
                                     : ReturnedValue::Undefined);
    }
    const MedOp &Op = *Def->second;
    if (Use == ReturnUse::IdlePoll &&
        isIdlePollScratch(F, Value, Op, *Classification.OmittedBodyDemand)) {
      // The proof still needs a separate exit with an unwritten register
      // or the clobber of a void call.
      return Record(ReturnedValue::Undefined);
    }
    if (isComparison(Op.Opcode)) {
      return Record(ReturnedValue::Deliberate);
    }
    const ReturnUse InputUse =
        Use == ReturnUse::IdlePoll ? ReturnUse::Value : Use;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      if (Op.NumInputs >= 1) {
        return classify(F, Op.Inputs[0], Classification, InputUse, Depth + 1);
      }
      break;
    case NdOp::SUBBYTES:
      // The low bytes of what a path hands back.
      if (Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
          Op.Inputs[1].ConstVal == 0) {
        return classify(F, Op.Inputs[0], Classification, InputUse, Depth + 1);
      }
      break;
    case NdOp::CONCAT: {
      // A narrow value merged into the register (a setcc byte over the rest
      // of RAX) is what a narrow return reads.
      if (Op.NumInputs != 2)
        break;
      return Record(classify(F, Op.Inputs[1], Classification,
                             ReturnUse::DeliberateTest, Depth + 1)
                        ? ReturnedValue::Deliberate
                        : ReturnedValue::Other);
    }
    case NdOp::SELECT: {
      if (Op.NumInputs != 3)
        break;
      const bool Deliberate = classify(F, Op.Inputs[1], Classification,
                                       ReturnUse::DeliberateTest, Depth + 1) &&
                              classify(F, Op.Inputs[2], Classification,
                                       ReturnUse::DeliberateTest, Depth + 1);
      return Record(Deliberate ? ReturnedValue::Deliberate
                               : ReturnedValue::Other);
    }
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
      // A local unwind or a `__finally` body's `call` leaves whatever it
      // leaves: no value the function means unless a caller reads it.
      if (F.Func->RegistrationStates && F.Func->RegistrationStates->Display &&
          F.Func->RegistrationStates->Display->NoValueCalls.count(Op.Addr)) {
        return Record(ReturnedValue::Incoming);
      }
      return Record(callPath(F, Op));
    case NdOp::INTRINSIC: {
      // An instruction run for its effect (a fence, a breakpoint) or one C
      // has no name for leaves no value the function means; the x64 debug
      // service returns its status, an x87 state read (fnstsw, fnstcw) the
      // state, and `str`, `sldt` or `smsw` and a system register's read the
      // register it reads.  A system call writes its result whatever the
      // function means.
      const Intrinsic Id = Op.NumInputs >= 1 && Op.Inputs[0].isConst()
                               ? static_cast<Intrinsic>(Op.Inputs[0].ConstVal)
                               : Intrinsic::None;
      if (intrinsicReturnsSystemCallResult(Id)) {
        return Record(ReturnedValue::SystemCallResult);
      }
      if (const auto E = spu::effect(Id))
        return Record(E->ResultBytes &&
                              spuEffectMedShapeIsValid(Op, Img.Arch, *E)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      if (const auto D = ppc::fixedPoint(Id)) {
        return Record(powerPCFixedPointMedShapeIsValid(Op, Img.Arch, *D)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      }
      // An atomic read or conditional store can return its old value or
      // status through the integer result register. A fence has no result.
      if (integer_memory::owns(Id)) {
        const auto Form =
            Op.NumInputs >= 2 && Op.Inputs[1].isConst()
                ? integer_memory::form(Img.Arch, Id, Op.Inputs[1].ConstVal)
                : std::nullopt;
        return Record(Form && Op.Output.Size &&
                              Form->matchesSignature(Op.NumInputs,
                                                     Op.Output.Size,
                                                     TRI.FullRegWidth)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      }
      if (Id == Intrinsic::ArmGBASqrt)
        return Record(Img.ARMGameBoyAdvance && gbaSqrtMedShapeIsValid(Op)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      if (Id == Intrinsic::ArmGBAUnspecified)
        return Record(ReturnedValue::Undefined);
      if (gba::isDivision(Id))
        return Record(Img.ARMGameBoyAdvance && gbaDivisionMedShapeIsValid(Op)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      if (Id == Intrinsic::Arm7Ldrsh)
        return Record(Img.Arch == Arch::ARM && arm7LdrshMedShapeIsValid(Op)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      if (const auto Roles = intrinsicMemoryAccessRoles(Id)) {
        // An exclusive load and a scalar LSE operation return memory bits.
        // A store-exclusive instead returns the status of its attempted write.
        bool Defined = false;
        if (Img.Arch == Arch::AArch64 && Op.NumInputs == Roles->NumInputs &&
            Op.Inputs[Roles->AccessSize].isConst()) {
          const auto Width = Op.Inputs[Roles->AccessSize].ConstVal;
          Defined = Width != 0 && Width <= 16 && llvm::isPowerOf2_64(Width) &&
                    Op.Inputs[Roles->Address].Size == TRI.PointerSize &&
                    Op.Output.Size == (Roles->ReturnsMemoryValue ? Width : 4) &&
                    (!Roles->StoredValue ||
                     Op.Inputs[Roles->StoredValue].Size == Width);
        }
        return Record(Defined ? ReturnedValue::Other
                              : ReturnedValue::Undefined);
      }
      // A merge read both observes memory and defines a scalar result. An
      // unpredictable result must also remain observable so its backend can
      // reject it, rather than silently changing the function to void.
      if (Op.Output.Size && mipsScalarMedShapeIsValid(Op, Img.Arch)) {
        return Record(ReturnedValue::Other);
      }
      if (isAArch64PAuthIntrinsic(Id) || aarch64CPAOperation(Id) ||
          isAArch64PAuthLoadIntrinsic(Id) ||
          isAArch64WritebackMemoryIntrinsic(Id) ||
          isAArch64AddressMemoryIntrinsic(Id)) {
        return Record(Img.Arch == Arch::AArch64 &&
                              (aarch64PAuthMedShapeIsValid(Op) ||
                               aarch64CPAMedShapeIsValid(Op) ||
                               aarch64PAuthLoadMedShapeIsValid(Op) ||
                               aarch64WritebackMemoryMedShapeIsValid(Op) ||
                               aarch64AddressLoadMedShapeIsValid(Op))
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      }
      if (isX86DescriptorStateIntrinsic(Id)) {
        return Record(Op.Output.Size &&
                              x86DescriptorStateMedShapeIsValid(Op, Img.Arch)
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      }
      // SCAS and CMPS both read memory and define a cursor. When copied to
      // the ABI result register, that cursor can reach a shared exit alongside
      // the original pointer (zero count) or an adjusted pointer (match).
      if (Id == Intrinsic::X86RepScasState || Id == Intrinsic::X86RepCmpsState)
        return Record(x86RepShapeIsValid(Id, x86RepMedShape(Op, Img.Arch))
                          ? ReturnedValue::Other
                          : ReturnedValue::Undefined);
      // A real system-instruction completion remains a value even when the
      // instruction also owns memory or processor effects. Use the same
      // shape contracts as lowering; an invented output on a void effect
      // must not acquire a return value here.
      if (Op.Output.Size &&
          ((Id == Intrinsic::X86AMXState &&
            x86AmxShapeIsValid(x86AmxMedShape(Op, Img.Arch))) ||
           x86SgxShapeIsValid(Id, x86SgxMedShape(Op, Img.Arch)) ||
           (isX86BoundedLeafIntrinsic(Id) &&
            x86BoundedLeafShapeIsValid(Id,
                                       x86BoundedLeafMedShape(Op, Img.Arch))) ||
           x86SystemStateShapeIsValid(Id,
                                      x86SystemStateMedShape(Op, Img.Arch)) ||
           x86VirtualizationShapeIsValid(
               Id, x86VirtualizationMedShape(Op, Img.Arch)) ||
           (Img.Arch == Arch::X64 &&
            intrinsicX86MsrAccessShapeIsValid(Id, x86MsrAccessMedShape(Op))))) {
        return Record(ReturnedValue::Other);
      }
      return Record(Id != Intrinsic::None && Id != Intrinsic::DebugService &&
                            Id != Intrinsic::CetRdSsp &&
                            !x86FPStateReturnsValue(Id) &&
                            !x87ContextReturnsValue(Id) &&
                            !isX86SystemRegisterStore(Id) &&
                            !intrinsicReadsSystemRegister(Id) &&
                            (isSideeffectIntrinsic(Id) || !intrinsicCName(Id))
                        ? ReturnedValue::Undefined
                        : ReturnedValue::Other);
    }
    default:
      break;
    }
    return Record(ReturnedValue::Other);
  }

  /// Whether a caller reads what a call to \p S returns.  Where a path of
  /// \p S shows it means no value (\p Shown), that is what the assumption
  /// leaves read.  Otherwise \p S may be handing back what its caller
  /// passed it (the register a parameter arrives in, as a routine that keeps
  /// its registers does), so a caller that hands its result back reads it
  /// until that caller is settled to return none.
  bool callerReadsResult(const State &S, bool Shown) const {
    if (S.ReadDown)
      return true;
    return !Shown && llvm::any_of(S.Callers, [&](const Caller &C) {
      return C.Use.Returned && !handsBackNothing(States[C.Index]);
    });
  }

  /// Whether a parameter arrives in the return register (AArch64 x0, ARM r0).
  bool entersReturnRegister(const MedFunc &Func) const {
    return llvm::any_of(Func.Params, [&](const MedVar &Param) {
      return Param.RegOff == TRI.IntReturnReg;
    });
  }

  /// Whether a function returns no value, and whether a path of its own
  /// shows it.
  struct Answer {
    bool NoValue = false;
    bool Shown = false;
  };

  Answer answer(const State &S) const {
    // Go's stack ABI returns nothing in a register: a stack-ABI function
    // returns the results it stores in its caller's frame
    // (materializeGoStackResults), and no value where it stores none, in an
    // image whose compiled code follows that ABI, and no caller reads what
    // it leaves in the return register.  Assembly has conventions of its
    // own that a caller does read: `return0` hands `deferproc`'s caller a
    // zero in AX.  Under Go's internal ABI only assembly takes its
    // arguments on the stack, and what it returns in a register may have no
    // caller in the image to show it (x86-64's write barrier returns its
    // buffer in R11).  And where a routine leaves its stack, the results it
    // stores on its way back are not found.  What each of those returns is
    // recovered as any function's is.
    if (S.Func->StackArgumentsOnly) {
      if (!S.Func->GoStackResults.empty())
        return {};
      const auto &Go = Img.ExceptionMetadata.GoModule;
      if (Go && Go->StackArguments && !S.Facts.LeavesItsStack &&
          !callerReadsResult(S, /*Shown=*/false))
        return {true, true};
    }
    const std::vector<ReturnPath> &Paths = S.Facts.Paths;
    if (Paths.empty())
      return {S.Facts.NeverReturns, false};
    size_t Undefined = 0, Deliberate = 0, UnlessRead = 0;
    bool Shown = false, Unwritten = false;
    for (const ReturnPath &Path : Paths)
      switch (Path.Kind) {
      case ReturnedValue::CalleeResult:
        if (States[Path.Callee].NoValue) {
          ++Undefined;
          Shown |= States[Path.Callee].Shown;
        }
        break;
      case ReturnedValue::Unwritten:
        Unwritten = true;
        [[fallthrough]];
      case ReturnedValue::Nothing:
        Shown = true;
        ++Undefined;
        break;
      case ReturnedValue::Undefined:
        ++Undefined;
        break;
      case ReturnedValue::Scratch:
        // A forwarding thunk alone is not a reader. An actual consumer,
        // including one reached through such a thunk, sets ReadDown.
        Shown = true;
        ++UnlessRead;
        break;
      case ReturnedValue::RestoredPrefix:
        // Only callers ignoring the result justify discarding the high
        // bytes. Without a caller there is no evidence of their demand.
        if (S.Callers.empty())
          return {};
        ++UnlessRead;
        break;
      case ReturnedValue::Incoming:
      case ReturnedValue::ARMGuard:
      case ReturnedValue::SystemCallResult:
      case ReturnedValue::RuntimeResult:
      case ReturnedValue::ReloadedGOTAddress:
        ++UnlessRead;
        break;
      case ReturnedValue::Deliberate:
        ++Deliberate;
        break;
      case ReturnedValue::UnknownCall:
      case ReturnedValue::Other:
        break;
      }
    const bool Read = callerReadsResult(S, Shown);
    if (!Read)
      Undefined += UnlessRead;
    if (Undefined == Paths.size())
      return {true, Shown};
    if (Read || S.Facts.SelectsReturnValue)
      return {};
    if (S.DiscardedWord)
      return {true, false};
    // What a compiler computes for a return alone outweighs a path that hands
    // back what a call left: a way its tests rule out (`x >= 0x5a`, then
    // `x > 0x59`) has nothing to set the result to.  A path from the entry
    // that wrote the register nowhere still shows there is none.
    if (S.Facts.ComputesReturnValue && !Unwritten)
      return {};
    // A constant left beside a path that shows the function means no value
    // is what the code happened to hold there (`xor %eax, %eax` to store a
    // zero).  Beside a path that only leaves nothing, such as the code after
    // a call that does not return, it is the function's value.
    if (Shown || (Undefined && !Deliberate))
      return {true, Shown};
    return {};
  }
};

} // namespace

void settleReturnContracts(const BinaryImage &Img, PipelineResult &Result,
                           const DebugContext *Dbg,
                           MedStackProjection Projection) {
  ReturnContracts(Img, Result, Dbg, nullptr, Projection).settle();
}

std::vector<MedVar> integerReturnValues(const MedFunc &Func,
                                        const TargetRegInfo &TRI,
                                        const BinaryImage &Img) {
  ReturnRegisterLookup Registers(Func, TRI, Img);
  std::vector<MedVar> Values;
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (Block.Ops[I].Opcode == NdOp::RETURN)
        if (const MedVar *Value = Registers.at(Block, I).Value)
          Values.push_back(*Value);
  return Values;
}

bool provesOmittedIdlePollReturnsNoValue(const BinaryImage &Img,
                                         PipelineResult &Probe,
                                         const DebugContext *Dbg) {
  assert(Img.Arch == Arch::AArch64 && Probe.MedFuncs.size() == 1);
  MedByteDemand BodyDemand(getTargetRegInfo(Img.Arch),
                           /*OtherRegistersRead=*/false);
  return ReturnContracts(Img, Probe, Dbg, &BodyDemand).provesNoValueReturn();
}

} // namespace neverd
