//===- PipelineHighIR.cpp - HighIR pipeline stage ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MedIR-to-HighIR conversion for the decompilation pipeline.
///
//===----------------------------------------------------------------------===//

#include "ARM/ThumbByteArguments.h"
#include "MIPS/MIPS16EntryAdapter.h"
#include "PipelineCallAbiDetail.h"
#include "PipelineDebugReceivers.h"
#include "PipelineFunctionNames.h"
#include "PipelineHighIRDetail.h"
#include "PipelineLowIRDetail.h"
#include "PipelineReturnModelingDetail.h"
#include "PipelineSourceStackAccesses.h"
#include "X86/X64FrameArguments.h"
#include "X86/X64LoadReturn.h"

#include "neverd/Common.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/SourceFrameBytes.h"
#include "neverd/ir/low/SourceImageBytes.h"
#include "neverd/ir/med/MIPS/MIPSSourceVectors.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedDominatedSelects.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/object/SectionNames.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

/// A call whose callee returns a scalar float in the vector return register
/// defines that register, not the integer one (promoteFloatCallResult). The
/// callees are the imports their C declarations describe and the functions
/// typed as returning one. Binding a call can make its caller return the
/// result, so a caller is typed again, and each round that finds another
/// such function binds the calls to it.
namespace {
/// The width of the scalar float \p MF is typed as returning in the vector
/// return register, or 0.
uint16_t floatReturnBytes(const MedFunc &MF) {
  return MF.ReturnType && MF.ReturnType->Kind == NdTypeKind::Float &&
                 MF.ReturnType->Size <= sizeof(double) &&
                 MF.MultiReturn.empty() && !MF.FPReturnViaX87
             ? MF.ReturnType->Size
             : 0;
}

/// Whether \p Caller returns with the vector return register as the call at
/// \p Index of \p Block left it: some path from the call reaches a RETURN
/// with no write to that register and no call that may change it.
bool handsFloatRegisterBack(const MedFunc &Caller, const MedBlock &Block,
                            size_t Index, const TargetRegInfo &TRI,
                            Arch Target) {
  const auto Writes = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.Size &&
           Value.RegOff == TRI.FPReturnReg;
  };
  std::map<int, const MedBlock *> ById;
  std::set<int> Visited;
  std::vector<std::pair<const MedBlock *, size_t>> Work = {{&Block, Index + 1}};
  while (!Work.empty()) {
    const auto [Current, Start] = Work.back();
    Work.pop_back();
    bool Ends = false;
    for (size_t I = Start; I < Current->Ops.size() && !Ends; ++I) {
      const MedOp &Op = Current->Ops[I];
      if (Op.Opcode == NdOp::RETURN)
        return true;
      Ends = Writes(Op.Output) || llvm::any_of(Op.IntrinsicOutputs, Writes) ||
             ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
              !callPreservesRegisterBytes(Target, Op.CallPreservedGPRs,
                                          TRI.FPReturnReg, sizeof(double)));
    }
    if (Ends)
      continue;
    if (ById.empty())
      for (const MedBlock &Each : Caller.Blocks)
        ById.emplace(Each.Id, &Each);
    for (const int Successor : Current->Succs)
      if (const auto Next = ById.find(Successor);
          Next != ById.end() && Visited.insert(Successor).second)
        Work.push_back({Next->second, 0});
  }
  return false;
}

bool inferredFloatResult(const MedFunc &MF, const PipelineResult &Result) {
  return floatReturnBytes(MF) && !MF.SourceTypeHint &&
         !MF.SourceParametersBound && !MF.CallersReadIntegerResult &&
         !MF.DeclaredFloatReturnBytes &&
         !Result.CallFloatReturns.get().count(MF.Entry);
}

/// A body that holds a floating value in the vector return register and an
/// integer in the integer one at its returns shows little of which is its
/// result: the type pass chooses by what the body does with each
/// (inferReturnType), and sqlite3IntFloatCompare, which reloads the double
/// it compares and returns -1, 0 or 1, came out as returning the double.
/// Its callers show more.  Where something a direct caller does depends on
/// the integer register after the call (MedByteDemand) and nothing depends
/// on the vector one, the integer is the result: the function is typed
/// again without the float.  A caller that hands a register back as the
/// call left it shows nothing itself, and a read of what that caller
/// returns is a read of what it was handed: the float a wrapper passes on
/// to a reader stays one.
///
/// This holds only where the register arguments of a call are its operands
/// by now, as on x86-64 (LowToMed binds them from the callee read
/// summaries): a result handed straight to the next call is then a read
/// like any other.  Elsewhere the arguments are bound later and such a read
/// is not to be seen yet, so nothing is settled here.
///
/// \p Inferred may include callees the run leaves out. Only the run's
/// functions are callers.
std::set<va_t> integerResultsByCallers(const PipelineResult &Result,
                                       const std::set<va_t> &Inferred,
                                       const TargetRegInfo &TRI) {
  if (Inferred.empty())
    return {};
  // What the callers of a function show of each register after a call.
  struct Evidence {
    bool Integer = false, Float = false;
    std::set<va_t> HandedBackBy;
  };
  std::map<va_t, Evidence> Shown;
  // The functions whose calls are looked at: the inferred ones, then each
  // caller that hands the vector register back, whose own callers may read
  // it.
  std::set<va_t> Asked = Inferred;
  std::vector<va_t> Wanted(Inferred.begin(), Inferred.end());
  while (!Wanted.empty()) {
    const std::set<va_t> Round(Wanted.begin(), Wanted.end());
    Wanted.clear();
    for (const MedFunc &Caller : Result.MedFuncs) {
      std::optional<MedByteDemand> Demand;
      for (const MedBlock &Block : Caller.Blocks)
        for (size_t I = 0; I < Block.Ops.size(); ++I) {
          const MedOp &Call = Block.Ops[I];
          if (Call.Opcode != NdOp::CALL || !Call.NumInputs ||
              !Call.Inputs[0].isConst() || Call.SourceCallHint ||
              !Round.count(Call.Inputs[0].ConstVal))
            continue;
          if (!Demand) {
            Demand.emplace(TRI, medLeavesOtherRegisters(Caller));
            for (const MedBlock &Each : Caller.Blocks) {
              for (const PhiNode &Phi : Each.Phis)
                Demand->define(Phi);
              // An x86 return reads what the return register holds: a value
              // the caller computes from a result reads that result, and
              // the result handed back as it came shows nothing.
              for (const MedOp &Op : Each.Ops)
                if (Op.Opcode != NdOp::RETURN)
                  Demand->define(Op);
                else if (Op.NumInputs >= 1)
                  Demand->handBack(Op.Inputs[0]);
            }
            Demand->settle();
          }
          const auto Reads = [&](const MedVar &Value, uint64_t Register) {
            return Value.Kind == MedVar::Reg && Value.RegOff == Register &&
                   Demand->reads(Value);
          };
          Evidence &Of = Shown[Call.Inputs[0].ConstVal];
          Of.Integer |= Reads(Call.Output, TRI.IntReturnReg);
          Of.Float |= Reads(Call.Output, TRI.FPReturnReg);
          for (const MedCallClobber &Clobber : Caller.CallClobbers)
            Of.Float |= Clobber.CallSiteId == Call.CallSiteId &&
                        Reads(Clobber.Value, TRI.FPReturnReg);
          if (handsFloatRegisterBack(Caller, Block, I, TRI, TRI.TheArch)) {
            Of.HandedBackBy.insert(Caller.Entry);
            if (Asked.insert(Caller.Entry).second)
              Wanted.push_back(Caller.Entry);
          }
        }
    }
  }
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (auto &[Entry, Of] : Shown) {
      (void)Entry;
      if (Of.Float)
        continue;
      Of.Float = llvm::any_of(Of.HandedBackBy, [&](va_t By) {
        const auto Reader = Shown.find(By);
        return Reader != Shown.end() && Reader->second.Float;
      });
      Changed |= Of.Float;
    }
  }
  std::set<va_t> Integer;
  for (const va_t Entry : Inferred)
    if (const auto Of = Shown.find(Entry);
        Of != Shown.end() && Of->second.Integer && !Of->second.Float)
      Integer.insert(Entry);
  return Integer;
}

void settleFloatReturnsByCallers(const BinaryImage &Img,
                                 const PipelineResult &Result,
                                 llvm::ArrayRef<MedFunc *> Bodies,
                                 const TargetRegInfo &TRI) {
  if (Img.Arch != Arch::X64)
    return;
  std::set<va_t> Inferred;
  for (const MedFunc *MF : Bodies)
    if (inferredFloatResult(*MF, Result))
      Inferred.insert(MF->Entry);
  const auto Integer = integerResultsByCallers(Result, Inferred, TRI);
  if (Integer.empty())
    return;
  for (MedFunc *MF : Bodies)
    if (Integer.contains(MF->Entry)) {
      MF->CallersReadIntegerResult = true;
      inferMedTypes(*MF, Img.Arch, &Result.CallFloatReturns.get());
    }
}

/// The width of the scalar float \p Declared gives as the result of the
/// function at \p Entry, where the platform's convention returns it in the
/// floating-point return register, or 0.
uint16_t declaredFloatReturnBytes(const BinaryImage &Img,
                                  const FunctionSym &Declared, va_t Entry) {
  if (!Declared.enteredAt(Entry) || !Declared.PlatformConvention ||
      !Declared.ReturnType || Declared.ReturnType->Kind != NdTypeKind::Float ||
      (Declared.ReturnType->Size != sizeof(float) &&
       Declared.ReturnType->Size != sizeof(double)))
    return 0;
  if (Img.Arch == Arch::X64 || Img.Arch == Arch::AArch64)
    return Declared.ReturnType->Size;
  // The base AAPCS returns it in the core registers.
  if (Img.Arch != Arch::ARM)
    return 0;
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  return Convention && Convention->ExternalFloatsInCoreRegisters &&
                 !Convention->ExternalFloatsInCoreRegisters(Img)
             ? Declared.ReturnType->Size
             : 0;
}

/// Whether \p Declared gives the function at \p Entry a result that the
/// platform's convention returns in the integer registers, whatever its body
/// leaves in a floating-point one: an integer, a pointer or an enumeration.
///
/// The Microsoft x64 convention returns any record there too.  One of one,
/// two, four or eight bytes comes back as its bytes and any other through a
/// hidden pointer to the caller's copy, which the function hands back in RAX;
/// an instance method returns every record so ("Return values" in Microsoft's
/// x64 calling convention).  A `__vectorcall` function, whose convention the
/// debug information does not name here, may return a record of floats in
/// vector registers.
bool declaresIntegerResult(const BinaryImage &Img, const FunctionSym &Declared,
                           va_t Entry) {
  if (!Declared.enteredAt(Entry) || !Declared.PlatformConvention ||
      !Declared.ReturnType)
    return false;
  const bool Microsoft = Img.abiFormat() == BinaryFormat::COFF;
  if (Declared.CallConv != DebugCallConv::Cdecl &&
      Declared.CallConv != DebugCallConv::Thiscall &&
      (Microsoft || Declared.CallConv != DebugCallConv::Unknown))
    return false;
  const NdType &Result = *Declared.ReturnType;
  if (Result.Kind == NdTypeKind::Int || Result.Kind == NdTypeKind::Ptr)
    return Result.Size && Result.Size <= getTargetRegInfo(Img.Arch).PointerSize;
  if (Result.Kind != NdTypeKind::Struct || !Microsoft || Img.Arch != Arch::X64)
    return false;
  // The compiler's own vector types are unions it returns in XMM0 and its
  // wider registers: `__m128`, `__m256i`, `__m512d`.  `__m64` comes back in
  // RAX.
  llvm::StringRef Vector = Result.SourceName;
  return !Vector.consume_front("__m") ||
         !(Vector.starts_with("128") || Vector.starts_with("256") ||
           Vector.starts_with("512"));
}

/// How many low bytes of the integer return register the declaration of
/// \p Func makes its result, or 0 where it has none or returns the whole
/// register or something else.
uint16_t declaredIntegerResultBytes(const BinaryImage &Img,
                                    const DebugContext *Dbg,
                                    const MedFunc &Func) {
  if (!Dbg || Func.SourceTypeHint || Func.SourceParametersBound ||
      !Func.MultiReturn.empty())
    return 0;
  const std::optional<FunctionSym> Declared = Dbg->resolveFunction(Func.Entry);
  if (!Declared || !Declared->enteredAt(Func.Entry) ||
      !Declared->PlatformConvention || !Declared->ReturnType)
    return 0;
  const NdType &Result = *Declared->ReturnType;
  if (Result.Kind != NdTypeKind::Int && !Result.IsEnum)
    return 0;
  return Result.Size < getTargetRegInfo(Img.Arch).FullRegWidth ? Result.Size
                                                               : 0;
}

/// Whether some operation of \p Func changes the floating-point return
/// register: only then can a declaration say more of it than the body.
bool touchesFloatReturnRegister(const MedFunc &Func, const TargetRegInfo &TRI) {
  const auto Is = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.Size &&
           Value.RegOff == TRI.FPReturnReg;
  };
  return llvm::any_of(Func.CallClobbers,
                      [&](const MedCallClobber &Clobber) {
                        return Is(Clobber.Value);
                      }) ||
         llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
           return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
             return Is(Op.Output) || llvm::any_of(Op.IntrinsicOutputs, Is) ||
                    Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
           });
         });
}

/// The result a function's debug declaration states settles which register
/// holds it, over what its body and its callers show.
///
/// A scalar float comes back in the floating-point return register.  A body
/// that keeps it in a saved register while a call returns an integer
/// (`movaps %xmm6, %xmm0` before the return) showed the integer as its
/// result.
///
/// Where the result is an integer register's, a float the body leaves is
/// none: a method that clamps floats and stores them through the hidden
/// pointer it hands back leaves one in XMM0, and so does a table lookup that
/// compares its key as a double before it returns the address of the entry.
void settleFloatReturnsByDeclarations(const BinaryImage &Img,
                                      PipelineResult &Result,
                                      const TargetRegInfo &TRI,
                                      const DebugContext *Dbg) {
  if (!Dbg)
    return;
  const auto &Known = Result.CallFloatReturns.get();
  parallelForEach(Result.MedFuncs.size(), [&](auto Claim, size_t Total) {
    for (size_t I; (I = Claim()) < Total;) {
      MedFunc &MF = Result.MedFuncs[I];
      if (MF.SourceTypeHint || MF.SourceParametersBound ||
          MF.CallersReadIntegerResult || !touchesFloatReturnRegister(MF, TRI))
        continue;
      // How it is called says more than its source's types do: which records
      // a register returns, and what its caller made room for.
      std::optional<FunctionSym> Declared = Dbg->resolveCallSignature(MF.Entry);
      if (!Declared)
        Declared = Dbg->resolveFunction(MF.Entry);
      if (!Declared)
        continue;
      if (const uint16_t Bytes =
              declaredFloatReturnBytes(Img, *Declared, MF.Entry)) {
        if (!MF.MultiReturn.empty() || MF.FPReturnViaX87 ||
            MF.ExplicitX87ReturnValue)
          continue;
        MF.DeclaredFloatReturnBytes = Bytes;
        MF.ReturnsVectorRegister = false;
        inferMedTypes(MF, Img.Arch, &Known);
      } else if (declaresIntegerResult(Img, *Declared, MF.Entry)) {
        // The body may show a float only later, once calls are bound.
        MF.CallersReadIntegerResult = true;
        if (floatReturnBytes(MF))
          inferMedTypes(MF, Img.Arch, &Known);
      }
    }
  });
}

/// The operations of a function that read each value, and the PHIs that
/// merge it.
struct ValueUses {
  MedValueMap<llvm::SmallVector<const MedOp *, 2>> Ops;
  MedValueMap<llvm::SmallVector<const PhiNode *, 1>> Phis;

  explicit ValueUses(const MedFunc &Func) {
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arm] : Phi.Args) {
          (void)Pred;
          if (!Arm.isConst())
            Phis[medValueKey(Arm)].push_back(&Phi);
        }
      for (const MedOp &Op : Block.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (!Op.Inputs[I].isConst())
            Ops[medValueKey(Op.Inputs[I])].push_back(&Op);
    }
  }
};

/// On AAPCS-VFP a caller may pass the double in d0 straight on to a
/// fixed import. There is no intervening read for SSA to record. Resolve
/// the image's own PLT calls just as argument recovery does, leaving the
/// original call instructions and external declarations untouched.
struct FloatCallTargets {
  std::map<va_t, va_t> Local;
  std::set<va_t> DoubleReaders;

  FloatCallTargets(const BinaryImage &Img, const PipelineResult &Result) {
    if (Img.Arch != Arch::ARM || !Img.isELF() || Img.IsRelocatable)
      return;
    const auto *Conv = callArgumentConvention(Img.Arch, Img.abiFormat());
    if (!Conv || !Conv->ExternalFloatsInCoreRegisters ||
        Conv->ExternalFloatsInCoreRegisters(Img))
      return;
    const auto &Sources = Result.callArgumentSources();
    const auto &Declared = Result.CallFloatReturns.get();
    for (va_t Target : llvm::make_first_range(Img.ImportStubIndices)) {
      const auto *Imp = Img.findImportStubAt(Target);
      if (!Imp || Img.functionHasBytePatch(Target) ||
          Result.CallUserPrototypes.count(Target) ||
          Result.CallUserPrototypes.count(Imp->IATAddr))
        continue;
      if (const auto Body = importOwnRoutine(Img, &Sources, Target)) {
        if (!Img.functionHasBytePatch(*Body))
          Local.emplace(Target, *Body);
        continue;
      }
      const auto Ret = Declared.find(Target);
      if (Ret == Declared.end() || Ret->second != sizeof(double))
        continue;
      const auto Arity = libc::libcArityForSymbol(
          Imp->Name, libc::libcVariantOf(Img), sizeof(uint32_t));
      if (Arity && Arity->IntArgs == 0 && Arity->FpArgs > 0 &&
          libc::floatReturnBytes(*Arity) == sizeof(double))
        DoubleReaders.insert(Target);
    }
  }

  va_t body(va_t Address) const {
    const auto It = Local.find(Address);
    return It == Local.end() ? Address : It->second;
  }

  /// Only constant updates to the program counter and link register
  /// may separate the two calls. Even a narrow write can overlap d0.
  bool readsDouble(const MedBlock &Block, size_t I,
                   const TargetRegInfo &TRI) const {
    while (++I < Block.Ops.size()) {
      const auto &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst() && Op.IntrinsicOutputs.empty() &&
          Op.Output.Kind == MedVar::Reg &&
          (Op.Output.RegOff == TRI.ProgramCounter ||
           Op.Output.RegOff == TRI.LinkRegister))
        continue;
      return Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
             Op.Inputs[0].isConst() && !Op.SourceCallHint &&
             Op.RegisterContract == CallRegisterContract::Platform &&
             DoubleReaders.count(Op.Inputs[0].ConstVal);
    }
    return false;
  }
};

/// Whether some path to a RETURN of \p Func leaves in the vector return
/// register what a call that \p LeavesNoFloat names left there, or, where
/// \p Entered, what it held as the function was entered.
template <typename LeavesNoFloatFn>
bool returnMayHoldNoFloat(const MedFunc &Func, const TargetRegInfo &TRI,
                          Arch Target, bool Entered,
                          LeavesNoFloatFn &&LeavesNoFloat) {
  const auto Writes = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.Size &&
           Value.RegOff == TRI.FPReturnReg;
  };
  const size_t Count = Func.Blocks.size();
  std::map<int, size_t> IndexOf;
  for (size_t I = 0; I < Count; ++I)
    IndexOf.emplace(Func.Blocks[I].Id, I);
  // Per block, whether some path leaves such a value at its end.
  std::vector<char> AtEnd(Count, 0), Queued(Count, 1);
  std::vector<size_t> Work;
  for (size_t I = Count; I-- > 0;)
    Work.push_back(I);
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    Queued[I] = 0;
    const MedBlock &Block = Func.Blocks[I];
    bool Left = Entered && I == 0;
    for (const int Pred : Block.Preds)
      if (const auto From = IndexOf.find(Pred); From != IndexOf.end())
        Left |= AtEnd[From->second] != 0;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::RETURN) {
        if (Left)
          return true;
        continue;
      }
      if (Writes(Op.Output) || llvm::any_of(Op.IntrinsicOutputs, Writes)) {
        Left = false;
        continue;
      }
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          !callPreservesRegisterBytes(Target, Op.CallPreservedGPRs,
                                      TRI.FPReturnReg, sizeof(double)))
        Left = LeavesNoFloat(Op);
    }
    if (!Left || AtEnd[I])
      continue;
    AtEnd[I] = 1;
    for (const int Succ : Block.Succs)
      if (const auto To = IndexOf.find(Succ);
          To != IndexOf.end() && !Queued[To->second]) {
        Queued[To->second] = 1;
        Work.push_back(To->second);
      }
  }
  return false;
}

/// Whether \p Func returns a value of its own in the integer return register:
/// one its operations put there and that only its returns read.
bool setsItsIntegerResult(const MedFunc &Func, const TargetRegInfo &TRI,
                          const BinaryImage &Img) {
  const ValueUses Uses(Func);
  MedValueMap<const MedOp *> Definitions;
  MedValueMap<const PhiNode *> Joins;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      Joins[medValueKey(Phi.Output)] = &Phi;
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode != NdOp::RETURN)
        Definitions[medValueKey(Op.Output)] = &Op;
  }
  std::vector<MedVar> Work = integerReturnValues(Func, TRI, Img);
  std::set<MedValueKey> Seen;
  while (!Work.empty()) {
    const MedVar Value = Work.back();
    Work.pop_back();
    if (Value.isConst())
      return true;
    if (!Value.Size || !Seen.insert(medValueKey(Value)).second)
      continue;
    if (const auto Join = Joins.find(medValueKey(Value)); Join != Joins.end()) {
      for (const auto &[Pred, Arm] : Join->second->Args) {
        (void)Pred;
        Work.push_back(Arm);
      }
      continue;
    }
    const auto Found = Definitions.find(medValueKey(Value));
    if (Found == Definitions.end())
      continue;
    const MedOp &Op = *Found->second;
    // Entry seeds copy a register onto itself, and a call leaves its own.
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::COPY && Op.NumInputs && Op.Inputs[0] == Op.Output))
      continue;
    const auto Readers = Uses.Ops.find(medValueKey(Value));
    if (Readers == Uses.Ops.end() ||
        llvm::all_of(Readers->second, [](const MedOp *Reader) {
          return Reader->Opcode == NdOp::RETURN;
        }))
      return true;
  }
  return false;
}

/// A body that leaves its result in the vector return register by a load
/// or a move shows the type pass no float, which then takes an integer the
/// body also leaves, or none: jq's jv_number_value (`movq %rsi, %xmm0`),
/// and lua_tonumberx, which loads its double before EAX takes the flag it
/// stores.  Their callers show more.  A direct caller certainly reads what
/// a call leaves in that register where an operation other than a copy, a
/// join or a bitwise mask (`andpd` for fabs) reads it, a store included, or
/// where it is an argument that a function of this image with fixed
/// parameters, or a routine the C library declares with fixed parameters,
/// reads, or that a variadic call counts among its vector registers; and a
/// caller that hands the register back as the call left it reads it where its
/// own callers do.  Where some caller certainly reads it and none reads the
/// integer result, the function is typed again
/// (MedFunc::CallersReadFloatResult): it returns the scalar its body
/// leaves at every return, where it leaves one.  What a body hands back of a
/// call through a pointer, or masks out of two values, shows no scalar: where
/// every return holds such a value (returnMayHoldNoFloat) and the body sets no
/// integer result (setsItsIntegerResult), it returns one as wide as its
/// callers read.  The exhaustive demand
/// (MedByteDemand) shows no such read: it counts a register nothing names
/// as read whole wherever the caller may leave a float itself.  Only calls
/// of the platform convention are evidence; Go's register ABI returns
/// floats in registers of its own.  \p Bodies are as
/// settleFloatReturnsByCallers takes them.
void promoteFloatReturnsByCallers(const BinaryImage &Img,
                                  const PipelineResult &Result,
                                  llvm::ArrayRef<MedFunc *> Bodies,
                                  const TargetRegInfo &TRI,
                                  const FloatCallTargets &Targets) {
  if (Img.Arch != Arch::X64 && Targets.DoubleReaders.empty())
    return;
  std::map<va_t, MedFunc *> Functions;
  for (MedFunc *MF : Bodies)
    Functions.emplace(MF->Entry, MF);
  const auto DirectCall = [](const MedOp &Op) {
    return Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst();
  };
  // Whether \p Call reads its operands as arguments: a function of this
  // image with fixed parameters reads those its summary binds, and an
  // import with a fixed signature those it declares: one whose scalar
  // floating parameters are its whole signature (`sin`, which the C library
  // tables leave to the math library), or one the C library declares with
  // fixed parameters.  The vector operands of a variadic call are the
  // registers its setup counts in AL, each an argument.
  const auto &FixedFloatingImports = Result.CallEntryFloatingArguments.get();
  const auto ReadsArguments = [&](const MedOp &Call) {
    if (!DirectCall(Call) ||
        Call.RegisterContract != CallRegisterContract::Platform)
      return false;
    const bool CountsVectors = Call.VariadicVectorCount > 0;
    const va_t Target = Call.Inputs[0].ConstVal;
    if (const auto Own = Functions.find(Target); Own != Functions.end())
      return !Own->second->IsVariadic || CountsVectors;
    if (const auto Fixed = FixedFloatingImports.find(Target);
        Fixed != FixedFloatingImports.end() &&
        !Fixed->second.ParameterBytes.empty())
      return true;
    if (importIsVariadic(Img, Target))
      return CountsVectors;
    const std::string Import = importCalleeCName(Img, Target);
    return !Import.empty() && libc::libcPrototype(Import, Img.abiFormat());
  };
  // Whether an operation certainly reads \p Left, and the bytes of the widest
  // scalar one takes, 0 where each takes the whole register.
  const auto CertainlyRead =
      [&](const ValueUses &Uses,
          const MedVar &Left) -> std::optional<uint16_t> {
    std::optional<uint16_t> Widest;
    const auto Reads = [&](uint16_t Bytes) {
      const bool Scalar = Bytes == sizeof(float) || Bytes == sizeof(double);
      Widest = std::max<uint16_t>(Widest.value_or(0), Scalar ? Bytes : 0);
    };
    std::set<MedValueKey> Seen;
    std::vector<MedVar> Work{Left};
    while (!Work.empty()) {
      const MedVar Value = Work.back();
      Work.pop_back();
      if (!Seen.insert(medValueKey(Value)).second)
        continue;
      if (const auto Joins = Uses.Phis.find(medValueKey(Value));
          Joins != Uses.Phis.end())
        for (const PhiNode *Phi : Joins->second)
          if (!Phi->ExceptionalEntry)
            Work.push_back(Phi->Output);
      const auto Readers = Uses.Ops.find(medValueKey(Value));
      if (Readers == Uses.Ops.end())
        continue;
      for (const MedOp *Op : Readers->second)
        switch (Op->Opcode) {
        case NdOp::RETURN:
          // Handed back: read where the caller's callers read it.
          break;
        case NdOp::COPY:
        case NdOp::SUBBYTES:
        case NdOp::CONCAT:
        case NdOp::INT_ZEXT:
        case NdOp::INT_AND:
        case NdOp::INT_OR:
          if (Op->Output.Size)
            Work.push_back(Op->Output);
          break;
        case NdOp::INT_XOR:
          // `xorps %xmm0, %xmm0` reads nothing of the register.
          if (Op->Output.Size &&
              !(Op->NumInputs == 2 && Op->Inputs[0] == Op->Inputs[1]))
            Work.push_back(Op->Output);
          break;
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
          if (Op->Inputs[0] == Value)
            Reads(Value.Size);
          else if (ReadsArguments(*Op))
            for (unsigned I = 1; I < Op->NumInputs; ++I)
              if (Op->Inputs[I] == Value)
                Reads(std::min(Op->vectorArgumentWidth(I), Value.Size));
          break;
        default:
          Reads(Value.Size);
          break;
        }
    }
    return Widest;
  };

  // The calls each function makes to the functions of this image, and the
  // functions some caller certainly reads the vector register of, as wide as
  // one reads it.
  std::map<va_t, std::vector<std::pair<const MedBlock *, size_t>>> CallsBy;
  std::map<va_t, uint16_t> Read;
  for (const MedFunc &Caller : Result.MedFuncs) {
    std::optional<ValueUses> Uses;
    std::multimap<uint32_t, MedVar> Left;
    bool LeftIndexed = false;
    for (const MedBlock &Block : Caller.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Call = Block.Ops[I];
        if (!DirectCall(Call) || Call.SourceCallHint ||
            Call.RegisterContract != CallRegisterContract::Platform)
          continue;
        const va_t Callee = Targets.body(Call.Inputs[0].ConstVal);
        if (Callee == Caller.Entry || !Functions.count(Callee))
          continue;
        CallsBy[Caller.Entry].push_back({&Block, I});
        if (const auto Known = Read.find(Callee);
            Known != Read.end() && Known->second == sizeof(double))
          continue;
        if (Img.Arch == Arch::ARM) {
          if (Targets.readsDouble(Block, I, TRI))
            Read.emplace(Callee, sizeof(double));
          continue;
        }
        if (!LeftIndexed) {
          LeftIndexed = true;
          for (const MedCallClobber &Clobber : Caller.CallClobbers)
            if (Clobber.Value.Kind == MedVar::Reg &&
                Clobber.Value.RegOff == TRI.FPReturnReg)
              Left.emplace(Clobber.CallSiteId, Clobber.Value);
        }
        std::vector<MedVar> Values;
        if (Call.Output.Kind == MedVar::Reg &&
            Call.Output.RegOff == TRI.FPReturnReg)
          Values.push_back(Call.Output);
        const auto [From, To] = Left.equal_range(Call.CallSiteId);
        for (auto It = From; It != To; ++It)
          Values.push_back(It->second);
        if (Values.empty())
          continue;
        if (!Uses)
          Uses.emplace(Caller);
        for (const MedVar &Value : Values)
          if (const std::optional<uint16_t> Bytes =
                  CertainlyRead(*Uses, Value)) {
            uint16_t &Widest = Read[Callee];
            Widest = std::max(Widest, *Bytes);
          }
      }
  }
  // What a function whose callers read its vector register hands back as
  // a call left it, they read too.
  std::vector<va_t> Readers;
  for (const auto &[Entry, Bytes] : Read) {
    (void)Bytes;
    Readers.push_back(Entry);
  }
  while (!Readers.empty()) {
    const va_t Reader = Readers.back();
    Readers.pop_back();
    const uint16_t Bytes = Read.at(Reader);
    const auto Calls = CallsBy.find(Reader);
    if (Calls == CallsBy.end())
      continue;
    const MedFunc &Caller = *Functions.at(Reader);
    for (const auto &[Block, I] : Calls->second) {
      const va_t Callee = Targets.body(Block->Ops[I].Inputs[0].ConstVal);
      const auto Known = Read.find(Callee);
      if ((Known == Read.end() || Known->second < Bytes) &&
          handsFloatRegisterBack(Caller, *Block, I, TRI, Img.Arch)) {
        Read[Callee] = Bytes;
        Readers.push_back(Callee);
      }
    }
  }
  std::set<va_t> Promoted;
  for (const auto &[Entry, Bytes] : Read) {
    (void)Bytes;
    const MedFunc &MF = *Functions.at(Entry);
    if ((Img.Arch != Arch::ARM ||
         (!MF.IsVariadic && !Img.functionHasBytePatch(Entry) &&
          !Result.CallUserPrototypes.count(Entry))) &&
        !floatReturnBytes(MF) && !MF.SourceTypeHint &&
        !MF.SourceParametersBound && !MF.CallersReadIntegerResult &&
        !MF.CallersReadFloatResult && MF.MultiReturn.empty() &&
        !MF.FPReturnViaX87 && !MF.ReturnsVectorRegister &&
        !MF.ExplicitX87ReturnValue &&
        !Result.CallFloatReturns.get().count(Entry))
      Promoted.insert(Entry);
  }
  if (Promoted.empty())
    return;
  // No caller may read the integer result.  One that hands it back as the
  // call left it reads it where its own callers may: unless it is promoted
  // too, and none of those reads its integer result either.
  std::set<va_t> IntegerRead;
  std::map<va_t, std::set<va_t>> IntegerHandedBackBy;
  for (const MedFunc &Caller : Result.MedFuncs) {
    std::optional<MedByteDemand> Demand;
    std::set<MedValueKey> HandedBack;
    for (const MedBlock &Block : Caller.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Call = Block.Ops[I];
        if (!DirectCall(Call) ||
            !Promoted.count(Targets.body(Call.Inputs[0].ConstVal)) ||
            Call.Output.Kind != MedVar::Reg ||
            Call.Output.RegOff != TRI.IntReturnReg)
          continue;
        if (!Demand) {
          Demand.emplace(TRI, medLeavesOtherRegisters(Caller));
          // What each value is a copy, a view or a join of.
          MedValueMap<const MedOp *> Copies;
          MedValueMap<const PhiNode *> Joins;
          std::vector<MedVar> Returned = integerReturnValues(Caller, TRI, Img);
          for (const MedVar &Value : Returned)
            Demand->handBack(Value);
          for (const MedBlock &Each : Caller.Blocks) {
            for (const PhiNode &Phi : Each.Phis) {
              Demand->define(Phi);
              if (!Phi.ExceptionalEntry)
                Joins[medValueKey(Phi.Output)] = &Phi;
            }
            for (const MedOp &Op : Each.Ops)
              if (Op.Opcode != NdOp::RETURN) {
                Demand->define(Op);
                if (Op.NumInputs >= 1 && Op.Output.Size &&
                    (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
                     Op.Opcode == NdOp::INT_SEXT ||
                     (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                      Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0)))
                  Copies[medValueKey(Op.Output)] = &Op;
              }
          }
          Demand->settle();
          // A value a return hands back, as it is or through copies, views
          // and joins (`return c ? inner(p) : 0;` with one shared `ret`).
          while (!Returned.empty()) {
            const MedVar Value = Returned.back();
            Returned.pop_back();
            if (Value.isConst() ||
                !HandedBack.insert(medValueKey(Value)).second)
              continue;
            if (const auto Join = Joins.find(medValueKey(Value));
                Join != Joins.end())
              for (const auto &[Pred, Arm] : Join->second->Args) {
                (void)Pred;
                Returned.push_back(Arm);
              }
            if (const auto Copy = Copies.find(medValueKey(Value));
                Copy != Copies.end())
              Returned.push_back(Copy->second->Inputs[0]);
          }
        }
        const va_t Callee = Targets.body(Call.Inputs[0].ConstVal);
        if (Demand->reads(Call.Output))
          IntegerRead.insert(Callee);
        else if (HandedBack.count(medValueKey(Call.Output)))
          IntegerHandedBackBy[Callee].insert(Caller.Entry);
      }
  }
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const auto &[Callee, By] : IntegerHandedBackBy)
      if (!IntegerRead.count(Callee) && llvm::any_of(By, [&](va_t Hander) {
            return !Promoted.count(Hander) || IntegerRead.count(Hander);
          })) {
        IntegerRead.insert(Callee);
        Changed = true;
      }
  }
  for (const va_t Entry : IntegerRead)
    Promoted.erase(Entry);
  // The functions whose bodies show no float, which their callers' reads
  // alone make one of.
  std::set<va_t> Hidden;
  for (const va_t Entry : Promoted) {
    MedFunc &MF = *Functions.at(Entry);
    MF.CallersReadFloatResult = true;
    inferMedTypes(MF, Img.Arch, &Result.CallFloatReturns.get());
    if (Read.at(Entry) && !floatReturnBytes(MF) &&
        !setsItsIntegerResult(MF, TRI, Img) &&
        importReturnsFloat(Img, Entry).value_or(true))
      Hidden.insert(Entry);
  }
  const auto LeavesNoFloat = [&](const MedOp &Call) {
    if (!DirectCall(Call) || Call.SourceCallHint || Call.CalleeFloatReturnBytes)
      return false;
    const va_t Target = Targets.body(Call.Inputs[0].ConstVal);
    if (Result.CallFloatReturns.get().count(Target))
      return false;
    // The run may hold a body for an import's stub, which only calls it.
    if (!importCalleeCName(Img, Target).empty())
      return importReturnsFloat(Img, Target) == false;
    const auto Own = Functions.find(Target);
    return Own != Functions.end() && !floatReturnBytes(*Own->second) &&
           !Hidden.count(Target);
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const va_t Entry : Hidden)
      if (returnMayHoldNoFloat(*Functions.at(Entry), TRI, Img.Arch,
                               /*Entered=*/true, LeavesNoFloat)) {
        Hidden.erase(Entry);
        Changed = true;
        break;
      }
  }
  for (const va_t Entry : Hidden) {
    MedFunc &MF = *Functions.at(Entry);
    MF.DeclaredFloatReturnBytes = Read.at(Entry);
    inferMedTypes(MF, Img.Arch, &Result.CallFloatReturns.get());
  }
}

/// Whether some path to a RETURN of \p Func leaves in the vector return
/// register what a call to a function of this image that returns no float
/// left there (\p Lifted holds the image's functions, \p FloatReturns those
/// that return one).  A function that returns a float holds one at every
/// return.  sqlite's sumStep jumps to a helper whose body ends with a
/// double in XMM0 on one path and returns after integer helpers on the
/// others: it returns none, and its other returns must not read one.  Code
/// this image does not hold, and a callee reached through a pointer, may
/// return a float nothing has typed, so what such a call leaves shows
/// nothing; neither does the register as the function was entered, which
/// may be its own argument.
bool returnHoldsACalleesLeftover(const MedFunc &Func, const TargetRegInfo &TRI,
                                 Arch Target,
                                 const std::map<va_t, uint16_t> &FloatReturns,
                                 const std::map<va_t, const MedFunc *> &Lifted,
                                 const FloatCallTargets &Targets) {
  const auto LeavesNoFloat = [&](const MedOp &Call) {
    if (Call.Opcode != NdOp::CALL || !Call.NumInputs ||
        !Call.Inputs[0].isConst() || Call.SourceCallHint)
      return false;
    const va_t Callee = Targets.body(Call.Inputs[0].ConstVal);
    const auto Body = Lifted.find(Callee);
    return Callee != Func.Entry && Body != Lifted.end() &&
           !FloatReturns.count(Callee) && Body->second->MultiReturn.empty() &&
           !Body->second->ReturnsVectorRegister &&
           !Body->second->FPReturnViaX87 &&
           !(Body->second->ReturnType &&
             Body->second->ReturnType->Kind == NdTypeKind::Float);
  };
  return returnMayHoldNoFloat(Func, TRI, Target, /*Entered=*/false,
                              LeavesNoFloat);
}

/// Whether an operation other than a return reads \p Value, or a value a
/// join makes of it.
bool readBeforeReturn(const ValueUses &Uses, const MedVar &Value) {
  std::set<MedValueKey> Seen;
  std::vector<MedVar> Work{Value};
  while (!Work.empty()) {
    const MedVar Current = Work.back();
    Work.pop_back();
    if (!Current.Size || !Seen.insert(medValueKey(Current)).second)
      continue;
    if (const auto Readers = Uses.Ops.find(medValueKey(Current));
        Readers != Uses.Ops.end() &&
        llvm::any_of(Readers->second, [](const MedOp *Reader) {
          return Reader->Opcode != NdOp::RETURN;
        }))
      return true;
    if (const auto Joins = Uses.Phis.find(medValueKey(Current));
        Joins != Uses.Phis.end())
      for (const PhiNode *Phi : Joins->second)
        Work.push_back(Phi->Output);
  }
  return false;
}

/// Binds the scalar float \p MF is declared to return to the calls it hands
/// that result back from: what such a call leaves in the register is the
/// function's result, so its callee returns one of the same width, though
/// nothing else says so, as of a call through a pointer.  \p Known tells the
/// callees whose results are settled.
template <typename KnownFn>
bool bindHandedBackFloatResults(MedFunc &MF, const TargetRegInfo &TRI,
                                Arch Target, KnownFn &&Known) {
  if (!MF.DeclaredFloatReturnBytes)
    return false;
  std::optional<ValueUses> Uses;
  bool Bound = false;
  for (MedBlock &Block : MF.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
          !Op.NumInputs || Op.SourceCallHint || Op.CalleeFloatReturnBytes ||
          (Op.Inputs[0].isConst() && Known(Op.Inputs[0].ConstVal)) ||
          !handsFloatRegisterBack(MF, Block, I, TRI, Target))
        continue;
      // A call whose integer result something reads returns that one.
      if (!Uses)
        Uses.emplace(MF);
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.IntReturnReg &&
          readBeforeReturn(*Uses, Op.Output))
        continue;
      Bound |= promoteFloatCallResult(MF, Block, I, MF.DeclaredFloatReturnBytes,
                                      Target);
    }
  return Bound;
}
} // namespace

/// The direct callees the run leaves out that no declaration describes and
/// that a call of the run passes a value in a vector register, or whose own it
/// goes on with after the call.  C needs their declaration there: without one
/// it passes a float as a double and takes the result from the integer
/// register.  Other machines' callees are read for every call
/// (omittedCalleeBodies).
static std::vector<va_t> floatingCalleesLeftOut(const BinaryImage &Img,
                                                const PipelineResult &Result,
                                                const TargetRegInfo &TRI) {
  if (Img.Arch != Arch::X64 || Img.IsRelocatable)
    return {};
  std::set<va_t> Settled;
  for (const MedFunc &MF : Result.MedFuncs)
    Settled.insert(MF.Entry);
  std::vector<va_t> Callees;
  for (const MedFunc &Caller : Result.MedFuncs) {
    std::optional<ValueUses> Uses;
    const auto GoesOnWith = [&](const MedVar &Value) {
      if (Value.Kind != MedVar::Reg || Value.RegOff != TRI.FPReturnReg)
        return false;
      if (!Uses)
        Uses.emplace(Caller);
      return readBeforeReturn(*Uses, Value);
    };
    std::set<uint32_t> ReadAfter;
    for (const MedCallClobber &Clobber : Caller.CallClobbers)
      if (GoesOnWith(Clobber.Value))
        ReadAfter.insert(Clobber.CallSiteId);
    for (const MedBlock &Block : Caller.Blocks)
      for (const MedOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
            !Op.Inputs[0].isConst() || Op.SourceCallHint ||
            Op.RegisterContract != CallRegisterContract::Platform ||
            (Op.CalleeVectorArgs <= 0 && !Op.CalleeVectorSlots &&
             !ReadAfter.count(Op.CallSiteId) && !GoesOnWith(Op.Output)))
          continue;
        const va_t Callee = Op.Inputs[0].ConstVal;
        if (!Settled.insert(Callee).second ||
            Result.CallPrototypeArguments.count(Callee) ||
            Result.CallUserPrototypes.count(Callee) ||
            Result.CallFloatReturns.count(Callee) ||
            Result.CallEntryFloatingArguments.count(Callee))
          continue;
        Callees.push_back(Callee);
      }
  }
  return Callees;
}

std::map<va_t, uint16_t>
omittedFloatResults(const BinaryImage &Img, const PipelineResult &Result,
                    const OmittedCalleeBodies &Omitted) {
  auto Settled = Omitted.FloatResults;
  if (Img.Arch != Arch::X64 || !Omitted.IncludesSourceParameterReads)
    return Settled;
  // An integer-only caller need not have asked for a float signature.
  // The ABI pass may still have read the body for its arguments. Apply
  // the same evidence here without retyping a shared conversion.
  std::set<va_t> Inferred;
  for (const auto &MF : Omitted.Bodies)
    if (inferredFloatResult(*MF, Result) && !MF->CallersReadFloatResult &&
        !Settled.contains(MF->Entry) &&
        !Result.CallPrototypeArguments.count(MF->Entry) &&
        !Result.CallUserPrototypes.count(MF->Entry) &&
        !Result.CallEntryFloatingArguments.count(MF->Entry))
      Inferred.insert(MF->Entry);
  for (va_t Entry :
       integerResultsByCallers(Result, Inferred, getTargetRegInfo(Img.Arch)))
    Settled.emplace(Entry, 0);
  return Settled;
}

void bindFloatCallResults(const BinaryImage &Img, PipelineResult &Result,
                          const DebugContext *Dbg, bool SourceDeclarations,
                          bool SourceParameterReads) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  // PowerPC returns a float in f1 of its floating bank and a vector in v2:
  // only the 32-bit lift reads and writes the floating bank.
  const bool FloatingBank = isPowerPC(Img.Arch) && !isPowerPC64(Img.Arch);
  if (isPowerPC64(Img.Arch) || TRI.FPReturnReg == 0 || TRI.ReturnsFPInX87 ||
      (!FloatingBank && !TRI.isVectorReg(TRI.fpReturnModelReg())))
    return;
  settleFloatReturnsByDeclarations(Img, Result, TRI, Dbg);
  // A callee the run leaves out returns what its body and the run's calls
  // show, as one it holds does.
  std::vector<MedFunc> Omitted;
  if (SourceParameterReads)
    if (const std::vector<va_t> Floating =
            floatingCalleesLeftOut(Img, Result, TRI);
        !Floating.empty())
      for (const auto &Body :
           omittedCalleeBodies(Img, Result, SourceDeclarations,
                               SourceParameterReads, Floating)
               .Bodies)
        if (llvm::is_contained(Floating, Body->Entry))
          Omitted.push_back(*Body);
  std::vector<MedFunc *> Bodies;
  for (std::vector<MedFunc> *Held : {&Result.MedFuncs, &Omitted})
    for (MedFunc &MF : *Held)
      Bodies.push_back(&MF);
  settleFloatReturnsByCallers(Img, Result, Bodies, TRI);
  const FloatCallTargets Targets(Img, Result);
  promoteFloatReturnsByCallers(Img, Result, Bodies, TRI, Targets);
  const auto FloatReturn = floatReturnBytes;
  std::map<va_t, uint16_t> FloatReturns = Result.CallFloatReturns;
  std::map<va_t, const MedFunc *> Lifted;
  for (const MedFunc *MF : Bodies) {
    Lifted.emplace(MF->Entry, MF);
    if (const uint16_t Bytes = FloatReturn(*MF))
      FloatReturns.try_emplace(MF->Entry, Bytes);
  }
  // The float \p MF returns once a return that holds a callee's leftover
  // has shown it returns none (returnHoldsACalleesLeftover).  That shows
  // nothing of a function a declaration types.
  const auto SettledFloatReturn = [&](MedFunc &MF) -> uint16_t {
    const uint16_t Bytes = FloatReturn(MF);
    if (!Bytes || MF.SourceTypeHint || MF.SourceParametersBound ||
        MF.DeclaredFloatReturnBytes ||
        Result.CallFloatReturns.get().count(MF.Entry) ||
        !returnHoldsACalleesLeftover(MF, TRI, Img.Arch, FloatReturns, Lifted,
                                     Targets))
      return Bytes;
    MF.ReturnHoldsNoFloat = true;
    inferMedTypes(MF, Img.Arch, &FloatReturns);
    return FloatReturn(MF);
  };
  // Each function that then returns none may leave another's return with
  // its leftover.
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (MedFunc *MF : Bodies)
      if (FloatReturns.count(MF->Entry) && FloatReturn(*MF) &&
          !SettledFloatReturn(*MF)) {
        FloatReturns.erase(MF->Entry);
        Changed = true;
      }
  }
  for (size_t Round = 0; Round <= Bodies.size(); ++Round) {
    bool Found = false;
    for (MedFunc *Body : Bodies) {
      MedFunc &MF = *Body;
      bool Bound = false;
      for (MedBlock &Blk : MF.Blocks)
        for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
          const MedOp &Op = Blk.Ops[OI];
          if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
              Op.NumInputs == 0 || !Op.Inputs[0].isConst() || Op.SourceCallHint)
            continue;
          if (const auto Callee =
                  FloatReturns.find(Targets.body(Op.Inputs[0].ConstVal));
              Callee != FloatReturns.end())
            Bound |=
                promoteFloatCallResult(MF, Blk, OI, Callee->second, Img.Arch);
        }
      Bound |= bindHandedBackFloatResults(MF, TRI, Img.Arch, [&](va_t Callee) {
        const va_t Body = Targets.body(Callee);
        return FloatReturns.count(Body) || Lifted.count(Body);
      });
      if (!Bound || MF.SourceParametersBound)
        continue;
      // A callee typed since may have turned what a return held from a
      // leftover into a result.
      MF.ReturnHoldsNoFloat = false;
      inferMedTypes(MF, Img.Arch, &FloatReturns);
      if (const uint16_t Bytes = SettledFloatReturn(MF))
        Found |= FloatReturns.try_emplace(MF.Entry, Bytes).second;
    }
    if (!Found)
      break;
  }
  if (Omitted.empty())
    return;
  OmittedCalleeBodies Read = *Result.OmittedCallees;
  for (auto &[Entry, Bytes] : Read.FloatResults)
    if (const auto Found = FloatReturns.find(Entry);
        Found != FloatReturns.end())
      Bytes = Found->second;
  Result.OmittedCallees =
      std::make_shared<const OmittedCalleeBodies>(std::move(Read));
}

namespace {
/// The import-address names of one run, plus the names of the functions it
/// lifts. When those imports come from the session cache, every name this run
/// adds is removed afterwards: the next run must still see imports only. A
/// fresh map already belongs to this run and is left as it is.
struct ImportNameOverlay {
  std::map<va_t, std::string> *Names = nullptr;
  std::map<va_t, std::string> Owned;
  std::vector<std::pair<va_t, std::optional<std::string>>> Undo;
  std::set<va_t> Recorded;
  bool Rollback = false;

  ~ImportNameOverlay() {
    if (!Rollback || !Names)
      return;
    for (auto It = Undo.rbegin(); It != Undo.rend(); ++It) {
      if (!It->second)
        Names->erase(It->first);
      else
        (*Names)[It->first] = std::move(*It->second);
    }
  }

  ImportNameOverlay() = default;
  ImportNameOverlay(const ImportNameOverlay &) = delete;
  ImportNameOverlay &operator=(const ImportNameOverlay &) = delete;

  std::map<va_t, std::string> &names() { return *Names; }

  void adoptOwned(std::map<va_t, std::string> Map) {
    Owned = std::move(Map);
    Names = &Owned;
    Rollback = false;
  }

  /// Imports already in \p Shared win, as buildFuncNameMap writes them last.
  void adoptShared(std::map<va_t, std::string> *Shared,
                   const std::vector<LowFunc> &LowFuncs) {
    Names = Shared;
    Rollback = true;
    for (const LowFunc &LF : LowFuncs)
      if (!Names->contains(LF.Entry))
        assign(LF.Entry, LF.Name);
  }

  /// Remember \p Key's current value once, so a later direct write (a thunk
  /// stub's assignment) still restores the import map.
  void remember(va_t Key) {
    if (!Rollback || !Recorded.insert(Key).second)
      return;
    const auto It = Names->find(Key);
    if (It == Names->end())
      Undo.emplace_back(Key, std::nullopt);
    else
      Undo.emplace_back(Key, It->second);
  }

  void assign(va_t Key, const std::string &Value) {
    remember(Key);
    (*Names)[Key] = Value;
  }
};

/// A push stores at the stack pointer *it* creates. Two versions can both
/// address slot zero in the direct operand scan, but not at the same call.
/// This is a reason to ask the shared ABI pass, not an argument count: the
/// omitted callee may read just one of them, or neither.
bool storesAtDistinctStackPointers(llvm::ArrayRef<MedOp> Setup,
                                   const TargetRegInfo &Registers) {
  const MedVar *Last = nullptr;
  for (const MedOp &Op : llvm::reverse(Setup)) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Opcode != NdOp::STORE || Op.Dead || Op.PrologueSave ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.NumInputs != 2 || Op.Inputs[1].Size != Registers.PointerSize)
      continue;
    const auto &Base = Op.Inputs[0];
    if (Base.Kind != MedVar::Reg || Base.RegOff != Registers.StackPointer ||
        Base.Size != Registers.PointerSize)
      continue;
    if (Last && *Last != Base)
      return true;
    Last = &Base;
  }
  return false;
}
} // namespace

//===----------------------------------------------------------------------===//
// buildHighIR — Phase 3
//===----------------------------------------------------------------------===//

void Pipeline::prepareSourceMedIR(const BinaryImage &Img,
                                  PipelineResult &Result, DebugContext *Dbg,
                                  PipelineAnalysisCache *Cache) {
  // The HighIR route needs the same call-site evidence for register-pair
  // integer returns as direct MedIR -> LLVM emission.  In particular, a
  // 32-bit callee may look low-word-only until another function reads both
  // return registers.  Recover the module-wide return contract before call
  // ABI recovery and source return lowering inspect its functions.
  // Source-bound entries already have authoritative parameters and return
  // types. Re-inferring them can reinterpret preserved register seeds as
  // additional source parameters and discard the binding.
  // Each function's types come from its own body alone, as where the
  // conversion workers first infer them.
  std::vector<uint64_t> TypeWeights;
  TypeWeights.reserve(Result.MedFuncs.size());
  for (const MedFunc &MF : Result.MedFuncs) {
    uint64_t Weight = 1;
    for (const MedBlock &Block : MF.Blocks)
      Weight += Block.Ops.size();
    TypeWeights.push_back(Weight);
  }
  parallelForEachWeighted(TypeWeights, [&](auto Claim, size_t Count) {
    for (size_t I; (I = Claim()) < Count;)
      if (!Result.MedFuncs[I].SourceParametersBound)
        inferMedTypes(Result.MedFuncs[I], Img.Arch);
  });
  modelWideIntReturns(Img, Result, MedStackProjection::Source);
  // Calls remodeled to return a packed register pair must agree with the
  // corresponding definition on the HighIR route as well as the LLVM route.
  materializeGoCallResults(Img, Result, Dbg);
  materializeGoStackResults(Img, Result, /*SourceDeclarations=*/false,
                            /*SourceParameterReads=*/true);
  recoverStructReturnFromCallers(Img, Result);
  recoverMixedRecordsFromCallers(Img, Result);
  propagateStructReturnForwarderShapes(Img, Result);
  recoverStructReturnFromBody(Img, Result, StructReturnEvidence::Callers, Dbg);
  recoverVectorReturnFromCallers(Img, Result);
  recoverPackedScalarReturnFromCallers(Img, Result);
  std::vector<DeferredPairTail> PairTails;
  materializeKnownStructReturnCallSites(Img, Result, &PairTails);
  bindFloatCallResults(Img, Result, Dbg, /*SourceDeclarations=*/false,
                       /*SourceParameterReads=*/true);
  keepCallersValueInReturnRegister(Img, Result);
  passUnreadArguments(Img, Result);
  settleReturnContracts(Img, Result, Dbg, MedStackProjection::Source);

  // Imports name every selection the same way. The cache keeps that map;
  // this run's function names sit on it only until Names is destroyed.
  ImportNameOverlay Names;
  if (std::map<va_t, std::string> *Shared = importAddressNames(Img, Cache))
    Names.adoptShared(Shared, Result.LowFuncs);
  else
    Names.adoptOwned(buildFuncNameMap(Img, Result));
  std::map<va_t, std::string> &AllFuncNames = Names.names();
  for (const auto &[Address, Name] :
       pipeline_detail::debugFunctionNames(Result, AllFuncNames, Dbg))
    Names.assign(Address, Name);
  // A positional register/stack ABI needs one final argument prefix on both
  // source routes. Dynamic targets also need shared recovery: their setup
  // can establish an untouched leading input without a callee declaration.
  // Independent register banks retain their existing variadic finalization.
  const CallArgumentConvention *Convention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  const bool SetupArguments =
      Convention && (Convention->ArgumentsFromCallSetup ||
                     (Convention->StackArgumentSummary &&
                      Convention->PositionalArgumentSlots));
  // A direct call after split pushes needs the same MedIR stack PHI
  // whether or not another selected function contains an indirect call.
  const bool KernelSetup = !SetupArguments && Img.Arch == Arch::X64 &&
                           Img.isELF() && isLinuxKernelTypeImage(Img);
  const auto &Registers = getTargetRegInfo(Img.Arch);
  const auto StackPointer = Registers.StackPointer;
  const auto FirstStack =
      Registers.sourceIntegerArgumentLayout(Img.abiFormat()).Registers.size();
  // Even a single stack word completes the arity needed to distinguish
  // a pointer formal from its numeric twin in an embedded C definition.
  const bool BindStackPointers = KernelSetup && Img.X86LinuxSites &&
                                 Img.LoadsAtLinkAddress && !Img.IsRelocatable &&
                                 Img.hasSection(".debug_aranges");
  const int DirectLimit =
      static_cast<int>(FirstStack) + (BindStackPointers ? 0 : 1);
  std::set<va_t> VariadicBodies;
  if (!SetupArguments && Convention &&
      Convention->VariadicVectorCountRegister &&
      !Result.CallVariadicFrom.empty())
    for (const auto &MF : Result.MedFuncs)
      if (MF.IsVariadic && MF.VaStartNamedGPRs >= 0 &&
          Result.CallVariadicFrom.count(MF.Entry))
        VariadicBodies.insert(MF.Entry);
  const bool NeedsCallSetup =
      !SetupArguments && llvm::any_of(Result.MedFuncs, [&](const auto &F) {
        // A cold transfer can carry both parent-frame slots and registers.
        // Their private argument order, and an inherited register pushed for
        // a fixed call, need the same ABI binding as the LLVM route even in
        // a selection with no indirect calls or loop headers.
        const bool Cold = KernelSetup && x86LinuxColdPart(Img, F.Entry);
        if (Cold && llvm::any_of(F.Params, [](const MedVar &P) {
              return P.RegOff == kNoParamReg && P.Id >= 0;
            }))
          return true;
        bool Direct = false, JoinedSP = false;
        for (const auto &B : F.Blocks) {
          if (KernelSetup && !JoinedSP && B.Preds.size() > 1)
            JoinedSP = llvm::any_of(B.Phis, [&](const auto &Phi) {
              return Phi.Output.Kind == MedVar::Reg &&
                     Phi.Output.RegOff == StackPointer;
            });
          for (const auto [Index, Op] : llvm::enumerate(B.Ops)) {
            if (Op.Opcode == NdOp::INDIR_CALL)
              return true;
            if (Op.Opcode != NdOp::CALL)
              continue;
            if (Cold && Op.CalleeStackArgs > 0)
              return true;
            // A local function reached through .plt.got can have an
            // open suffix without an import. Bind its operands before
            // deriving source parameter roles from this caller.
            if (Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
                Op.VariadicVectorCount >= 0 && !Op.ExactArguments &&
                !Op.SourceCallHint && Img.Arch == Arch::X64 && Img.isELF() &&
                !Result.CallVariadicFrom.empty() &&
                Result.CallVariadicFrom.count(Op.Inputs[0].ConstVal))
              if (const auto *Sec = Img.getSectionFor(Op.Inputs[0].ConstVal);
                  Sec && Sec->Name == section_names::elf::PltGot)
                return true;
            // A direct variadic call can pass a full incoming word after
            // reading just its low bytes. Recover that use even in a unit
            // with no indirect calls to trigger argument recovery.
            if (!VariadicBodies.empty() && Op.VariadicVectorCount >= 0 &&
                Op.NumInputs && Op.Inputs[0].isConst() && !Op.SourceCallHint &&
                !Op.ExactArguments &&
                VariadicBodies.count(Op.Inputs[0].ConstVal))
              return true;
            // A translated format may itself be a forwarded parameter.
            // Its consuming variadic call needs the same register bindings
            // as in a selection containing indirect calls. A literal or a
            // computed register is not an incoming message.
            if (Dbg && Img.Arch == Arch::X64 && Img.isELF() &&
                !F.Params.empty() && !F.SourceTypeHint && !F.IsVariadic &&
                !F.SourceParametersBound && Op.NumInputs > 1 &&
                Op.Inputs[0].isConst() && !Op.SourceCallHint &&
                !Result.CallUserPrototypes.count(Op.Inputs[0].ConstVal)) {
              auto Mask = libc::libintlFormatArguments(
                  importCalleeCName(Img, Op.Inputs[0].ConstVal));
              for (unsigned J = 1; J < Op.NumInputs && Mask; ++J, Mask >>= 1) {
                const auto &V = Op.Inputs[J];
                if ((Mask & 1) && V.Size == Registers.PointerSize &&
                    (V.Kind == MedVar::Temp ||
                     ((V.Kind == MedVar::Reg || V.Kind == MedVar::Param) &&
                      V.SSAVer == 0)))
                  return true;
              }
            }
            Direct = true;
            // A summary gives the last incoming stack position, not which
            // earlier positions the callee reads. Use the shared call proof
            // when a fixed stack tail could have a hole, even if this run
            // has no indirect call.
            //
            // An escaped incoming stack address removes the upper bound,
            // not the direct reads. Let the shared pass check the callee's
            // body when a full register bank precedes separate stack stores.
            const bool OpenStack =
                KernelSetup && !Img.IsRelocatable && Op.CalleeStackArgs < 0 &&
                !Op.IsTailCall &&
                Op.CalleeRegisterArgs == static_cast<int>(FirstStack) &&
                Op.NumInputs == FirstStack + 1;
            if ((Op.CalleeStackArgs > DirectLimit || OpenStack) &&
                Op.CalleeVectorArgs <= 0 && Op.CalleeVariadicFrom < 0 &&
                !Op.ExactArguments && !Op.SourceCallHint && Op.NumInputs &&
                Op.Inputs[0].isConst() &&
                !Result.CallPrototypeArguments.count(Op.Inputs[0].ConstVal) &&
                (!OpenStack ||
                 storesAtDistinctStackPointers(
                     llvm::ArrayRef(B.Ops).take_front(Index), Registers)))
              return true;
            // A runtime format needs the shared reaching-word proof
            // even in a direct-only selection. Literal calls already
            // have their exact operands from lowering.
            if (KernelSetup && !Op.ExactArguments && !Op.SourceCallHint &&
                Op.CalleeRegisterArgs > 0 && Op.NumInputs &&
                Op.Inputs[0].isConst())
              if (const auto *Log = x86LinuxLogger(&Img, Op.Inputs[0].ConstVal);
                  Log && Op.CalleeRegisterArgs > Log->FixedCount)
                return true;
          }
          if (Direct && JoinedSP)
            return true;
        }
        return false;
      });
  // Before Go's internal ABI a call passes its arguments on the stack, as
  // call recovery reads them (MedFunc::StackArgumentsOnly) and the HighIR
  // collection does not: a run of one Go function takes them so too, as a
  // run of the whole image does.  Under the internal ABI a call of Go code
  // passes them in Go's registers, in the callee's order
  // (MedCallInfo::ArgumentsInCalleeRegisterOrder), and on the stack past
  // those or where the callee is assembly that takes none (ABI0): the
  // collection numbers a platform's registers, System V's six of Go's nine.
  const auto &Go = Img.ExceptionMetadata.GoModule;
  const bool GoArguments =
      Go && (Go->StackArguments ||
             (Go->RegisterArguments &&
              llvm::any_of(Result.MedFuncs, [&](const MedFunc &F) {
                return llvm::any_of(F.Blocks, [&](const MedBlock &B) {
                  return llvm::any_of(B.Ops, [&](const MedOp &Op) {
                    return Op.Opcode == NdOp::CALL && Op.NumInputs &&
                           Op.Inputs[0].isConst() &&
                           isGoCode(Img, Op.Inputs[0].ConstVal);
                  });
                });
              })));
  // Recovery declares the callees read for their floats.
  const bool FloatingCallees =
      Result.OmittedCallees && !Result.OmittedCallees->FloatResults.empty();
  if (SetupArguments || NeedsCallSetup || GoArguments || FloatingCallees) {
    // Supplemental callee proofs read the same image as the selected bodies.
    const auto Inventory =
        Cache ? PipelineAnalysisCache::SymbolInventory::of(Img, *Cache)
              : nullptr;
    std::optional<ReadOnlyBytesScope> Reads;
    if (Inventory)
      Reads.emplace(Inventory->Fixups);
    // A helper can take a pair of spilled inputs through successive
    // calls to the same leaf. Establish its write boundary before call
    // recovery changes the stores. A selected function alone supplies
    // no callee body from which to prove it.
    const auto FrameLocalLeaves =
        Img.Arch == Arch::X64 && Img.isELF() && Result.MedFuncs.size() > 1
            ? findFrameLocalLeafCallees(Result.MedFuncs, Img.Arch)
            : std::set<va_t>{};
    recoverModuleCallAbi(Img, Result, AllFuncNames,
                         /*SourceDeclarations=*/false,
                         /*SourceParameterReads=*/true, Dbg, PairTails);
    bindWin64LoadResult(Img, Result, Dbg);
    propagateForwardedPointerParams(Result.MedFuncs, Img.Arch,
                                    FrameLocalLeaves);
  } else if (KernelSetup) {
    // No full call recovery here: the direct operands are already final.
    bindX86LinuxDirectOperands(Img, Result.MedFuncs);
    bindKernelPointerArguments(Img, Result, nullptr);
  }
  if (SetupArguments) {
    // A variadic callee takes its call sites' overflow arguments as trailing
    // stack parameters, which MedToHigh seeds where its va_arg walk reads
    // them, as lift mode does for the LLVM emitter.
    finalizeVariadicCallees(Result.MedFuncs, Img.Arch, Img.abiFormat(),
                            Img.Exports, &Img, &Result.callArgumentSources());
  } else {
    // A System V variadic callee's overflow remains the stack its calls
    // store, including when indirect-call recovery ran above.
    sizeVariadicOverflowFromStores(Result.MedFuncs, Img.Arch, Img.abiFormat());
  }
  // A tail call that forwards a multi-register return (`return g(x);`, an
  // import's stub) returns every register its callee returns, as in lift
  // mode; without the remodel the RETURN finds the trailing registers only
  // before the call, which may change them.
  remodelStructReturnForwarderCalls(Img, Result, PairTails);
  unifyRegisterRecordCalls(Img, Result);
  // A va_start forwarder passes C's own va_list only to a parameter that
  // takes one: an import's or a function's named as a routine's va_list form,
  // or one of a function in this image the analysis follows.
  if (llvm::any_of(Result.MedFuncs, [](const MedFunc &MF) {
        return MF.VaListDisplacement.has_value();
      })) {
    const libc::LibCVariant Variant = libc::libcVariantOf(Img);
    markVaListCalls(
        Result.MedFuncs, Img.Arch, Img.abiFormat(), [&](va_t Target) {
          std::string Name = importCalleeCName(Img, Target);
          if (const auto It = AllFuncNames.find(Target);
              Name.empty() && It != AllFuncNames.end() &&
              !isSynthesizedFuncName(It->second))
            Name = cNameOfSymbol(It->second, Img.Format, Img.Arch).str();
          NamedCallee Callee;
          if (const auto Arity = libc::libcArityForSymbol(
                  Name, Variant, getTargetRegInfo(Img.Arch).PointerSize))
            Callee.IntegerParams = static_cast<unsigned>(Arity->IntArgs);
          Callee.VaList = libc::vaListParameter(Name, Variant);
          return Callee;
        });
  }
  refineSourcePointerParameters(Img, Result, Dbg);
  prepareRecoveredSourceStackAccesses(Img, Result, Result.LowFuncs);
  // Both C projections consume these original-machine observations after
  // source ABI remodeling. They never participate in type or call recovery.
  std::map<va_t, const LowFunc *> OriginalFunctions;
  for (const auto &Function : Result.LowFuncs) {
    auto [Found, Inserted] =
        OriginalFunctions.emplace(Function.Entry, &Function);
    if (!Inserted)
      Found->second = nullptr;
  }
  std::vector<uint64_t> ObservationWeights;
  ObservationWeights.reserve(Result.MedFuncs.size());
  for (const auto &Function : Result.MedFuncs) {
    uint64_t Weight = 1;
    if (const auto Original = OriginalFunctions.find(Function.Entry);
        Original != OriginalFunctions.end() && Original->second)
      for (const auto &Block : Original->second->Blocks)
        Weight += Block.Ops.size();
    ObservationWeights.push_back(Weight);
  }
  parallelForEachWeighted(ObservationWeights, [&](auto Claim, size_t Count) {
    for (size_t I; (I = Claim()) < Count;) {
      auto &Function = Result.MedFuncs[I];
      discardUnobservedMIPSFPUpperBits(
          Function, Img, Result.CallEntryFloatingArguments.get(), Dbg);
      Function.FrameBytes.clear();
      Function.ImageBytes = {};
      if (const auto Original = OriginalFunctions.find(Function.Entry);
          Original != OriginalFunctions.end() && Original->second) {
        if (!Function.AnalystStackFrame)
          Function.FrameBytes = observeSourceFrameBytes(*Original->second, Img);
        Function.ImageBytes = observeSourceImageBytes(
            *Original->second, Img, &Result.CallBodyMayWriteGPRs.get());
      }
    }
  });
  pipeline_detail::projectMIPS16EntryCalls(Img, Result.MedFuncs, Dbg);
  // Call-setup recovery adds the parameter an unwritten return register still
  // holds. The settlement above ran before that parameter existed, so a
  // caller reading the preserved register left the function void. Settle
  // again from the recovered parameters.
  settleReturnContracts(Img, Result, Dbg, MedStackProjection::Source);
  // With the parameters and results known, a register that is no parameter
  // and arrives unset where a branch rules its uses out sets nothing those
  // uses see. What a function returns is settled first: the value written
  // here for such a register would count as one the function returns. Each
  // function's arms come from its own body alone.
  std::vector<uint64_t> ArmWeights;
  ArmWeights.reserve(Result.MedFuncs.size());
  for (const MedFunc &MF : Result.MedFuncs) {
    uint64_t Weight = 1;
    for (const MedBlock &Block : MF.Blocks)
      Weight += Block.Ops.size();
    ArmWeights.push_back(Weight);
  }
  parallelForEachWeighted(ArmWeights, [&](auto Claim, size_t Count) {
    for (size_t I; (I = Claim()) < Count;)
      foldGuardedUndefinedArms(Result.MedFuncs[I], Img.Arch);
  });
  // Which pairs' unset high halves no caller reads, over the records, calls
  // and returns the HighIR conversion lowers.
  proveUnsetRecordFieldsUnread(Img, Result, Result.CallersComplete);
}

void Pipeline::buildHighIR(const BinaryImage &Img, const PipelineOptions &Opts,
                           PipelineResult &Result, DebugContext *Dbg) {
  prepareSourceMedIR(Img, Result, Dbg, sharedAnalysisCache(Img, Opts));
  if (!refuseObservedCallReturnReads(Img, Result, refusalFailsRun(Opts), Dbg))
    throw std::runtime_error(Result.Error);
  rebuildHighIR(Img, Opts, Result, Dbg);
}

bool Pipeline::resumeHighIR(const BinaryImage &Img, const PipelineOptions &Opts,
                            PipelineResult &Result, DebugContext *Dbg) {
  if (!Result.Success || !Result.HighIRDeferred)
    return Result.Success;
  if (Result.SourceImage != &Img) {
    Result.Success = false;
    Result.Error = "deferred HighIR belongs to a different image";
    return false;
  }
  Result.Success = pipeline_detail::runHighIRStage(
      Result, [&] { rebuildHighIR(Img, Opts, Result, Dbg); });
  if (Result.Success)
    Result.HighIRDeferred = false;
  return Result.Success;
}

namespace {
// SysV frontends may assume extension at entry. Keep the normal C int
// carrier unless the body only tests the low byte for equality against
// another byte, and independent callers actually supply extended bytes.
bool onlyComparedAsByte(const HighFunc &F, int Parameter) {
  auto IsInput = [Parameter](const HighExpr &E) {
    return E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Param &&
           E.Var.Id == Parameter;
  };
  auto Byte = [&](const HighExpr &E) {
    if (!E.Type || E.Type->Kind != NdTypeKind::Int || E.Type->Size != 1)
      return false;
    if (IsInput(E))
      return E.Var.Size == 1;
    return E.Kind == ExprKind::BinOp && E.Op == NdOp::SUBBYTES &&
           E.Operands.size() == 2 && E.Operands[0] && E.Operands[1] &&
           IsInput(*E.Operands[0]) && E.Operands[1]->Kind == ExprKind::Const &&
           !E.Operands[1]->ConstVal;
  };
  std::vector<const HighExpr *> Work;
  walkStmts(F.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      if (E)
        Work.push_back(E.get());
    });
  });
  bool Compared = false;
  std::set<const HighExpr *> Seen;
  while (!Work.empty()) {
    const auto *E = Work.back();
    Work.pop_back();
    if (!Seen.insert(E).second)
      continue;
    if (IsInput(*E) || E->Kind == ExprKind::Call ||
        E->IntrinsicId != Intrinsic::None)
      return false;
    if (E->Kind == ExprKind::BinOp &&
        (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL) &&
        E->Operands.size() == 2 && E->Operands[0] && E->Operands[1]) {
      const auto &Left = *E->Operands[0];
      const auto &Right = *E->Operands[1];
      const HighExpr *Other = Byte(Left)    ? &Right
                              : Byte(Right) ? &Left
                                            : nullptr;
      if (Other && Other->Type && Other->Type->Kind == NdTypeKind::Int &&
          Other->Type->Size == 1 && Other->Kind != ExprKind::Const) {
        Compared = true;
        Work.push_back(Other);
        continue;
      }
    }
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  return Compared;
}

// A typed frame input changes a source declaration, never the register
// demand, the set of callers or the element scale of an address. Reject
// mixed uses, including a comparison of a byte with anything but zero.
bool readsFrameArgument(const HighFunc &F, int Parameter,
                        pipeline_detail::FrameArgumentKind Kind,
                        std::vector<HighExpr *> &Addresses) {
  using pipeline_detail::FrameArgumentKind;
  auto Input = [Parameter](const HighExpr &E) {
    return (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
           E.Var.Kind == MedVar::Param && E.Var.Id == Parameter;
  };
  auto Accepts = [&](const HighExpr &E) {
    if (Kind == FrameArgumentKind::Flag) {
      if (E.Kind != ExprKind::BinOp ||
          (E.Op != NdOp::INT_EQUAL && E.Op != NdOp::INT_NOTEQUAL) ||
          E.Operands.size() != 2 || !E.Operands[0] || !E.Operands[1])
        return false;
      const auto &V = *E.Operands[0], &Zero = *E.Operands[1];
      return Input(V) && V.Var.Size == 1 && Zero.Kind == ExprKind::Const &&
             !Zero.ConstVal;
    }
    if (E.Kind != ExprKind::Load || !E.Type ||
        E.Type->Kind != NdTypeKind::Int || E.Type->Size != 4 ||
        E.Operands.size() != 1 || !E.Operands[0])
      return false;
    const auto &Address = *E.Operands[0];
    if (Address.Kind != ExprKind::BinOp || Address.Op != NdOp::INT_ADD ||
        Address.Operands.size() != 2 || !Address.Operands[0] ||
        !Address.Operands[1])
      return false;
    const auto &Base = *Address.Operands[0], &Offset = *Address.Operands[1];
    // The aligned mode, owner and group fields of an LP64 GNU stat.
    return Input(Base) && Base.Var.Size == 8 &&
           Offset.Kind == ExprKind::Const &&
           (Offset.ConstVal == 24 || Offset.ConstVal == 28 ||
            Offset.ConstVal == 32);
  };
  std::vector<const HighExpr *> Work;
  walkStmts(F.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      if (E)
        Work.push_back(E.get());
    });
  });
  bool Read = false;
  std::set<const HighExpr *> Seen;
  while (!Work.empty()) {
    const auto *E = Work.back();
    Work.pop_back();
    if (!Seen.insert(E).second)
      continue;
    if (Input(*E))
      return false;
    if (Accepts(*E)) {
      if (Kind == FrameArgumentKind::FileStatus) {
        if (E->Operands[0]->SourcePointerType ||
            E->Operands[0]->Operands[0]->SourcePointerType)
          return false;
        Addresses.push_back(E->Operands[0].get());
      }
      Read = true;
      continue;
    }
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  return Read;
}

void refineObservedSourceInputs(const BinaryImage &Img, PipelineResult &Result,
                                const DebugContext *Dbg) {
  if (Img.Arch != Arch::X64 || !Img.isELF() || Img.ExceptionMetadata.GoModule)
    return;
  const auto &TRI = getTargetRegInfo(Img.Arch);
  std::set<va_t> Targets;
  std::vector<std::pair<va_t, HighParam *>> Candidates;
  pipeline_detail::FrameArguments Roles;
  struct ObservedInput {
    va_t Entry;
    HighParam *Parameter;
    std::vector<HighExpr *> Addresses;
  };
  std::vector<ObservedInput> FrameInputs;
  for (size_t I = 0; I < Result.HighFuncs.size(); ++I) {
    auto &F = Result.HighFuncs[I];
    const auto &M = Result.MedFuncs[I];
    if (F.Params.empty() || F.Params.size() != M.Params.size() ||
        F.Entry != M.Entry || M.SourceTypeHint || M.SourceParametersBound ||
        F.IsVariadic || M.SkippedSSA ||
        (M.CC != CallingConv::SysV_AMD64 && M.CC != CallingConv::CDECL) ||
        Result.CallUserPrototypes.count(F.Entry) || Img.Entry == F.Entry)
      continue;
    for (size_t J = 0; J < F.Params.size() && J < TRI.IntParamRegs.size();
         ++J) {
      auto &P = F.Params[J];
      if (P.RegOff != TRI.IntParamRegs[J] || P.RegOff != M.Params[J].RegOff ||
          !P.Type || !P.Type->SourceName.empty())
        continue;
      using pipeline_detail::FrameArgumentKind;
      const bool Byte = M.Params[J].Size == 1 &&
                        P.Type->Kind == NdTypeKind::Int &&
                        P.Type->Size == TRI.CIntBytes;
      const bool Object = M.Params[J].Size == TRI.PointerSize &&
                          P.Type->Kind == NdTypeKind::Ptr &&
                          P.Type->Size == TRI.PointerSize && P.Type->Pointee &&
                          P.Type->Pointee->Kind == NdTypeKind::Void;
      if ((!Byte && !Object) || Img.findExportAt(F.Entry))
        continue;
      if (Dbg)
        if (const auto D = Dbg->resolveFunction(F.Entry);
            D && D->enteredAt(F.Entry) && !D->Params.empty())
          continue;
      if (Byte && M.CallInfos.empty() && onlyComparedAsByte(F, J)) {
        Targets.insert(F.Entry);
        Candidates.emplace_back(F.Entry, &P);
        continue;
      }
      const auto Role =
          Byte ? FrameArgumentKind::Flag : FrameArgumentKind::FileStatus;
      std::vector<HighExpr *> Addresses;
      if (M.CompleteLiftCoverage && !Img.IsRelocatable &&
          !Img.functionHasBytePatch(F.Entry) &&
          readsFrameArgument(F, J, Role, Addresses)) {
        Roles[F.Entry].emplace(P.RegOff, Role);
        FrameInputs.push_back({F.Entry, &P, std::move(Addresses)});
      }
    }
  }
  pipeline_detail::verifyFrameArguments(Img, Result, Roles);
  for (const auto &[Entry, P, Addresses] : FrameInputs) {
    const auto Found = Roles.find(Entry);
    if (Found == Roles.end())
      continue;
    const auto Role = Found->second.find(P->RegOff);
    if (Role == Found->second.end())
      continue;
    if (Role->second == pipeline_detail::FrameArgumentKind::FileStatus) {
      P->Type = NdType::makePtr(NdType::makeNamedRecord("stat"));
      // An inferred pointer names the carrier, not the declaration of
      // each loaded field. Preserve the byte displacement and the exact
      // signedness of the machine load, even when headers are present.
      for (auto *Address : Addresses) {
        auto &Base = Address->Operands[0];
        if (Base->Kind == ExprKind::Cast)
          continue;
        auto Bytes = std::make_shared<HighExpr>();
        Bytes->Kind = ExprKind::Cast;
        Bytes->CastTo = Bytes->Type = NdType::makeInt(TRI.PointerSize, false);
        Bytes->SourcePointerType = NdType::makePtr(NdType::makeInt(1, false));
        Bytes->Operands = {Base};
        Base = std::move(Bytes);
      }
    } else {
      P->Type = NdType::makeInt(1, false);
      P->Type->SourceName = kSourceBooleanCType;
    }
  }
  const auto Observed =
      pipeline_detail::observeDirectArguments(Img, Result.LowFuncs, Targets);
  for (const auto &[Entry, P] : Candidates) {
    auto Found = Observed.find(Entry);
    if (Found == Observed.end())
      continue;
    std::optional<uint64_t> First;
    bool Different = false;
    if (llvm::all_of(Found->second,
                     [&](const auto &Values) {
                       auto At = Values.find(P->RegOff);
                       if (At == Values.end() || At->second > UINT8_MAX)
                         return false;
                       if (!First)
                         First = At->second;
                       Different |= *First != At->second;
                       return true;
                     }) &&
        Different)
      P->Type = NdType::makeInt(1, false);
  }
}
} // namespace

void Pipeline::rebuildHighIR(const BinaryImage &Img,
                             const PipelineOptions &Opts,
                             PipelineResult &Result, DebugContext *Dbg) {
  for (const MedFunc &Function : Result.MedFuncs)
    MedToHighConverter::validateCallContracts(Function);
  PipelineAnalysisCache *Cache = sharedAnalysisCache(Img, Opts);
  // Same import map as prepareSourceMedIR. Debug and thunk names are this
  // run's overlay; Names removes them after the workers below have joined.
  ImportNameOverlay Names;
  if (std::map<va_t, std::string> *Shared = importAddressNames(Img, Cache))
    Names.adoptShared(Shared, Result.LowFuncs);
  else
    Names.adoptOwned(buildFuncNameMap(Img, Result));
  std::map<va_t, std::string> &AllFuncNames = Names.names();
  for (const auto &[Address, Name] :
       pipeline_detail::debugFunctionNames(Result, AllFuncNames, Dbg))
    Names.assign(Address, Name);

  // detectThunkStubs writes LowFunc entries itself. Remember those values
  // first so an overwrite of an import name is undone with the rest.
  for (const LowFunc &LF : Result.LowFuncs)
    Names.remember(LF.Entry);
  detectThunkStubs(Result.LowFuncs, AllFuncNames);

  // The same direct and indirect targets recur across MedIR operations.
  // Resolve each distinct address before starting workers so absent names do
  // not repeatedly scan the image's full symbol table (including address 0
  // for unresolved indirect calls). Keep the existing naming precedence.
  std::set<va_t> CallTargets;
  for (const MedFunc &MF : Result.MedFuncs)
    for (const MedBlock &B : MF.Blocks)
      for (const MedOp &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
          CallTargets.insert(Op.NumInputs && Op.Inputs[0].isConst()
                                 ? static_cast<va_t>(Op.Inputs[0].ConstVal)
                                 : 0);
  std::map<va_t, std::string> ResolvedCalleeNames;
  MedToHighConverter NameResolver;
  NameResolver.setBinaryImage(&Img);
  NameResolver.setFuncNames(&AllFuncNames);
  // A run that shares the analysis cache names them from its symbol
  // inventory, read once for every run.
  std::shared_ptr<const PipelineAnalysisCache::SymbolInventory> Inventory;
  if (Cache) {
    Inventory = PipelineAnalysisCache::SymbolInventory::of(Img, *Cache);
    NameResolver.setImageFunctionNames(&Inventory->functionNames(Img));
  }
  NameResolver.resolveCalleeNames(CallTargets, ResolvedCalleeNames);
  std::map<va_t, VariadicVectorCallee> VariadicVectorCallees;
  for (const MedFunc &MF : Result.MedFuncs)
    if (MF.takesVectorArgumentRegisters())
      VariadicVectorCallees[MF.Entry] = {MF.VariadicOverflowCount,
                                         MF.VaStartNamedGPRs};

  const size_t Total = Result.MedFuncs.size();
  std::map<va_t, const LowFunc *> ReceiverFunctions;
  if (Dbg && Dbg->hasAuthenticatedObjectExtents())
    for (const auto &Function : Result.LowFuncs)
      ReceiverFunctions.emplace(Function.Entry, &Function);
  // A worker failure invalidates the whole stage. Keep output private until
  // every worker has joined so callers never receive a partially built batch.
  std::vector<HighFunc> Pending(Total);

  // Weight each function by its MedIR op count so the heaviest structurings
  // start first and the tail stays balanced (see parallelForEachWeighted).
  std::vector<uint64_t> Weight(Total, 1);
  std::vector<HighSourceMap> Sources(Total);
  std::set<va_t> RecognizedFunctions;
  for (const auto &Match : Result.LibraryRecognitions)
    RecognizedFunctions.insert(Match.Function);
  for (size_t I = 0; I < Total; ++I) {
    uint64_t W = 1;
    for (const auto &B : Result.MedFuncs[I].Blocks)
      W += B.Ops.size() + B.Phis.size();
    Weight[I] = W;
  }

  parallelForEachWeighted(Weight, [&](auto Claim, size_t N) {
    MedToHighConverter Local;
    Local.setSymbolicSimplification(Opts.SymbolicHighC);
    // The outer helper runs small batches on the caller. Only those batches
    // can lend their unused worker allowance to a large function's independent
    // semantic segments; parallel function workers must not nest another pool.
    Local.setSemanticThreadLimit(
        Total < limits::kMinParallelIRWorkItems ? workerThreadCount() : 1);
    Local.setFuncNames(&AllFuncNames);
    Local.setResolvedCalleeNames(&ResolvedCalleeNames);
    Local.setVariadicVectorCallees(&VariadicVectorCallees);
    Local.setPrototypeArgumentCallees(&Result.CallPrototypeArguments.get());
    for (size_t FI; (FI = Claim()) < N;) {
      const MedFunc &MF = Result.MedFuncs[FI];
      DebugPointerOperands PointerOperands;
      if (const auto Low = ReceiverFunctions.find(MF.Entry);
          Low != ReceiverFunctions.end())
        PointerOperands = debugPointerOperandTypes(Img, *Low->second, MF, *Dbg);
      Local.setSourcePointerResolver({});
      if (!PointerOperands.empty())
        Local.setSourcePointerResolver([&](const MedOp &Op,
                                           const MedVar &Value) -> TypeRef {
          const auto At = PointerOperands.find({Op.Addr, Op.OriginSeq});
          if (At != PointerOperands.end())
            for (const auto &Operand : At->second)
              if (Value == Operand.Value && Value.Size == Operand.Value.Size)
                return Operand.Type;
          return nullptr;
        });
      Local.setDeclaredResultBytes(declaredIntegerResultBytes(Img, Dbg, MF));
      // Explicit machine-state recovery retains fixed guest addresses, as
      // the LLVM and final C emitters do. It supplies no relocation image.
      Local.setBinaryImage(Result.InterpreterMachineSourceABI ? nullptr : &Img);
      Local.setExpressionObserver({});
      Local.setExpressionCloneObserver({});
      Local.setStatementObserver({});
      Local.setObservationReset({});
      std::map<const HighExpr *, std::vector<size_t>> SourceIndex;
      bool SourceOverflow = false;
      size_t ExpressionSources = 0;
      size_t SourceWork =
          ::neverd::limits::pipeline::kPipelineHighIRSourceWorkBudget;
      std::vector<const sigs::LibraryRecognition *> SourceRegions;
      for (const auto &R : Result.LibraryRecognitions)
        if (R.Function == MF.Entry && R.Isolated &&
            R.Scope != sigs::LibraryFeatureScope::WholeFunction)
          SourceRegions.push_back(&R);
      auto DiscardExpressions = [&] {
        // Library matching follows and clones expression DAGs. Its bounded
        // optional evidence must not erase the one-per-lowering-event
        // statement identities needed to navigate an already admitted body.
        std::erase_if(Sources[FI], [](const auto &Source) {
          return Source.Kind == HighSourceKind::Expression;
        });
        SourceIndex.clear();
        for (size_t I = 0; I < Sources[FI].size(); ++I)
          if (const auto E = Sources[FI][I].Expression.lock())
            SourceIndex[E.get()].push_back(I);
        SourceOverflow = true;
      };
      auto Append = [&](sigs::LibraryOccurrence Occurrence,
                        const std::shared_ptr<const HighExpr> &Expr,
                        HighSourceKind Kind = HighSourceKind::Expression,
                        std::optional<StmtKind> StatementKind = std::nullopt,
                        std::optional<uint8_t> ExpressionKind = std::nullopt) {
        if (Kind == HighSourceKind::Expression) {
          if (SourceOverflow)
            return;
          if (ExpressionSources >=
              ::neverd::limits::pipeline::
                  kPipelineHighIRMaxExpressionObservations) {
            DiscardExpressions();
            return;
          }
          ++ExpressionSources;
        }
        if (Expr)
          SourceIndex[Expr.get()].push_back(Sources[FI].size());
        Sources[FI].push_back(
            {MF.Entry, Occurrence, Expr, Kind, StatementKind, ExpressionKind});
      };
      auto Observe = [&](sigs::LibraryOccurrence Occurrence,
                         const ExprPtr &Expr) {
        if (SourceOverflow)
          return;
        Append(Occurrence, Expr);
        for (const auto *R : SourceRegions) {
          auto Contains = [&](const auto &O) {
            return std::binary_search(R->Occurrences.begin(),
                                      R->Occurrences.end(), O);
          };
          if (!Contains(Occurrence))
            continue;
          std::set<sigs::LibraryOccurrence> Origins;
          std::set<const HighExpr *> Seen;
          std::vector<ExprPtr> Pending;
          Expr->forEachChildExpr([&](const auto &E) { Pending.push_back(E); });
          while (!Pending.empty()) {
            if (!SourceWork || SourceOverflow) {
              if (!SourceOverflow)
                DiscardExpressions();
              return;
            }
            --SourceWork;
            auto E = Pending.back();
            Pending.pop_back();
            if (!E || !Seen.insert(E.get()).second ||
                (E->Kind != ExprKind::BinOp && E->Kind != ExprKind::UnaryOp &&
                 E->Kind != ExprKind::Cast && E->Kind != ExprKind::BitCast &&
                 E->Kind != ExprKind::Addr))
              continue;
            if (auto At = SourceIndex.find(E.get()); At != SourceIndex.end())
              for (size_t I : At->second) {
                const auto &S = Sources[FI][I];
                if (S.Kind == HighSourceKind::Expression &&
                    S.Expression.lock() == E && Contains(S.Occurrence))
                  Origins.insert(S.Occurrence);
              }
            Pending.insert(Pending.end(), E->Operands.begin(),
                           E->Operands.end());
          }
          for (auto O : Origins)
            if (O != Occurrence)
              Append(O, Expr);
        }
      };
      // Simplification can replace the comparison in an if. At the
      // exact move, resolve that if with the ordinary navigation rules,
      // then keep its surviving comparison by weak identity. Do not map
      // another loop or expression merely because its address agrees.
      std::optional<HighStatementSourceIndex> BeforeMove;
      auto MovingBranch = [&](const HighStmt &Branch, const HighStmt &Moved) {
        if (!BeforeMove)
          BeforeMove.emplace(Sources[FI]);
        if (auto Origin = BeforeMove->lookup(MF.Entry, Branch)) {
          // Keep the identity of the surviving expression. A saved test
          // becomes an assignment; a counted loop can replace the guard
          // and the latch with a new induction comparison.
          const auto S = observeHighStatement(MF.Entry, *Origin, Moved);
          Append(*Origin, S.Expression.lock(), S.Kind, S.StatementKind,
                 S.ExpressionKind);
        }
      };
      Local.setStatementObserver(
          [&](const MedOp &Op, const HighStmt &S) {
            const auto Source =
                observeHighStatement(MF.Entry, {Op.Addr, Op.OriginSeq}, S);
            Append(Source.Occurrence, Source.Expression.lock(), Source.Kind,
                   Source.StatementKind, Source.ExpressionKind);
            if (S.Kind == StmtKind::Store && S.StoreVal)
              Append(Source.Occurrence, S.StoreVal,
                     HighSourceKind::StoreValueExpression, S.Kind,
                     static_cast<uint8_t>(S.StoreVal->Kind));
          },
          MovingBranch);
      Local.setObservationReset([&] {
        BeforeMove.reset();
        Sources[FI].clear();
        SourceIndex.clear();
        SourceOverflow = false;
        ExpressionSources = 0;
        SourceWork =
            ::neverd::limits::pipeline::kPipelineHighIRSourceWorkBudget;
      });
      Local.setExpressionObserver(
          [&, FI](const MedOp &Op, const ExprPtr &Expr) {
            // Unlike optional library expression coverage, a navigation
            // observation follows one actual lowering event, without walking
            // its operands or inheriting a synthetic PHI's branch address.
            if (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::COND_BR)
              if (auto Source = observeHighComputation(
                      MF.Entry, {Op.Addr, Op.OriginSeq}, Expr))
                Append(Source->Occurrence, Expr, Source->Kind,
                       Source->StatementKind, Source->ExpressionKind);
            if (RecognizedFunctions.contains(MF.Entry))
              Observe({Op.Addr, Op.OriginSeq}, Expr);
          });
      Local.setExpressionCloneObserver([&](const ExprPtr &From,
                                           const ExprPtr &To) {
        auto At = SourceIndex.find(From.get());
        if (At == SourceIndex.end())
          return;
        // Appending optional coverage can discard/reindex its entries.
        // Snapshot these observations before following explicit clones.
        HighSourceMap Originals;
        for (size_t I : At->second)
          if (Sources[FI][I].Expression.lock() == From)
            Originals.push_back(Sources[FI][I]);
        for (const auto &S : Originals) {
          if (S.Kind == HighSourceKind::Expression)
            Observe(S.Occurrence, To);
          else
            Append(S.Occurrence, To, S.Kind, S.StatementKind, S.ExpressionKind);
        }
      });
      auto keepIdentity = [&] {
        HighFunc &HF = Pending[FI];
        HF.Name = MF.Name;
        HF.Entry = MF.Entry;
        HF.OriginalSize = MF.OriginalSize;
        HF.DebugName = MF.DebugName;
        HF.SourceFile = MF.SourceFile;
        HF.SourceLine = MF.SourceLine;
        HF.ExceptionMetadata = MF.ExceptionMetadata;
        HF.AnalysisOnly = MF.AnalysisOnly;
        HF.HasUnresolvedSEHFrame = MF.HasUnresolvedSEHFrame;
        HF.ReturnType = MF.ReturnType ? MF.ReturnType : NdType::makeInt(4);
        HF.ReturnsNoValue = MF.ReturnsNoValue;
        HF.SourceTypeHint = MF.SourceTypeHint;
        if (!MF.Blocks.empty()) {
          fillUnstructuredGotoSkeleton(HF, MF);
          return;
        }
        if (FI >= Result.LowFuncs.size() || Result.LowFuncs[FI].Blocks.empty())
          return;
        const LowFunc &LF = Result.LowFuncs[FI];
        MedFunc FromLow;
        FromLow.Name = LF.Name;
        FromLow.Entry = LF.Entry;
        FromLow.ExceptionMetadata = LF.ExceptionMetadata;
        FromLow.AnalysisOnly = LF.AnalysisOnly;
        HF.AnalysisOnly |= LF.AnalysisOnly;
        for (const auto &LB : LF.Blocks) {
          MedBlock MB;
          MB.Id = LB.Id;
          MB.StartAddr = LB.StartAddr;
          MB.EndAddr = LB.EndAddr;
          MB.Succs = LB.Succs;
          MB.Preds = LB.Preds;
          FromLow.Blocks.push_back(std::move(MB));
        }
        if (HF.Name.empty())
          HF.Name = LF.Name;
        if (!HF.ExceptionMetadata)
          HF.ExceptionMetadata = LF.ExceptionMetadata;
        fillUnstructuredGotoSkeleton(HF, FromLow);
      };
      if (MF.Blocks.empty()) {
        keepIdentity();
        Pending[FI].ConversionFailure = "no MedIR body";
        continue;
      }
      try {
        Pending[FI] = Local.convert(MF, Img.Arch);
        auto &HF = Pending[FI];
        if (const auto Low = ReceiverFunctions.find(MF.Entry);
            Low != ReceiverFunctions.end())
          HF.DebugCallReceiverTypes =
              debugCallReceiverTypes(Img, *Low->second, MF, HF, *Dbg);
        // Structuring may invert or simplify an If condition. Its statement
        // retains the original branch address even when the expression root
        // changes; bind only an unambiguous original branch at that address.
        if (RecognizedFunctions.contains(MF.Entry)) {
          std::map<va_t, std::vector<sigs::LibraryOccurrence>> Branches;
          for (const auto &B : MF.Blocks)
            for (const auto &Op : B.Ops)
              if (!Op.Dead && Op.Opcode == NdOp::COND_BR &&
                  Op.Addr != InvalidVA && Op.OriginSeq >= 0)
                Branches[Op.Addr].push_back({Op.Addr, Op.OriginSeq});
          walkStmts(HF.Body, [&](const HighStmt &S) {
            if (!S.Cond)
              return;
            auto At = Branches.find(S.sourceAddress());
            if (At != Branches.end() && At->second.size() == 1)
              Observe(At->second.front(), S.Cond);
          });
        }
        HF.OriginalSize = MF.OriginalSize;
        HF.DebugName = MF.DebugName;
        HF.SourceFile = MF.SourceFile;
        HF.SourceLine = MF.SourceLine;
        if (!HF.ExceptionMetadata)
          HF.ExceptionMetadata = MF.ExceptionMetadata;
        // Structuring can yield an empty body even when MedIR/LowIR exist.
        // Identity-only HighFuncs become trap stubs in HighC; emit a goto
        // skeleton instead so coverage cannot treat them as silent success.
        if (HF.Body.empty()) {
          keepIdentity();
          HF.ConversionFailure = "conversion produced no body";
        }
      } catch (const std::exception &Error) {
        keepIdentity();
        Pending[FI].ConversionFailure = Error.what();
        llvm::errs() << "pipeline: highir threw on " << MF.Name << " at 0x"
                     << llvm::utohexstr(MF.Entry) << ": " << Error.what()
                     << "\n";
      } catch (...) {
        keepIdentity();
        Pending[FI].ConversionFailure = "HighIR conversion failed";
        llvm::errs() << "pipeline: highir threw on " << MF.Name << " at 0x"
                     << llvm::utohexstr(MF.Entry) << "\n";
      }
    }
  });
  Result.HighFuncs = std::move(Pending);
  pipeline_detail::refineThumbByteInputs(Img, Result, Dbg);
  refineObservedSourceInputs(Img, Result, Dbg);
  Result.HighSources.clear();
  for (auto &Source : Sources)
    for (auto &Observation : Source)
      if ((Observation.Kind != HighSourceKind::Expression &&
           Observation.Kind != HighSourceKind::ComputationExpression) ||
          !Observation.Expression.expired())
        Result.HighSources.push_back(std::move(Observation));
}

} // namespace neverd
