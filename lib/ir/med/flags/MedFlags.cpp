//===- MedFlags.cpp - CPU flags analysis for MedIR -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MedIR CPU flags modeling and simplification.  Eliminates flag register
/// operations by pattern-matching NdOp flag chains (BOOL_AND/OR/NOT over
/// individual flag bits) back to high-level CondCodes, then replacing
/// them with direct comparison operations.
///
/// Architecture-generic framework lives here; compound flag patterns
/// (e.g. x86 EFLAGS combinations) are dispatched to per-target files
/// via resolveCompoundFlagPattern().
///
/// Three passes per basic block:
///   1. COND_BR -- simplify branch conditions
///   2. SETCC  -- simplify INT_ZEXT from flag expressions
///   3. SELECT -- simplify SELECT condition operands
/// Then one over the function, for the conditions whose flags another block
/// sets (MedFlagConditions.cpp).
///
//===----------------------------------------------------------------------===//

#include "MedFlagsDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedConstantPropagation.h"

#include "llvm/ADT/StringMap.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace neverd {

//===----------------------------------------------------------------------===//
// Sub-pattern classification (shared with per-target compound resolvers)
//===----------------------------------------------------------------------===//

// Only SF == OF (N == V) represents signed >=. In particular, a normalized
// read of one flag (flag != 0) is not a signed comparison. REP status packs
// contain one such read per flag, each of which may have a different value.
static bool comparesSignAndOverflow(const MedOp &Op, const TargetRegInfo &TRI) {
  if (Op.NumInputs != 2 || Op.Inputs[0].Kind != MedVar::Flag ||
      Op.Inputs[1].Kind != MedVar::Flag || TRI.FlagNF == TRI.FlagVF)
    return false;
  const auto A = Op.Inputs[0].RegOff;
  const auto B = Op.Inputs[1].RegOff;
  return (A == TRI.FlagNF && B == TRI.FlagVF) ||
         (B == TRI.FlagNF && A == TRI.FlagVF);
}

SubPatInfo classifySubPat(const std::vector<MedOp> &Ops, const MedVar &Var,
                          int SearchStart, const TargetRegInfo &TRI) {
  if (Var.Kind == MedVar::Flag)
    return {FlagSubPat::DirectFlag, Var.RegOff};

  for (int M = SearchStart; M >= 0; --M) {
    if (Ops[M].Output.Id != Var.Id || Ops[M].Output.SSAVer != Var.SSAVer)
      continue;
    const auto &Def = Ops[M];
    if (Def.Opcode == NdOp::BOOL_NOT && Def.Inputs[0].Kind == MedVar::Flag)
      return {FlagSubPat::InvertedFlag, Def.Inputs[0].RegOff};

    if (Def.Opcode == NdOp::INT_EQUAL && comparesSignAndOverflow(Def, TRI))
      return {FlagSubPat::FlagsEqual, 0};
    if (Def.Opcode == NdOp::INT_NOTEQUAL && comparesSignAndOverflow(Def, TRI))
      return {FlagSubPat::FlagsNotEqual, 0};
    break;
  }
  return {};
}

namespace {

/// The blocks that read a value version: the first one, and whether any
/// other block reads it too.
struct UseBlockSet {
  int First = -1;
  bool Others = false;

  void insert(int Block) {
    if (First < 0)
      First = Block;
    else if (Block != First)
      Others = true;
  }
  /// Whether a block other than \p Block reads the value.
  bool readOutside(int Block) const { return Others || First != Block; }
};

/// Use blocks by value display name.
using UseBlockMap = llvm::StringMap<UseBlockSet>;

//===----------------------------------------------------------------------===//
// Architecture dispatch for compound flag patterns
//===----------------------------------------------------------------------===//

CondCode resolveCompoundFlagPattern(const std::vector<MedOp> &Ops,
                                    const MedOp &Def, int DefIdx,
                                    const TargetRegInfo &TRI) {
  switch (TRI.TheArch) {
  case Arch::X64:
  case Arch::X86:
    return resolveCompoundFlagPatternX86(Ops, Def, DefIdx, TRI);
  case Arch::AArch64:
  case Arch::ARM:
    return resolveCompoundFlagPatternARM(Ops, Def, DefIdx, TRI);
  default:
    return CondCode::Invalid;
  }
}

//===----------------------------------------------------------------------===//
// Architecture dispatch for carry/overflow flag-source matching
//===----------------------------------------------------------------------===//

// Whether a carry/overflow condition's flag may be folded against \p Cmp.
// x86 restricts this to a CMP that actually produced CF/OF (MedFlagsX86.cpp);
// other architectures impose no such restriction here, so folding is allowed.
bool carryFlagMatchesCmp(const std::vector<MedOp> &Ops, int ConsumerIdx,
                         CondCode CC, const CmpSource &Cmp,
                         const TargetRegInfo &TRI) {
  switch (TRI.TheArch) {
  case Arch::X64:
  case Arch::X86:
    return carryFlagMatchesCmpX86(Ops, ConsumerIdx, CC, Cmp, TRI);
  default:
    return true;
  }
}

//===----------------------------------------------------------------------===//
// resolveCondFromChain -- walk backward through flag ops to determine CondCode
//===----------------------------------------------------------------------===//

CondCode resolveCondFromChain(const std::vector<MedOp> &Ops,
                              const MedVar &CondVar, int SearchStart,
                              const TargetRegInfo &TRI) {
  // Jcc that reads ZF/CF/SF/OF directly (`jz` after `test [r8],4`) never
  // wraps the flag in COPY/BOOL_NOT.  The producer is INT_EQUAL ZF, t, 0
  // (or INT_SLESS for SF).  That is a flag write, not a condition chain, so
  // map the flag itself.
  if (CondVar.Kind == MedVar::Flag)
    return TRI.singleFlagCond(CondVar.RegOff, false);

  for (int J = SearchStart; J >= 0; --J) {
    const auto &Def = Ops[J];
    if (Def.Output.Id != CondVar.Id || Def.Output.SSAVer != CondVar.SSAVer)
      continue;

    // Single-flag patterns (architecture-generic via TRI)
    if (Def.Opcode == NdOp::COPY && Def.Inputs[0].Kind == MedVar::Flag)
      return TRI.singleFlagCond(Def.Inputs[0].RegOff, false);

    if (Def.Opcode == NdOp::BOOL_NOT && Def.Inputs[0].Kind == MedVar::Flag)
      return TRI.singleFlagCond(Def.Inputs[0].RegOff, true);

    // Two-flag equality (generic: SF==OF on x86, N==V on ARM → SGE)
    if (Def.Opcode == NdOp::INT_EQUAL && comparesSignAndOverflow(Def, TRI))
      return CondCode::SGE;
    if (Def.Opcode == NdOp::INT_NOTEQUAL && comparesSignAndOverflow(Def, TRI))
      return CondCode::SLT;

    // Compound flag patterns (architecture-specific dispatch)
    if ((Def.Opcode == NdOp::BOOL_AND || Def.Opcode == NdOp::BOOL_OR) &&
        Def.NumInputs >= 2) {
      CondCode CC = resolveCompoundFlagPattern(Ops, Def, J, TRI);
      if (CC != CondCode::Invalid)
        return CC;
    }

    // BOOL_NOT of a compound expression → invert the inner result
    if (Def.Opcode == NdOp::BOOL_NOT && Def.Inputs[0].Kind != MedVar::Flag) {
      CondCode Inner = resolveCondFromChain(Ops, Def.Inputs[0], J - 1, TRI);
      if (Inner != CondCode::Invalid)
        return invertCond(Inner);
    }

    break;
  }
  return CondCode::Invalid;
}

//===----------------------------------------------------------------------===//
// buildCmpOp -- construct a comparison MedOp from CondCode + operands
//===----------------------------------------------------------------------===//

MedOp buildCmpOp(CondCode CC, const MedVar &A, const MedVar &B,
                 const MedVar &OutputVar, va_t Addr) {
  MedOp Op;
  Op.Addr = Addr;
  Op.Output = OutputVar;
  Op.Output.Kind = MedVar::Temp;
  Op.Output.Size = 1;
  // Every VS fold here requires a genuine INT_SUB source. Its V flag is the
  // signed overflow of A-B (INT_SBOR), not the overflow of A+B (INT_SOVF).
  // ADD-derived VS conditions stay in the original flag chain.
  Op.Opcode = CC == CondCode::VS ? NdOp::INT_SBOR : condToOpcode(CC);
  // These comparisons cannot observe the bits of an identical SSA value.
  // Materialize their boolean here, before source emission would turn an
  // otherwise unused incoming register into an unknown-state guard. Distinct
  // reads and unspecified values are not interchangeable SSA observations.
  if (const auto Known = selfComparisonConstant(Op.Opcode, A, B)) {
    Op.Opcode = NdOp::COPY;
    Op.addInput(MedVar::makeConst(*Known, 1));
    return Op;
  }
  if (condSwapsOperands(CC)) {
    Op.addInput(B);
    Op.addInput(A);
  } else {
    Op.addInput(A);
    Op.addInput(B);
  }
  return Op;
}

//===----------------------------------------------------------------------===//
// markFlagChainDead -- mark flag-producing ops and condition chain as dead
//===----------------------------------------------------------------------===//

void markFlagChainDead(std::vector<MedOp> &Ops, int Start,
                       const MedVar &CondVar, int CurBlock,
                       const UseBlockMap &UseBlocks) {
  // A single flag-producing instruction may feed more than one consumer.
  //  * Same block: on ARM a `cmp` sets the carry read by *both* a predicated
  //    `cmphs` (a COND_BR we rewrite) *and* a predicated `mov rd,rm,lsl #n`
  //    (a SELECT whose carry Pass 3 cannot fold).
  //  * Across blocks: ARM keeps the NZCV flags live past the conditional
  //    branch that splits a `cmp` from a following predicated instruction
  //    (`cmp; beq L; subge ...` — the `subge` GE test reads N/V in the
  //    fall-through block).
  // Eliminating the flag for one consumer must not delete it while another
  // still reads it, or the surviving predicate silently reads a stale
  // loop-carried/live-in flag.  Keep any flag with a surviving use.
  auto hasSurvivingUse = [&](const MedVar &Out, int DefIdx) -> bool {
    auto It = UseBlocks.find(Out.display());
    if (It != UseBlocks.end() && It->second.readOutside(CurBlock))
      return true; // consumed by another basic block
    for (int U = 0; U < static_cast<int>(Ops.size()); ++U) {
      if (U == DefIdx)
        continue;
      const auto &Op = Ops[U];
      if (Op.Dead)
        continue;
      for (uint8_t K = 0; K < Op.NumInputs; ++K) {
        const auto &In = Op.Inputs[K];
        if (In.Kind == Out.Kind && In.Id == Out.Id && In.SSAVer == Out.SSAVer &&
            In.RegOff == Out.RegOff)
          return true;
      }
    }
    return false;
  };
  for (int J = Start; J >= 0; --J) {
    auto &Prev = Ops[J];
    if (Prev.Output.Kind == MedVar::Flag) {
      if (!hasSurvivingUse(Prev.Output, J))
        Prev.Dead = true;
      continue;
    }
    if (Prev.Output.Id == CondVar.Id && Prev.Output.SSAVer == CondVar.SSAVer) {
      Prev.Dead = true;
      continue;
    }
    bool AllFlagInputs = Prev.NumInputs > 0;
    for (uint8_t K = 0; K < Prev.NumInputs; ++K) {
      if (Prev.Inputs[K].Kind != MedVar::Flag &&
          Prev.Inputs[K].Kind != MedVar::Temp) {
        AllFlagInputs = false;
        break;
      }
    }
    if (AllFlagInputs &&
        (Prev.Opcode == NdOp::BOOL_NOT || Prev.Opcode == NdOp::BOOL_AND ||
         Prev.Opcode == NdOp::BOOL_OR || Prev.Opcode == NdOp::INT_EQUAL ||
         Prev.Opcode == NdOp::INT_NOTEQUAL) &&
        !hasSurvivingUse(Prev.Output, J))
      // A compound boolean (e.g. the BOOL_NOT that CCMP/CCMN uses to derive its
      // conditional C flag, CmpC = !borrow) can still feed a live consumer such
      // as the ccmp's own `SELECT C,cond,CmpC,#nzcv`.  Only the flag-output
      // branch above guarded against surviving uses; mirroring that guard here
      // stops the cond-chain cleanup from killing a temp the result SELECTs
      // still read (genuine dead chain ops are killed consumer-first, so their
      // producers correctly see no surviving use on later iterations).
      Prev.Dead = true;
    if (Prev.Opcode == NdOp::INT_SUB || Prev.Opcode == NdOp::INT_AND)
      break;
  }
}

//===----------------------------------------------------------------------===//
// findCmpSource -- locate the CMP/TEST operands from SUB/AND before flags
//===----------------------------------------------------------------------===//

/// Conditions whose fold to a comparison of the flag source's operands is only
/// sound after a genuine subtraction (a real CMP/SUB):
///   * Carry/overflow conditions (ULT/ULE/UGT/UGE depend on CF, VS on OF).
///   * Signed relations (SLT/SGE read SF^OF; SLE/SGT read ZF|(SF^OF)) depend
///     on OF as well.
/// After a real CMP these map to `A <cmp> B` of the SUB operands.  After an ADD
/// (CF=INT_CARRY, OF=INT_SOVF), a register-writing SUB whose result is
/// re-read through a SUBBYTES (findCmpSource lands on its else branch with
/// B=0), or a logical op (CF=OF=0), the fold collapses to `result <cmp> 0`
/// which silently drops the carry/overflow bit and miscompiles on overflow — so
/// MedFlags must leave them unfolded for the emitter to lower the genuine flag
/// chain.  EQ/NE read ZF only (result==0) and remain foldable after any flag
/// source.
bool condNeedsGenuineSub(CondCode CC) {
  return CC == CondCode::ULT || CC == CondCode::ULE || CC == CondCode::UGT ||
         CC == CondCode::UGE || CC == CondCode::VS || CC == CondCode::SLT ||
         CC == CondCode::SGE || CC == CondCode::SLE || CC == CondCode::SGT;
}

/// True when \p CondVar resolves to a LONE sign flag — the single-flag pattern
/// COPY(NF) / BOOL_NOT(NF) that x86 `js`/`jns`/`sets`/`setns` and the ARM
/// N-flag conditions lift to.  resolveCondFromChain maps such a chain to
/// SLT/SGE, but a lone sign flag is the sign of the WRAPPED result `(A-B) <s
/// 0`, not the overflow-corrected signed comparison `A <s B` (= SF^OF, the
/// two-flag INT_NOTEQUAL(NF,VF) pattern).  They diverge exactly when A-B
/// overflows, so folding it to a comparison of the CMP operands drops the
/// overflow correction; keep it unfolded for the emitter to lower the genuine
/// sign-of-result chain.
bool condIsLoneSignFlag(const std::vector<MedOp> &Ops, const MedVar &CondVar,
                        int SearchStart, const TargetRegInfo &TRI) {
  if (CondVar.Kind == MedVar::Flag)
    return CondVar.RegOff == TRI.FlagNF;
  for (int J = SearchStart; J >= 0; --J) {
    const auto &Def = Ops[J];
    if (Def.Output.Id != CondVar.Id || Def.Output.SSAVer != CondVar.SSAVer)
      continue;
    if ((Def.Opcode == NdOp::COPY || Def.Opcode == NdOp::BOOL_NOT) &&
        Def.NumInputs >= 1 && Def.Inputs[0].Kind == MedVar::Flag)
      return Def.Inputs[0].RegOff == TRI.FlagNF;
    if (Def.Opcode == NdOp::BOOL_NOT && Def.NumInputs >= 1 &&
        Def.Inputs[0].Kind != MedVar::Flag)
      return condIsLoneSignFlag(Ops, Def.Inputs[0], J - 1, TRI);
    break;
  }
  return false;
}

CmpSource findCmpSource(const std::vector<MedOp> &Ops, int SearchEnd,
                        const TargetRegInfo &TRI) {
  CmpSource Result;
  for (int I = SearchEnd; I >= 0; --I) {
    const auto &Op = Ops[I];
    if (Op.Output.Kind == MedVar::Flag &&
        (Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_SLESS) &&
        Op.NumInputs >= 2) {
      if (TRI.FlagPF != 0 && Op.Output.RegOff == TRI.FlagPF)
        continue;

      const auto &ResultVar = Op.Inputs[0];
      for (int J = I - 1; J >= 0; --J) {
        const auto &Prev = Ops[J];
        if (Prev.Output.Id != ResultVar.Id ||
            Prev.Output.SSAVer != ResultVar.SSAVer || Prev.NumInputs < 1)
          continue;
        Result.Result = ResultVar;
        Result.SourceOpIndex = J;
        Result.FlagOpIndex = I;
        if (Prev.Opcode == NdOp::INT_SUB) {
          // A-A compares equal for every input. Keep both operands; replacing
          // the second with zero would instead test A itself, as TEST does.
          Result.A = Prev.Inputs[0];
          Result.B = Prev.Inputs[1];
          Result.FromSub = true;
        } else if (Prev.Opcode == NdOp::INT_AND &&
                   Prev.Inputs[0] == Prev.Inputs[1]) {
          Result.A = Prev.Inputs[0];
          Result.B = MedVar::makeConst(0, Prev.Inputs[0].Size,
                                       ConstantAddressProvenance::Scalar);
        } else if (Prev.Opcode == NdOp::INT_AND) {
          Result.A = ResultVar;
          Result.B = MedVar::makeConst(0, ResultVar.Size,
                                       ConstantAddressProvenance::Scalar);
        } else {
          Result.A = Prev.Output;
          Result.B = MedVar::makeConst(0, Prev.Output.Size,
                                       ConstantAddressProvenance::Scalar);
        }
        Result.Valid = true;
        break;
      }
      if (Result.Valid)
        break;
    }
  }
  return Result;
}

/// The flag bits a high-level condition tests (architecture-generic offsets via
/// TRI).  Shared by the conditional-flag and FP-flag guards below.
std::vector<uint64_t> flagsForCond(CondCode CC, const TargetRegInfo &TRI) {
  switch (CC) {
  case CondCode::EQ:
  case CondCode::NE:
    return {TRI.FlagZF};
  case CondCode::SLT:
  case CondCode::SGE:
    return {TRI.FlagNF, TRI.FlagVF};
  case CondCode::SLE:
  case CondCode::SGT:
    return {TRI.FlagZF, TRI.FlagNF, TRI.FlagVF};
  case CondCode::ULT:
  case CondCode::UGE:
    return {TRI.FlagCF};
  case CondCode::ULE:
  case CondCode::UGT:
    return {TRI.FlagCF, TRI.FlagZF};
  case CondCode::VS:
    return {TRI.FlagVF};
  default:
    return {};
  }
}

/// Whether the flag value defined at \p DefIdx originates from an FP compare.
/// UCOMISS/COMISD/FUCOMI write ZF/CF/PF as BOOL_OR/BOOL_NOT/COPY chains over
/// FLOAT_EQUAL/FLOAT_LESS/FLOAT_ISNAN temps; trace those temp producers back so
/// a flag set by an FP compare is recognised even when later partial-register
/// merges (a preceding SETcc's `reg & 0xFF..00`) sit between it and the
/// consumer.
bool flagDefTracesToFP(const std::vector<MedOp> &Ops, int DefIdx) {
  if (isFloatCompareOpcode(Ops[DefIdx].Opcode))
    return true;
  std::vector<MedVar> Work;
  auto pushTemps = [&](const MedOp &Op) {
    for (uint8_t K = 0; K < Op.NumInputs; ++K)
      if (Op.Inputs[K].Kind == MedVar::Temp)
        Work.push_back(Op.Inputs[K]);
  };
  pushTemps(Ops[DefIdx]);
  for (int Budget = ::neverd::limits::ir::kMedFlagsFlagDefTracesToFPBudget;
       !Work.empty() && Budget > 0; --Budget) {
    MedVar V = Work.back();
    Work.pop_back();
    for (int J = DefIdx - 1; J >= 0; --J) {
      const auto &P = Ops[J];
      if (P.Output.Kind != MedVar::Temp || P.Output.Id != V.Id ||
          P.Output.SSAVer != V.SSAVer)
        continue;
      if (isFloatCompareOpcode(P.Opcode))
        return true;
      if (P.Opcode == NdOp::BOOL_OR || P.Opcode == NdOp::BOOL_AND ||
          P.Opcode == NdOp::BOOL_NOT || P.Opcode == NdOp::COPY)
        pushTemps(P);
      break;
    }
  }
  return false;
}

/// Whether the nearest definition of any flag read by \p CC is FP-derived.
/// findCmpSource only reconstructs integer CMP/TEST operands, so folding a
/// condition whose flag came from an FP compare (UCOMISS etc.) would substitute
/// the wrong source — keep it unfolded for the emitter to lower the FP flag
/// chain.  Walking to the actual flag definition (not a positional opcode scan)
/// is robust against an intervening SETcc partial-register-merge INT_AND/INT_OR
/// that would otherwise mask the FP compare.
bool condReadsFPFlag(const std::vector<MedOp> &Ops, int ConsumerIdx,
                     CondCode CC, const TargetRegInfo &TRI) {
  for (uint64_t Off : flagsForCond(CC, TRI))
    for (int J = ConsumerIdx; J >= 0; --J) {
      const auto &D = Ops[J];
      if (D.Output.Kind != MedVar::Flag || D.Output.RegOff != Off)
        continue;
      if (flagDefTracesToFP(Ops, J))
        return true;
      break; // only the nearest definition of this flag matters
    }
  return false;
}

/// A conditional compare (CCMP/CCMN/FCCMP) redefines NZCV through SELECT ops
/// *after* the CMP that produced its guard condition.  When the flag a
/// condition reads is most-recently defined by such a SELECT, findCmpSource's
/// CMP is stale and folding the condition to a comparison of that CMP's
/// operands is wrong (AArch64 `cmp; ccmp; csinc` — the csinc reads the ccmp's
/// conditional Z, not the cmp's).  Detect a SELECT-defined flag and leave the
/// condition unfolded so the emitter lowers the genuine NZCV chain.  Harmless
/// on x86 (no flag is ever SELECT-defined there).
bool condReadsConditionalFlag(const std::vector<MedOp> &Ops, int ConsumerIdx,
                              CondCode CC, const TargetRegInfo &TRI) {
  std::vector<uint64_t> Flags = flagsForCond(CC, TRI);
  if (Flags.empty())
    return false;
  for (uint64_t Off : Flags)
    for (int J = ConsumerIdx; J >= 0; --J) {
      const auto &D = Ops[J];
      if (D.Output.Kind != MedVar::Flag || D.Output.RegOff != Off)
        continue;
      if (D.Opcode == NdOp::SELECT)
        return true; // conditionally-set flag (ccmp); CMP is stale
      // A flag *transform* — an op that reads a flag register to produce this
      // flag (AArch64 XAFLAG/AXFLAG/CFINV, which rewrite NZCV from the existing
      // flags) — leaves the prior CMP stale.  Folding the condition back to
      // that CMP's operands would skip the transform, so leave it unfolded and
      // let the emitter lower the genuine flag chain.  Fresh comparison setters
      // (INT_EQUAL/INT_SLESS/INT_CARRY/... and ADC/SBC's BOOL_OR over carry
      // temps) read GP values, not flags, so they are unaffected.
      for (uint8_t K = 0; K < D.NumInputs; ++K)
        if (D.Inputs[K].Kind == MedVar::Flag)
          return true;
      break; // nearest def is a fresh comparison flag setter
    }
  return false;
}

/// The fold compares the operands of the instruction whose flag findCmpSource
/// stopped at, so each flag the condition reads must still hold that
/// instruction's value.  A later instruction that redefines one leaves the
/// compare stale: an AArch32 `strexd; cmp rS, #0; bne` whose status is the
/// constant success folds the `cmp`'s flags to constants, and the search
/// skips them to the `adds` before the store.
bool condFlagsComeFromCmp(const std::vector<MedOp> &Ops, int ConsumerIdx,
                          CondCode CC, const CmpSource &Cmp,
                          const TargetRegInfo &TRI) {
  if (Cmp.FlagOpIndex < 0)
    return false;
  const va_t CmpAddr = Ops[Cmp.FlagOpIndex].Addr;
  for (uint64_t Off : flagsForCond(CC, TRI)) {
    int J = ConsumerIdx;
    while (J >= 0 &&
           (Ops[J].Output.Kind != MedVar::Flag || Ops[J].Output.RegOff != Off))
      --J;
    if (J < 0 || Ops[J].Addr != CmpAddr)
      return false;
    if (TRI.TheArch == Arch::M68K) {
      // SUBX and NEGX subtract twice at the same instruction address.
      // Their carry and overflow combine both steps, and their zero flag
      // also depends on the preceding word. Only fold direct definitions.
      const auto &Def = Ops[J];
      if (Def.NumInputs != 2)
        return false;
      if (Off == TRI.FlagCF || Off == TRI.FlagVF) {
        const auto Borrow = Off == TRI.FlagCF ? NdOp::INT_LESS : NdOp::INT_SBOR;
        if (!Cmp.FromSub || Def.Opcode != Borrow || Def.Inputs[0] != Cmp.A ||
            Def.Inputs[1] != Cmp.B)
          return false;
      } else if (Def.Opcode !=
                     (Off == TRI.FlagZF ? NdOp::INT_EQUAL : NdOp::INT_SLESS) ||
                 Def.Inputs[0] != Cmp.Result || !Def.Inputs[1].isConst() ||
                 Def.Inputs[1].ConstVal != 0)
        return false;
    }
    // The instruction itself can restore a flag after computing it: a shift
    // by a zero count keeps the old flags, through a SELECT that folds to a
    // COPY when the count is constant.
    if (J > Cmp.FlagOpIndex && Ops[J].Opcode == NdOp::COPY)
      return false;
  }
  return true;
}

using SelectedValueKey = std::tuple<int, int, int>;

SelectedValueKey selectedValueKey(const MedVar &V) {
  return {static_cast<int>(V.Kind), V.Id, V.SSAVer};
}

/// Whether \p Op only computes its output from its inputs and cannot fault,
/// so that its result matters only where an operation reads it.
bool computesValueOnly(const MedOp &Op) {
  if (Op.Dead || !Op.Output.Size ||
      Op.RegistrationRoot != MedOp::RegistrationRootKind::None ||
      Op.SourceCallHint || !Op.IntrinsicOutputs.empty() ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_MULT:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NEG2:
  case NdOp::INT_NOT:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
  case NdOp::POPCOUNT:
  case NdOp::LZCOUNT:
  case NdOp::SELECT:
    return true;
  default:
    return false;
  }
}

/// A selection on a variable condition, by the arm index it reads when the
/// condition holds (1) and when it does not (2).
bool selectsOnVariable(const MedOp &Op) {
  return Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
         !Op.Inputs[0].isConst() && Op.Inputs[0].Size && computesValueOnly(Op);
}

/// Predicated instructions select each of their results on one condition.
/// Where a later one reads the result of an earlier one, what it computes is
/// read only where the condition holds, and there the earlier result is the
/// arm the condition chose: `lsreq r9, r1, r10; tsteq r9, #1` tests the
/// shifted value, whatever r9 held before.  Reading the chosen arm keeps the
/// other one, which may be a value no instruction defined, out of a result
/// that never observed it.
///
/// An arm of SELECT(c, t, f) that is itself a selection on c reads that
/// selection's same arm.  An operand SELECT(c, a, b) of a temporary's
/// defining operation reads `a` when every use of the temporary reaches only
/// taken arms of selections on c, through temporaries of operations that
/// compute a value and cannot fault, and `b` likewise for the other arms.
/// A use by a join or by any other operation observes the value on every
/// path and keeps the selection.  Runs once the selections of a predicated
/// run read one condition (eliminateFlags).
void readSelectedArms(MedFunc &Func) {
  if (Func.SkippedSSA)
    return;
  size_t Work = limits::ir::kMedFlagsSelectedArmWork;
  const auto sameValue = [](const MedVar &A, const MedVar &B) {
    return !A.isConst() && !B.isConst() &&
           selectedValueKey(A) == selectedValueKey(B);
  };
  for (unsigned Round = 0; Round < limits::ir::kMedFlagsSelectedArmRounds;
       ++Round) {
    std::map<SelectedValueKey, const MedOp *> Selections;
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (selectsOnVariable(Op) && Op.Output.Id >= 0)
          Selections.emplace(selectedValueKey(Op.Output), &Op);
    if (Selections.size() < 2)
      return;
    const auto selectionOf = [&](const MedVar &V) -> const MedOp * {
      if (V.isConst() || V.Id < 0)
        return nullptr;
      const auto At = Selections.find(selectedValueKey(V));
      return At == Selections.end() ? nullptr : At->second;
    };
    // The chosen arm takes the operand's place only as the same bytes, and
    // a constant only where an operand may be one.
    const auto replaces = [](const MedOp &Reader, unsigned Index,
                             const MedVar &Arm) {
      return Arm.Size == Reader.Inputs[Index].Size &&
             (!Arm.isConst() ||
              canPropagateConstantToOperand(Reader.Opcode, Index));
    };
    struct Reader {
      MedOp *Op;
      uint8_t Index;
      const MedOp *Selection;
    };
    std::vector<Reader> Readers;
    bool Changed = false;
    for (MedBlock &Block : Func.Blocks)
      for (MedOp &Op : Block.Ops) {
        if (Work < Op.NumInputs + 1u)
          return;
        Work -= Op.NumInputs + 1u;
        if (selectsOnVariable(Op)) {
          for (const unsigned Arm : {1u, 2u})
            if (const MedOp *Inner = selectionOf(Op.Inputs[Arm]);
                Inner && Inner != &Op &&
                sameValue(Inner->Inputs[0], Op.Inputs[0]) &&
                replaces(Op, Arm, Inner->Inputs[Arm])) {
              Op.Inputs[Arm] = Inner->Inputs[Arm];
              Changed = true;
            }
          continue;
        }
        if (!computesValueOnly(Op) || Op.Output.Kind != MedVar::Temp ||
            Op.Output.Id < 0)
          continue;
        for (uint8_t K = 0; K < Op.NumInputs; ++K)
          if (const MedOp *Inner = selectionOf(Op.Inputs[K]))
            Readers.push_back({&Op, K, Inner});
      }
    if (!Readers.empty()) {
      // Every reader of each value: its operations, and whether a join or
      // an operation that is no plain value computation reads it too.
      std::map<SelectedValueKey, std::vector<const MedOp *>> Users;
      std::set<SelectedValueKey> Joined;
      for (const MedBlock &Block : Func.Blocks) {
        if (Work < Block.Phis.size() + Block.Ops.size())
          return;
        Work -= Block.Phis.size() + Block.Ops.size();
        for (const PhiNode &Phi : Block.Phis) {
          for (const auto &[Pred, Incoming] : Phi.Args)
            if (!Incoming.isConst())
              Joined.insert(selectedValueKey(Incoming));
          if (Phi.ExceptionalEntry && !Phi.ExceptionalEntry->isConst())
            Joined.insert(selectedValueKey(*Phi.ExceptionalEntry));
        }
        for (const MedOp &Op : Block.Ops)
          for (uint8_t K = 0; K < Op.NumInputs; ++K)
            if (!Op.Inputs[K].isConst()) {
              auto &Of = Users[selectedValueKey(Op.Inputs[K])];
              if (Of.empty() || Of.back() != &Op)
                Of.push_back(&Op);
            }
      }
      // Whether every use of \p V reaches only arm \p Arm of selections on
      // \p Condition.
      std::function<bool(const MedVar &, const MedVar &, unsigned, unsigned)>
          ReadOnlyUnder = [&](const MedVar &V, const MedVar &Condition,
                              unsigned Arm, unsigned Depth) {
            if (Depth > limits::ir::kMedFlagsSelectedArmUseDepth ||
                Joined.count(selectedValueKey(V)))
              return false;
            // A value nothing reads is observed nowhere; the reader itself
            // needs a use for the rewrite to matter.
            const auto Of = Users.find(selectedValueKey(V));
            if (Of == Users.end() || Of->second.empty())
              return Depth != 0;
            for (const MedOp *User : Of->second) {
              if (!Work)
                return false;
              --Work;
              if (selectsOnVariable(*User) &&
                  sameValue(User->Inputs[0], Condition)) {
                if (!sameValue(User->Inputs[Arm], V) ||
                    sameValue(User->Inputs[3 - Arm], V))
                  return false;
                continue;
              }
              if (!computesValueOnly(*User) ||
                  User->Output.Kind != MedVar::Temp || User->Output.Id < 0 ||
                  !ReadOnlyUnder(User->Output, Condition, Arm, Depth + 1))
                return false;
            }
            return true;
          };
      for (const Reader &R : Readers) {
        const MedOp &Inner = *R.Selection;
        // An earlier rewrite of this round may have replaced the operand.
        if (selectionOf(R.Op->Inputs[R.Index]) != &Inner)
          continue;
        for (const unsigned Arm : {1u, 2u})
          if (replaces(*R.Op, R.Index, Inner.Inputs[Arm]) &&
              ReadOnlyUnder(R.Op->Output, Inner.Inputs[0], Arm, 0)) {
            R.Op->Inputs[R.Index] = Inner.Inputs[Arm];
            if (!Inner.Inputs[Arm].isConst())
              Users[selectedValueKey(Inner.Inputs[Arm])].push_back(R.Op);
            Changed = true;
            break;
          }
      }
    }
    if (!Changed)
      return;
  }
}

} // anonymous namespace

//===----------------------------------------------------------------------===//
// eliminateFlags -- main entry point
//===----------------------------------------------------------------------===//

void LowToMedConverter::eliminateFlags(MedFunc &Func) {
  const auto &TRI = getTargetRegInfo(TargetArch);

  // Snapshot the original readers before the first rewrite. A successor's
  // operation or PHI can still need a flag folded in its predecessor.
  std::optional<UseBlockMap> UseBlocks;
  auto originalUses = [&]() -> const UseBlockMap & {
    if (UseBlocks)
      return *UseBlocks;
    auto &Uses = UseBlocks.emplace();
    if (Func.Blocks.size() > 1) {
      for (int B = 0; B < static_cast<int>(Func.Blocks.size()); ++B) {
        for (const auto &Op : Func.Blocks[B].Ops)
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            Uses[Op.Inputs[I].display()].insert(B);
        // A PHI consumes its argument on the edge into the owning block.
        for (const auto &Phi : Func.Blocks[B].Phis)
          for (const auto &Argument : Phi.Args)
            Uses[Argument.second.display()].insert(B);
      }
    }
    return Uses;
  };

  for (int BlkIdx = 0; BlkIdx < static_cast<int>(Func.Blocks.size());
       ++BlkIdx) {
    auto &Blk = Func.Blocks[BlkIdx];
    // All three folds need a local flag definition for their comparison.
    if (std::none_of(Blk.Ops.begin(), Blk.Ops.end(), [](const MedOp &Op) {
          return Op.Output.Kind == MedVar::Flag;
        }))
      continue;
    // --- Pass 1: COND_BR condition simplification ---
    int CbranchIdx = -1;
    for (int I = static_cast<int>(Blk.Ops.size()) - 1; I >= 0; --I) {
      if (Blk.Ops[I].Opcode == NdOp::COND_BR) {
        CbranchIdx = I;
        break;
      }
    }

    CmpSource Cmp;
    if (CbranchIdx >= 0)
      Cmp = findCmpSource(Blk.Ops, CbranchIdx - 1, TRI);

    if (Cmp.Valid) {
      for (size_t I = 0; I < Blk.Ops.size(); ++I) {
        auto &Op = Blk.Ops[I];
        if (Op.Opcode != NdOp::COND_BR || Op.NumInputs < 2)
          continue;

        auto &CondVar = Op.Inputs[1];
        if (CondVar.isConst())
          continue;

        CondCode CC = resolveCondFromChain(Blk.Ops, CondVar,
                                           static_cast<int>(I) - 1, TRI);
        if (CC == CondCode::Invalid || Cmp.A.isConst())
          continue;
        if (condToOpcode(CC) == NdOp::NOP)
          continue;
        // An FP compare between this COND_BR and the integer CMP means the
        // branch reads FP flags (FUCOMI/UCOMISD set them via BOOL_OR over
        // FLOAT_EQUAL/FLOAT_LESS temps), which findCmpSource cannot represent;
        // folding to the earlier integer CMP would use the wrong operands.
        bool CbHasFP = false;
        for (int J = static_cast<int>(I) - 1; J >= 0 && !CbHasFP; --J) {
          auto &P = Blk.Ops[J];
          if (isFloatCompareOpcode(P.Opcode))
            CbHasFP = true;
          if (P.Opcode == NdOp::INT_SUB || P.Opcode == NdOp::INT_AND ||
              P.Opcode == NdOp::INT_ADD)
            break;
        }
        if (CbHasFP)
          continue;
        // Carry/overflow and signed-overflow conditions are only valid from a
        // real CMP (INT_SUB); an ADD's carry/overflow can't be reconstructed as
        // a comparison (the bogus `0<=result` collapse broke `addw;jae`
        // unsigned-saturation idioms, and dropped OF on `add;jl`/`cmn;blt`).
        if (condNeedsGenuineSub(CC) && !Cmp.FromSub)
          continue;
        if (condIsLoneSignFlag(Blk.Ops, CondVar, static_cast<int>(I) - 1, TRI))
          continue;
        if (!carryFlagMatchesCmp(Blk.Ops, static_cast<int>(I) - 1, CC, Cmp,
                                 TRI))
          continue;
        if (condReadsConditionalFlag(Blk.Ops, static_cast<int>(I) - 1, CC, TRI))
          continue;
        if (!condFlagsComeFromCmp(Blk.Ops, static_cast<int>(I) - 1, CC, Cmp,
                                  TRI))
          continue;
        // Flag-definition walk (robust against a partial-register-merge INT_AND
        // hiding an FP compare from the positional CbHasFP scan above).
        if (condReadsFPFlag(Blk.Ops, static_cast<int>(I) - 1, CC, TRI))
          continue;

        auto CmpOp = buildCmpOp(CC, Cmp.A, Cmp.B, CondVar, Op.Addr);
        markFlagChainDead(Blk.Ops, static_cast<int>(I) - 1, CondVar, BlkIdx,
                          originalUses());

        Blk.Ops.insert(Blk.Ops.begin() + static_cast<long>(I), CmpOp);
        Blk.Ops[I + 1].Inputs[1] = CmpOp.Output;
        ++I;
      }
    }

    // --- Pass 2: SETCC (INT_ZEXT from flag expressions) ---
    // Each INT_ZEXT finds its own nearest CMP source by searching backward
    // from its position.  A single global CMP is wrong when multiple
    // CMP+CMOV pairs exist in the same basic block.
    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      auto &Op = Blk.Ops[I];
      if (Op.Opcode != NdOp::INT_ZEXT || Op.NumInputs < 1)
        continue;
      auto &SrcVar = Op.Inputs[0];
      if (SrcVar.Kind != MedVar::Temp || SrcVar.isConst())
        continue;

      // Skip if an FP compare sits between this SETcc and the nearest integer
      // CMP: findCmpSource only matches integer patterns, and an FP compare
      // (FUCOMI/UCOMISD) writes its flags through BOOL_OR over FLOAT_EQUAL/
      // FLOAT_LESS *temporaries*, so match the FP-compare opcode regardless of
      // whether its output is the flag or a temp (the flag is the BOOL_OR).
      bool HasFPFlag = false;
      for (int J = static_cast<int>(I) - 1; J >= 0 && !HasFPFlag; --J) {
        auto &P = Blk.Ops[J];
        if (isFloatCompareOpcode(P.Opcode))
          HasFPFlag = true;
        if (P.Opcode == NdOp::INT_SUB || P.Opcode == NdOp::INT_AND ||
            P.Opcode == NdOp::INT_ADD)
          break;
      }
      if (HasFPFlag)
        continue;

      CondCode CC =
          resolveCondFromChain(Blk.Ops, SrcVar, static_cast<int>(I) - 1, TRI);
      if (CC == CondCode::Invalid)
        continue;
      if (condToOpcode(CC) == NdOp::NOP)
        continue;

      CmpSource LocalCmp = findCmpSource(Blk.Ops, static_cast<int>(I) - 1, TRI);
      if (!LocalCmp.Valid)
        continue;
      // Carry/overflow and signed-overflow conditions need a genuine
      // subtraction; leaving the flag unfolded lets the emitter lower
      // INT_CARRY/INT_SOVF/INT_SBOR faithfully (fixes the
      // `addw;cmovae`/`setae` unsigned-saturation idiom — paddusw etc. — and
      // `add;setl`/`cmn;cset lt` signed-overflow folds that dropped OF).
      if (condNeedsGenuineSub(CC) && !LocalCmp.FromSub)
        continue;
      if (condIsLoneSignFlag(Blk.Ops, SrcVar, static_cast<int>(I) - 1, TRI))
        continue;
      if (!carryFlagMatchesCmp(Blk.Ops, static_cast<int>(I) - 1, CC, LocalCmp,
                               TRI))
        continue;
      if (condReadsConditionalFlag(Blk.Ops, static_cast<int>(I) - 1, CC, TRI))
        continue;
      if (!condFlagsComeFromCmp(Blk.Ops, static_cast<int>(I) - 1, CC, LocalCmp,
                                TRI))
        continue;
      // The positional HasFPFlag scan above stops at the first integer
      // SUB/AND/ADD, which a preceding SETcc's partial-register merge
      // (`reg & 0xFF..00`) supplies — masking an UCOMISS that set the real
      // flag. Re-check by walking to the actual flag definition so EQ/NE never
      // folds an FP-derived ZF to a stale integer compare (x86 `ucomiss; setae;
      // setne`).
      if (condReadsFPFlag(Blk.Ops, static_cast<int>(I) - 1, CC, TRI))
        continue;

      if (Op.Output.Size <= 1) {
        // SETCC byte result: the comparison directly produces the size-1
        // output, replacing the INT_ZEXT entirely.
        auto CmpOp = buildCmpOp(CC, LocalCmp.A, LocalCmp.B, Op.Output, Op.Addr);
        markFlagChainDead(Blk.Ops, static_cast<int>(I) - 1, SrcVar, BlkIdx,
                          originalUses());
        Op.Dead = true;
        Blk.Ops.insert(Blk.Ops.begin() + static_cast<long>(I) + 1, CmpOp);
        ++I;
      } else {
        // Wide INT_ZEXT (e.g. a CMOV mask base `CondExt = zext(cond)` that is
        // later read at the full width by INT_NEG2).  buildCmpOp forces its
        // output size to 1, so if we redefined this wide output directly it
        // would be written 1 byte but read N bytes downstream — a
        // store-i8/load-iN mismatch yielding undef upper bytes that the
        // optimizer exploits (it silently dropped a CRC iteration in the
        // crc8 -O2 roundtrip).  Instead, keep the INT_ZEXT and feed it the
        // comparison result (size 1), preserving the wide output's size.
        MedVar BoolOut = SrcVar; // size-1 boolean (the INT_ZEXT input)
        auto CmpOp = buildCmpOp(CC, LocalCmp.A, LocalCmp.B, BoolOut, Op.Addr);
        markFlagChainDead(Blk.Ops, static_cast<int>(I) - 1, BoolOut, BlkIdx,
                          originalUses());
        Blk.Ops.insert(Blk.Ops.begin() + static_cast<long>(I), CmpOp);
        ++I; // points at the (kept) INT_ZEXT; loop's ++I skips past it
      }
    }

    // --- Pass 3: SELECT condition simplification ---
    std::map<std::string, MedVar> ResolvedFlags;

    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      auto &Op = Blk.Ops[I];
      if (Op.Opcode != NdOp::SELECT || Op.NumInputs < 3)
        continue;

      auto &CondVar = Op.Inputs[0];
      if (CondVar.isConst())
        continue;

      if (CondVar.Kind == MedVar::Flag) {
        std::string Key = CondVar.display();
        auto Rit = ResolvedFlags.find(Key);
        if (Rit != ResolvedFlags.end()) {
          Op.Inputs[0] = Rit->second;
          continue;
        }
      }

      CondCode CC = CondCode::Invalid;
      if (CondVar.Kind == MedVar::Flag && CondVar.RegOff == TRI.FlagZF)
        CC = CondCode::EQ;

      if (CC == CondCode::Invalid)
        CC = resolveCondFromChain(Blk.Ops, CondVar, static_cast<int>(I) - 1,
                                  TRI);
      if (CC == CondCode::Invalid)
        continue;
      if (condToOpcode(CC) == NdOp::NOP)
        continue;

      // For an equality SELECT (e.g. FCMOVE/CMOVE reading ZF) the fold below
      // walks back to an INT_SUB/INT_AND, skipping over any non-comparison ZF
      // writer in between.  Require the *nearest* ZF definition to be the
      // integer compare (INT_EQUAL); otherwise the flag was set by something
      // else later (FUCOMI/FCOM write ZF via BOOL_OR over a FLOAT_EQUAL; SAHF
      // via INT_NOTEQUAL) and folding to an earlier compare uses wrong
      // operands.
      if (CC == CondCode::EQ || CC == CondCode::NE) {
        bool NearestIsIntCmp = false;
        for (int J = static_cast<int>(I) - 1; J >= 0; --J) {
          auto &P = Blk.Ops[J];
          if (P.Output.Kind == MedVar::Flag && P.Output.RegOff == TRI.FlagZF) {
            NearestIsIntCmp = (P.Opcode == NdOp::INT_EQUAL);
            break;
          }
          if (P.Opcode == NdOp::COND_BR)
            break;
        }
        if (!NearestIsIntCmp)
          continue;
      }

      // Only the zero and sign flags compare the ALU result with zero.  x86
      // also writes PF as INT_EQUAL(popcount(low byte) & 1, 0) after them, and
      // taking that nearer INT_AND for a TEST would fold the select onto the
      // parity of the result.
      CmpSource SelCmp;
      bool SelIsTst = false;
      MedVar SelAndResult;
      for (int J = static_cast<int>(I) - 1; J >= 0; --J) {
        auto &Prev = Blk.Ops[J];
        if (Prev.Output.Kind == MedVar::Flag &&
            (Prev.Output.RegOff == TRI.FlagZF ||
             Prev.Output.RegOff == TRI.FlagNF) &&
            (Prev.Opcode == NdOp::INT_EQUAL ||
             Prev.Opcode == NdOp::INT_SLESS) &&
            Prev.NumInputs >= 2) {
          const auto &ResVar = Prev.Inputs[0];
          for (int K = J - 1; K >= 0; --K) {
            auto &PP = Blk.Ops[K];
            if ((PP.Opcode == NdOp::INT_SUB || PP.Opcode == NdOp::INT_AND) &&
                PP.Output.Id == ResVar.Id &&
                PP.Output.SSAVer == ResVar.SSAVer && PP.NumInputs >= 2) {
              SelCmp.A = PP.Inputs[0];
              SelCmp.B = PP.Inputs[1];
              SelCmp.FlagOpIndex = J;
              SelCmp.SourceOpIndex = K;
              SelCmp.Result = PP.Output;
              SelAndResult = PP.Output;
              SelIsTst = (PP.Opcode == NdOp::INT_AND);
              SelCmp.Valid = true;
              SelCmp.FromSub = (PP.Opcode == NdOp::INT_SUB);
              break;
            }
          }
          break;
        }
        if (Prev.Opcode == NdOp::COND_BR)
          break;
      }
      if (!SelCmp.Valid)
        continue;
      // Carry/overflow and signed-overflow conditions are only sound from a
      // real subtraction (CMOVcc/predicated selects after add/cmn lose OF).
      if (condNeedsGenuineSub(CC) && !SelCmp.FromSub)
        continue;
      if (condIsLoneSignFlag(Blk.Ops, CondVar, static_cast<int>(I) - 1, TRI))
        continue;
      if (!carryFlagMatchesCmp(Blk.Ops, static_cast<int>(I) - 1, CC, SelCmp,
                               TRI))
        continue;
      if (condReadsConditionalFlag(Blk.Ops, static_cast<int>(I) - 1, CC, TRI))
        continue;

      // A later instruction may update just the flag used by this
      // selection. Dead zero and sign results can leave an older
      // comparison as the last visible subtraction.
      if (!condFlagsComeFromCmp(Blk.Ops, static_cast<int>(I) - 1, CC, SelCmp,
                                TRI))
        continue;

      MedVar CmpA, CmpB;
      if (SelIsTst) {
        CmpA = SelAndResult;
        CmpB = MedVar::makeConst(0, SelAndResult.Size,
                                 ConstantAddressProvenance::Scalar);
      } else {
        CmpA = SelCmp.A;
        CmpB = SelCmp.B;
      }

      auto CmpOp = buildCmpOp(CC, CmpA, CmpB, CondVar, Op.Addr);
      markFlagChainDead(Blk.Ops, static_cast<int>(I) - 1, CondVar, BlkIdx,
                        originalUses());

      if (CondVar.Kind == MedVar::Flag)
        ResolvedFlags[CondVar.display()] = CmpOp.Output;

      Blk.Ops.insert(Blk.Ops.begin() + static_cast<long>(I), CmpOp);
      ++I;

      auto &SelOp = Blk.Ops[I];
      if (SelOp.Inputs[0].Kind == MedVar::Flag)
        SelOp.Inputs[0] = CmpOp.Output;
    }
  }
  // Earlier blocks must still expose their original reads to the first fold.
  for (auto &Blk : Func.Blocks)
    std::erase_if(Blk.Ops, [](const MedOp &Op) { return Op.Dead; });
  foldFlagConditions(Func);
  readSelectedArms(Func);
}

} // namespace neverd
