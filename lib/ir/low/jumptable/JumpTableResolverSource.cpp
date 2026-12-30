//===- JumpTableResolverSource.cpp - Table base-address detection ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Table base-address ("source") detection strategies for jump-table
/// resolution: recover where a table's entries live in memory when the base is
/// materialized across instructions, including PIC/relative bases set in a
/// prior instruction and pre-scaled computed-goto loads.  Stack materialization
/// lives in JumpTableResolverStack.cpp; composite table layouts live in
/// JumpTableResolverShapes.cpp.
///
/// Part of the CFGBuilder jump-table resolver; see JumpTableResolver.cpp for
/// the top-level dispatch and JumpTableResolverDetail.h for the shared
/// backward-slicing helpers.
///
//===----------------------------------------------------------------------===//

#include "JumpTableResolverDetail.h"
#include "ResolverExactDefinitions.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/MIPS/MIPSControlTarget.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

//===----------------------------------------------------------------------===//
// detectUnscaledRelocTableLoad — pre-scaled computed-goto source
//===----------------------------------------------------------------------===//

// A pre-scaled computed-goto index is `(value >> s) & M`, where the mask M is a
// contiguous bit run shifted left by k (`(2^m - 1) << k`) and 2^k equals the
// pointer-width entry size: the `& M` confines the result to the byte offsets
// {0, size, 2*size, ...} of an `size`-byte entry table.  Returns true when
// `V` (traced through COPY) is defined by exactly that mask op.
static bool isPreScaledIndex(const std::vector<LowOp> &Ops, int FromIdx,
                             NdVar V, uint16_t EntrySize) {
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (!V.isReg() && !V.isTemp())
      return false;
    int D = reachingDefIdx(Ops, FromIdx, V);
    if (D < 0)
      return false;
    const LowOp &Op = Ops[D];
    // The masked index is routinely zero-extended to pointer width for the load
    // address (x86-64 `and esi,0x38; <zext esi>`), so follow value-preserving
    // width changes as well as plain copies.
    if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
         Op.Opcode == NdOp::INT_SEXT) &&
        Op.NumInputs >= 1) {
      V = Op.Inputs[0];
      FromIdx = D - 1;
      continue;
    }
    if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs >= 2 &&
        Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 0) {
      V = Op.Inputs[0];
      FromIdx = D - 1;
      continue;
    }
    if (Op.Opcode == NdOp::INT_AND && Op.NumInputs >= 2) {
      // The mask may be either operand (AND is commutative) and may be
      // materialised in a register — ARM `and rd, rMask, rVal,lsl#s` cannot
      // encode an immediate alongside the shifted value — so resolve each
      // operand to a constant directly or through a COPY chain.
      auto constOf = [&](NdVar X) -> std::optional<uint64_t> {
        for (int G = 0, F = D - 1; G < limits::kMaxQuasiCopyDepth; ++G) {
          if (X.isConst())
            return X.Offset;
          if (!X.isReg() && !X.isTemp())
            return std::nullopt;
          int DD = reachingDefIdx(Ops, F, X);
          if (DD < 0 || Ops[DD].Opcode != NdOp::COPY || Ops[DD].NumInputs < 1)
            return std::nullopt;
          X = Ops[DD].Inputs[0];
          F = DD - 1;
        }
        return std::nullopt;
      };
      for (int W = 0; W < 2; ++W) {
        auto MOpt = constOf(Op.Inputs[W]);
        if (!MOpt || *MOpt == 0)
          continue;
        uint64_t M = *MOpt;
        uint32_t K = 0;
        for (uint64_t T = M; (T & 1) == 0; T >>= 1)
          ++K;
        uint64_t Low = M >> K; // contiguous bit run if (Low & (Low+1)) == 0
        if ((Low & (Low + 1)) == 0 && (1ull << K) == EntrySize)
          return true;
      }
      return false;
    }
    return false;
  }
  return false;
}

bool CFGBuilder::detectUnscaledRelocTableLoad(
    const BinaryImage &Img, const InsnRecord &Rec, uint64_t &BaseReg,
    uint64_t &IndexReg, uint16_t &LoadWidth, uint64_t &Disp, va_t &TableAddr,
    NdVar *LoadOutput, va_t *LoadAddr, int *LoadSeq, NdVar *IndexValue,
    va_t *IndexUseAddr, int *IndexUseSeq, size_t *CandidateEvidenceBudget,
    bool *AnalysisComplete, ResolverQueryScope *ReadOnlyScope) const {
  if (AnalysisComplete)
    *AnalysisComplete = true;
  // Flatten the whole function prefix up to the dispatch so the pre-scaling
  // mask (often hoisted into a register in the loop preheader) is in scope.
  std::vector<LowOp> Ops;
  for (auto It = Insns.lower_bound(CurrentFuncEntry);
       It != Insns.end() && It->first <= Rec.Addr; ++It)
    for (auto &Op : It->second.Ops)
      Ops.push_back(Op);
  // Each LOAD below asks for its address definition. An exact index answers
  // as the backward scan would, without rescanning a large prefix per LOAD.
  detail::ResolverExactDefinitions Definitions;

  for (int I = static_cast<int>(Ops.size()) - 1; I >= 0; --I) {
    const LowOp &L = Ops[I];
    if (L.Opcode != NdOp::LOAD || L.NumInputs < 1)
      continue;
    // A computed-goto label table holds pointer-width absolute targets.
    uint16_t W = L.Output.Size;
    if (W != 4 && W != 8)
      continue;
    const NdVar &AddrV = (L.NumInputs >= 2) ? L.Inputs[1] : L.Inputs[0];
    if (!AddrV.isReg() && !AddrV.isTemp())
      continue;
    // Resolve the load address through value-preserving transports to its
    // defining INT_ADD.  The i386 lifter zero-extends a complete 32-bit guest
    // address to the host address width immediately before LOAD; that is an
    // address-container conversion, not a different provenance root.
    const int AddIdx = jumpTableAddressDef(Ops, I - 1, AddrV,
                                           Img.getPointerSize(), Definitions);
    if (AddIdx < 0 || Ops[AddIdx].Opcode != NdOp::INT_ADD ||
        Ops[AddIdx].NumInputs < 2)
      continue;

    // Two address shapes carry a pre-scaled index:
    //   * plain (x86-64): INT_ADD(table_base_reg, index)
    //   * GOTOFF (i386):  INT_ADD(INT_ADD(got_base_reg, index), disp); the
    //     loader baked the table VA into `disp`, so the table sits there.
    int InnerIdx = AddIdx;
    int DispSide = -1;
    uint64_t LocalDisp = 0;
    for (int Which = 0; Which < 2; ++Which) {
      if (!Ops[AddIdx].Inputs[Which].isConst())
        continue;
      DispSide = Which;
      LocalDisp = Ops[AddIdx].Inputs[Which].Offset;
      InnerIdx =
          jumpTableAddressDef(Ops, AddIdx - 1, Ops[AddIdx].Inputs[1 - Which],
                              Img.getPointerSize(), Definitions);
      break;
    }
    if (InnerIdx < 0 || Ops[InnerIdx].Opcode != NdOp::INT_ADD ||
        Ops[InnerIdx].NumInputs < 2 || Ops[InnerIdx].Inputs[0].isConst() ||
        Ops[InnerIdx].Inputs[1].isConst())
      continue;

    va_t LoadInsnAddr = L.Addr;
    const LowOp &Sum = Ops[InnerIdx];
    for (int Side = 0; Side < 2; ++Side) {
      // The pre-scaling mask, whose stride equals the entry size, identifies
      // the index unambiguously; the other operand is the table / GOT base.
      if (!isPreScaledIndex(Ops, InnerIdx - 1, Sum.Inputs[Side], W))
        continue;
      uint64_t Idx = traceToRegister(Ops, InnerIdx - 1, Sum.Inputs[Side]);
      uint64_t Base = traceToRegister(Ops, InnerIdx - 1, Sum.Inputs[1 - Side]);
      if (Idx == InvalidVA || Base == InvalidVA)
        continue;
      // On i386 ELF an outer displacement is not an address by numeric value.
      // Require both halves of the relocation contract used by the ordinary
      // scaled path: this exact LowIR input must name the instruction's unique
      // R_386_GOTOFF field, and this exact base input must reach the
      // lifter-authenticated GOT-base-zero model on every path.  A generic
      // R_386_32 field, raw scalar collision, or unrelated literal zero may
      // still point at a relocation run but cannot authorize GOTOFF arithmetic.
      const bool IsI386ELFDisplacement = DispSide >= 0 &&
                                         Img.Arch == Arch::X86 && Img.isELF() &&
                                         Img.getPointerSize() == 4;
      if (IsI386ELFDisplacement &&
          (!isExactI386GOTOFFInput(Ops[AddIdx], DispSide) ||
           !exactI386ModelZeroReaches(Sum, 1 - Side, LocalDisp)))
        continue;
      // Confirm a code-pointer relocation run at the table VA: GOTOFF tables
      // sit at `disp`; plain tables at the folded base register.  This is the
      // verifiable label-table signature no ordinary load shares.
      va_t Table = LocalDisp;
      if (LocalDisp == 0) {
        bool Complete = false;
        auto BaseAddrOpt = foldTableAddressAtUse(
            Img, Rec, {Sum.Inputs[1 - Side], Sum.Addr, Sum.Seq, false}, Base,
            LoadInsnAddr, CandidateEvidenceBudget, Complete,
            /*AllowUnmappedCOFFImageBase=*/false, ReadOnlyScope);
        if (!Complete) {
          if (AnalysisComplete)
            *AnalysisComplete = false;
          return false;
        }
        if (!BaseAddrOpt)
          continue;
        Table = *BaseAddrOpt;
      }
      if (countCodePtrRelocRun(Img, Table, W) < limits::kMinJumpTableEntries)
        continue;
      BaseReg = Base;
      IndexReg = Idx;
      LoadWidth = W;
      Disp = LocalDisp;
      TableAddr = Table;
      if (LoadOutput)
        *LoadOutput = L.Output;
      if (LoadAddr)
        *LoadAddr = L.Addr;
      if (LoadSeq)
        *LoadSeq = L.Seq;
      if (IndexValue)
        *IndexValue = Sum.Inputs[Side];
      if (IndexUseAddr)
        *IndexUseAddr = Sum.Addr;
      if (IndexUseSeq)
        *IndexUseSeq = Sum.Seq;
      return true;
    }
  }
  return false;
}

//===----------------------------------------------------------------------===//
// tryCrossInstrRelativeTable — table base materialized in a prior instruction
//===----------------------------------------------------------------------===//

// Whether Ops[Def] computes a constant: it copies, zero-extends, adds or
// subtracts values that are constants or are computed that way earlier in
// Ops. Only temporaries and Reg's own lanes are followed (`mov $imm,%ebp`
// writes RBP's low lane before widening it).
static bool computesConstant(const std::vector<LowOp> &Ops, int Def,
                             uint64_t Reg, int Depth) {
  const LowOp &Op = Ops[Def];
  auto isConstant = [&](const NdVar &Input) {
    if (Input.isConst())
      return true;
    if (Depth + 1 >= limits::kMaxQuasiCopyDepth ||
        !(Input.isTemp() || (Input.isReg() && Input.Offset == Reg)))
      return false;
    const int InputDef = reachingDefIdx(Ops, Def - 1, Input);
    return InputDef >= 0 && computesConstant(Ops, InputDef, Reg, Depth + 1);
  };
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
    return Op.NumInputs >= 1 && isConstant(Op.Inputs[0]);
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
    return Op.NumInputs >= 2 && isConstant(Op.Inputs[0]) &&
           isConstant(Op.Inputs[1]);
  default:
    return false;
  }
}

// Whether the last write to register Reg before Ops[Before] sets the whole
// register to a constant (`lea table(%rip),%rbp`).
static bool lastWriteMakesConstant(const std::vector<LowOp> &Ops, int Before,
                                   uint64_t Reg, uint16_t RegSize) {
  const int Def = reachingDefIdx(Ops, Before - 1, NdVar::reg(Reg, RegSize));
  return Def >= 0 && Ops[Def].Output.Size == RegSize &&
         computesConstant(Ops, Def, Reg, 0);
}

// Whether the last write to register Reg before Ops[Before] reloads the whole
// register from a frame cell (`mov 0x54(%esp),%eax`, a spill read back).
static bool lastWriteReloadsFrameCell(const std::vector<LowOp> &Ops, int Before,
                                      uint64_t Reg, uint16_t RegSize,
                                      const TargetRegInfo &TRI) {
  int Def = reachingDefIdx(Ops, Before - 1, NdVar::reg(Reg, RegSize));
  for (int Depth = 0; Def >= 0 && Ops[Def].Opcode == NdOp::COPY &&
                      Ops[Def].NumInputs >= 1 && Ops[Def].Inputs[0].isTemp();
       ++Depth) {
    if (Depth >= limits::kMaxQuasiCopyDepth)
      return false;
    Def = reachingDefIdx(Ops, Def - 1, Ops[Def].Inputs[0]);
  }
  if (Def < 0 || Ops[Def].Opcode != NdOp::LOAD || Ops[Def].NumInputs < 1 ||
      Ops[Def].Output.Size != RegSize)
    return false;
  NdVar Address =
      Ops[Def].NumInputs >= 2 ? Ops[Def].Inputs[1] : Ops[Def].Inputs[0];
  int From = Def - 1;
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (Address.isReg())
      return TRI.isFrameReg(Address.Offset);
    if (!Address.isTemp())
      return false;
    const int AddressDef = reachingDefIdx(Ops, From, Address);
    if (AddressDef < 0)
      return false;
    const LowOp &Op = Ops[AddressDef];
    // The x86 lifter widens a 32-bit address before the access.
    const bool Copy =
        (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) &&
        Op.NumInputs >= 1;
    const bool Offset =
        (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
        Op.NumInputs >= 2 && Op.Inputs[1].isConst();
    if (!Copy && !Offset)
      return false;
    Address = Op.Inputs[0];
    From = AddressDef - 1;
  }
  return false;
}

/// How an entry becomes the address its jump goes to.
enum class EntryUse { Other, Whole, SignExtended, ZeroExtended };

/// Find the exact load reaching this use through copies and at most one
/// extension.
static std::pair<int, EntryUse>
loadedEntry(const std::vector<LowOp> &Ops,
            const std::optional<ValueUse> &Jump) {
  if (!Jump)
    return {-1, EntryUse::Other};
  EntryUse Use = EntryUse::Whole;
  int At = static_cast<int>(Ops.size()) - 1;
  while (At >= 0 && (Ops[At].Addr != Jump->Addr || Ops[At].Seq != Jump->Seq))
    --At;
  NdVar Value = Jump->Value;
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    if (!Value.isReg() && !Value.isTemp())
      break;
    At = reachingDefIdx(Ops, At - 1, Value);
    if (At < 0)
      break;
    if (Ops[At].Opcode == NdOp::LOAD && Ops[At].Output == Value)
      return {At, Use};
    const LowOp &Def = Ops[At];
    if (Def.NumInputs < 1 || Def.Output != Value)
      break;
    if (Def.Opcode == NdOp::INT_SEXT || Def.Opcode == NdOp::INT_ZEXT) {
      if (Use != EntryUse::Whole)
        break;
      Use = Def.Opcode == NdOp::INT_SEXT ? EntryUse::SignExtended
                                         : EntryUse::ZeroExtended;
    } else if (Def.Opcode != NdOp::COPY || Def.Inputs[0].Size != Value.Size) {
      break;
    }
    Value = Def.Inputs[0];
  }
  return {-1, EntryUse::Other};
}

static EntryUse entryUse(const std::vector<LowOp> &Ops, int Load,
                         const std::optional<ValueUse> &Jump) {
  const auto [At, Use] = loadedEntry(Ops, Jump);
  return At == Load ? Use : EntryUse::Other;
}

// Identify the load that directly contributes an offset to the jump.
// JR samples the register before its slot. A compiler may build GP in
// a scratch register. Offer that shape only for a table candidate whose
// address and target base still have to be proved on all paths.
static int mipsRelativeLoad(const std::vector<LowOp> &Ops, Arch Target,
                            unsigned PointerSize, unsigned Alignment,
                            bool RequireGP) {
  const auto Jump = jumpAddressUse(Ops, PointerSize, Alignment);
  if (!Jump)
    return -1;
  int At = static_cast<int>(Ops.size()) - 1;
  while (At >= 0 && (Ops[At].Addr != Jump->Addr || Ops[At].Seq != Jump->Seq))
    --At;
  const bool Word = hasMIPS32BitAddressIn64BitGPR(Target);
  NdVar Value = Jump->Value;
  bool Widened = false;
  for (int Depth = 0; At > 0 && Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    At = reachingDefIdx(Ops, At - 1, Value);
    if (At < 0)
      break;
    const auto &Def = Ops[At];
    if (Def.Output != Value)
      break;
    if (Def.Opcode == NdOp::COPY && Def.NumInputs == 1 &&
        Def.Inputs[0].Size == Value.Size) {
      Value = Def.Inputs[0];
      continue;
    }
    if (Word && !Widened && Def.Opcode == NdOp::INT_SEXT &&
        Def.NumInputs == 1 && Value.Size == sizeof(uint64_t) &&
        Def.Inputs[0].Size == PointerSize) {
      Widened = true;
      Value = Def.Inputs[0];
      continue;
    }
    if (Def.Opcode != NdOp::INT_ADD || Def.NumInputs != 2 ||
        Value.Size != PointerSize || Word != Widened)
      break;
    for (unsigned I : {0u, 1u}) {
      int Base = At, Entry = At;
      if (Word) {
        Base = mipsWordSource(Ops, At, Def.Inputs[I]);
        Entry = mipsWordSource(Ops, At, Def.Inputs[1 - I]);
        if (Base < 0 || Entry < 0)
          continue;
      }
      const auto &GP = Ops[Base].Inputs[Word ? 0 : I];
      if (RequireGP &&
          GP != NdVar::reg(mipsreg::GP, Word ? sizeof(uint64_t) : PointerSize))
        continue;
      const auto &Operand = Ops[Entry];
      const auto [Load, Use] =
          loadedEntry(Ops, ValueUse{Operand.Inputs[Word ? 0 : 1 - I],
                                    Operand.Addr, Operand.Seq});
      if (Load >= 0 && Ops[Load].Output.Size == PointerSize &&
          Use == (Word ? EntryUse::SignExtended : EntryUse::Whole))
        return Load;
    }
    break;
  }
  return -1;
}

int mipsGPRelativeLoad(const std::vector<LowOp> &Ops, Arch Target,
                       unsigned PointerSize, unsigned Alignment) {
  return mipsRelativeLoad(Ops, Target, PointerSize, Alignment, true);
}

/// The table a load at \p Address reads when its base is a number inside the
/// address itself (`mov table(,%rax,8), %rax`), with the scaled index.
struct FixedBaseLoad {
  va_t Table = InvalidVA;
  uint64_t IndexReg = InvalidVA;
  ValueUse Index;
  int Add = -1;
};
static std::optional<FixedBaseLoad> fixedBaseLoad(const std::vector<LowOp> &Ops,
                                                  int Load,
                                                  const NdVar &Address,
                                                  uint16_t PointerSize) {
  const int Add = jumpTableAddressDef(Ops, Load - 1, Address, PointerSize);
  if (Add < 0 || Ops[Add].Opcode != NdOp::INT_ADD || Ops[Add].NumInputs < 2)
    return std::nullopt;
  for (int Side = 0; Side < 2; ++Side) {
    if (!Ops[Add].Inputs[Side].isConst())
      continue;
    FixedBaseLoad Read;
    Read.IndexReg =
        scaledIndexReg(Ops, Add - 1, Ops[Add].Inputs[1 - Side],
                       &Read.Index.Value, &Read.Index.Addr, &Read.Index.Seq);
    if (Read.IndexReg == InvalidVA)
      continue;
    Read.Table = Ops[Add].Inputs[Side].Offset;
    Read.Add = Add;
    return Read;
  }
  return std::nullopt;
}

bool CFGBuilder::tryCrossInstrRelativeTable(
    const BinaryImage &Img, const InsnRecord &Rec, JumpTableInfo &Info,
    size_t *CandidateEvidenceBudget) const {
  ResolverQueryScope AddressScope(*this);
  // A memory-indirect jump (`jmp *(base,idx,8)`, the computed-goto / threaded
  // dispatch shape) lifts to a LOAD feeding an INDIR_BR whose input is a
  // *temp*; a register-indirect jump (`jmp *rax`) feeds a register.  The table
  // analysis below works off the LOAD either way, so only require that an
  // indirect branch with an input is present.
  bool HasIndBranch = false;
  for (auto &Op : Rec.Ops)
    if (Op.Opcode == NdOp::INDIR_BR && Op.NumInputs >= 1) {
      HasIndBranch = true;
      break;
    }
  if (!HasIndBranch)
    return false;

  // Flatten the INDIR_BR block ops; the table base may be a block live-in.
  va_t BlkStart = CurrentFuncEntry;
  if (!PublishedBlockStarts.empty()) {
    auto BIt = std::upper_bound(PublishedBlockStarts.begin(),
                                PublishedBlockStarts.end(), Rec.Addr);
    if (BIt != PublishedBlockStarts.begin()) {
      --BIt;
      BlkStart = *BIt;
    }
  } else {
    auto BIt = BlockStarts.upper_bound(Rec.Addr);
    if (BIt != BlockStarts.begin()) {
      --BIt;
      BlkStart = *BIt;
    }
  }
  std::vector<LowOp> BlockOps;
  const auto Begin = Insns.lower_bound(BlkStart);
  // A guarded n64 dispatch may extract its low word in the slot and
  // shift it in this block. Propose only an executed extraction here.
  // The address and guard proofs still check every incoming edge.
  if (isMIPSN64(Img.Arch) && Begin != Insns.begin()) {
    const auto &Guard = std::prev(Begin)->second;
    if (Guard.IsCond && !Guard.IsInstructionGuard && Guard.DelaySlot &&
        BlkStart - Guard.Addr == Guard.Size) {
      const auto &Slot = *Guard.DelaySlot;
      if (Slot.FirstOp <= Guard.Ops.size() &&
          Slot.OpCount <= Guard.Ops.size() - Slot.FirstOp &&
          Slot.OpCount >= 2 &&
          extractsLowWord(Guard.Ops[Slot.FirstOp], Guard.Ops[Slot.FirstOp + 1]))
        BlockOps.insert(BlockOps.end(), Guard.Ops.begin() + Slot.FirstOp,
                        Guard.Ops.begin() + Slot.FirstOp + Slot.OpCount);
    }
  }
  for (auto It = Begin; It != Insns.end() && It->first <= Rec.Addr; ++It)
    for (auto &Op : It->second.Ops)
      BlockOps.push_back(Op);

  uint64_t BaseReg = InvalidVA;
  uint64_t IndexReg = InvalidVA;
  NdVar IndexValueAtUse;
  va_t IndexUseAddr = InvalidVA;
  int IndexUseSeq = -1;
  uint16_t LoadWidth = 0;
  bool HasScaledIndex = false;
  bool SawSext = false;
  bool SawZext = false;
  bool Unscaled = false;
  bool CrossBlockReloc = false;
  int LoadIdx = -1;
  uint64_t Disp = 0;
  JumpTableValueOccurrence AddressOccurrence;
  JumpTableFrameAddressUse FrameRuntimeBase;
  auto RecordLoadedEntryExtensions = [&](const std::vector<LowOp> &Ops,
                                         int ExactLoadIdx) {
    auto ReachesExactLoad = [&](NdVar Value, int Before, int &LowWrite) {
      for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
        if (!Value.isReg() && !Value.isTemp())
          return false;
        const int DefIdx = reachingDefIdx(Ops, Before, Value);
        if (DefIdx < ExactLoadIdx)
          return false;
        const LowOp &Def = Ops[DefIdx];
        if (DefIdx == ExactLoadIdx)
          return Def.Opcode == NdOp::LOAD && Def.Output == Value;
        // A narrow register write can also clear the high lane (EAX writes
        // RAX). A later sign extension of that same low register still
        // consumes the loaded word. The clear is not a second interpretation
        // of the entry. Keep the exact reaching write, not just its address.
        if (Depth == 0 && Value.isReg() &&
            Value.Size == Ops[ExactLoadIdx].Output.Size &&
            Def.Opcode == NdOp::INT_ZEXT && Def.NumInputs == 1 &&
            Def.Inputs[0] == Value && Def.Output.Size > Value.Size) {
          LowWrite = DefIdx;
          Before = DefIdx - 1;
          continue;
        }
        if (Def.Opcode == NdOp::COPY && Def.NumInputs >= 1) {
          Value = Def.Inputs[0];
          Before = DefIdx - 1;
          continue;
        }
        if (Def.Opcode == NdOp::SUBBYTES && Def.NumInputs >= 2 &&
            Def.Inputs[1].isConst() && Def.Inputs[1].Offset == 0) {
          Value = Def.Inputs[0];
          Before = DefIdx - 1;
          continue;
        }
        return false;
      }
      return false;
    };
    int Reextended = -1;
    for (int K = static_cast<int>(Ops.size()) - 1; K > ExactLoadIdx; --K) {
      const LowOp &Op = Ops[K];
      int LowWrite = -1;
      if (K == Reextended ||
          (Op.Opcode != NdOp::INT_SEXT && Op.Opcode != NdOp::INT_ZEXT) ||
          Op.NumInputs < 1 || !ReachesExactLoad(Op.Inputs[0], K - 1, LowWrite))
        continue;
      if (LowWrite >= 0 && Op.Opcode == NdOp::INT_SEXT)
        Reextended = LowWrite;
      SawSext |= Op.Opcode == NdOp::INT_SEXT;
      SawZext |= Op.Opcode == NdOp::INT_ZEXT;
    }
  };

  for (int I = static_cast<int>(BlockOps.size()) - 1; I >= 0; --I) {
    auto &L = BlockOps[I];
    if (L.Opcode != NdOp::LOAD || L.NumInputs < 1)
      continue;
    uint16_t W = L.Output.Size;
    if (W != 1 && W != 2 && W != 4 && W != 8)
      continue;
    const NdVar &AddrV = (L.NumInputs >= 2) ? L.Inputs[1] : L.Inputs[0];
    if (!AddrV.isReg() && !AddrV.isTemp())
      continue;
    if (analyzeTableLoadAddr(BlockOps, I - 1, AddrV, BaseReg, IndexReg,
                             HasScaledIndex, Disp, &IndexValueAtUse,
                             &IndexUseAddr, &IndexUseSeq, &AddressOccurrence,
                             &FrameRuntimeBase)) {
      LoadWidth = W;
      LoadIdx = I;
      RecordLoadedEntryExtensions(BlockOps, I);
      break;
    }
  }

  // Unoptimized code for a fixed address reads the table in an instruction of
  // its own, with the table's address as the displacement.
  std::optional<va_t> FixedBase;
  if (BaseReg == InvalidVA && Img.numbersAreAddresses()) {
    for (int I = static_cast<int>(BlockOps.size()) - 1; I >= 0; --I) {
      const LowOp &L = BlockOps[I];
      if (L.Opcode != NdOp::LOAD || L.NumInputs < 1 ||
          L.Output.Size != Img.getPointerSize())
        continue;
      const auto Read =
          fixedBaseLoad(BlockOps, I, L.Inputs[L.NumInputs >= 2 ? 1 : 0],
                        Img.getPointerSize());
      if (!Read)
        continue;
      FixedBase = Read->Table;
      IndexReg = Read->IndexReg;
      HasScaledIndex = true;
      IndexValueAtUse = Read->Index.Value;
      IndexUseAddr = Read->Index.Addr;
      IndexUseSeq = Read->Index.Seq;
      AddressOccurrence = {BlockOps[Read->Add].Output, BlockOps[Read->Add].Addr,
                           BlockOps[Read->Add].Seq, /*DefinedAtPoint=*/true};
      LoadWidth = L.Output.Size;
      LoadIdx = I;
      break;
    }
  }

  // -O0 shared/decoupled dispatch (`&&label` computed goto): the indirect
  // branch reloads a spilled target (`ldr xT,[sp,#k]; br xT`) whose scaled
  // table load sits in a *predecessor* goto-site block
  // (`... ldr xT,[base,idx,scale]; str xT,[sp,#k]; b dispatch`).  The own-block
  // scan above sees only the frame reload, so widen the op window to the
  // single-predecessor path and rescan for the predecessor's scaled table load.
  // Acceptance is gated on an absolute code-pointer reloc run below, so a
  // register-indirect function-pointer tail call (no reloc table) is never
  // misread as a jump table.
  if (BaseReg == InvalidVA && !FixedBase) {
    std::vector<LowOp> PathOps = collectPathOps(BlkStart, Rec.Addr);
    if (PathOps.size() > BlockOps.size()) {
      for (int I = static_cast<int>(PathOps.size()) - 1; I >= 0; --I) {
        auto &L = PathOps[I];
        if (L.Opcode != NdOp::LOAD || L.NumInputs < 1)
          continue;
        uint16_t W = L.Output.Size;
        if (W != 1 && W != 2 && W != 4 && W != 8)
          continue;
        const NdVar &AddrV = (L.NumInputs >= 2) ? L.Inputs[1] : L.Inputs[0];
        if (!AddrV.isReg() && !AddrV.isTemp())
          continue;
        if (analyzeTableLoadAddr(PathOps, I - 1, AddrV, BaseReg, IndexReg,
                                 HasScaledIndex, Disp, &IndexValueAtUse,
                                 &IndexUseAddr, &IndexUseSeq,
                                 &AddressOccurrence, &FrameRuntimeBase)) {
          LoadWidth = W;
          LoadIdx = I;
          RecordLoadedEntryExtensions(PathOps, I);
          BlockOps = std::move(PathOps);
          CrossBlockReloc = true;
          break;
        }
      }
    }
  }

  // No scaled index found: try the pre-scaled (scale-1) computed-goto form,
  // where the size optimizer folded the entry-size scale into the index itself.
  va_t UnscaledTableAddr = 0;
  NdVar UnscaledLoadOutput;
  va_t UnscaledLoadAddr = InvalidVA;
  int UnscaledLoadSeq = -1;
  bool UnscaledComplete = true;
  if (BaseReg == InvalidVA && !FixedBase)
    Unscaled = detectUnscaledRelocTableLoad(
        Img, Rec, BaseReg, IndexReg, LoadWidth, Disp, UnscaledTableAddr,
        &UnscaledLoadOutput, &UnscaledLoadAddr, &UnscaledLoadSeq,
        &IndexValueAtUse, &IndexUseAddr, &IndexUseSeq, CandidateEvidenceBudget,
        &UnscaledComplete, &AddressScope);
  if (!UnscaledComplete) {
    Info.IncompleteGuardDomain = true;
    return false;
  }

  if ((BaseReg == InvalidVA && !FixedBase) || LoadWidth == 0 ||
      (!HasScaledIndex && !Unscaled))
    return false;

  // The index register at the table load (e.g. RCX in `movslq (rdx,rcx,4)`) is
  // frequently a fresh copy of the original switch variable (`mov ecx,edi`).
  // Trace it back to that source register so the guard `cmp edi,N` is matched
  // and unrelated flag masks (e.g. the parity `and x,1`) are not mistaken for
  // the table bound.  The pre-scaled form already resolved its terminal index
  // register, so skip these block-local refinements for it.
  if (!Unscaled && IndexReg != InvalidVA) {
    IndexReg = LoadIdx > 0 ? traceRegSource(BlockOps, LoadIdx - 1, IndexReg)
                           : IndexReg;
  }

  // At -O0 the guarded switch variable is spilled before the dispatch block and
  // reloaded into the index register (`str rX,[sp,#k]; ... ldr rIdx,[sp,#k]`),
  // so the `cmp`/`and` bound sits on `rX`, not the reloaded index.  Forward the
  // index through the stack slot to `rX` so the bound analysis connects — the
  // .text-embedded ARM PC-relative table carries no relocation run to bound it,
  // so without this it stays unbounded and the dispatch degrades to a tail
  // call.
  if (!Unscaled && IndexReg != InvalidVA && LoadIdx > 0)
    IndexReg =
        forwardIndexThroughStackSpill(BlockOps, LoadIdx, IndexReg, BlkStart);

  // The register added back to each loaded entry is the relative base for the
  // targets.  Three shapes occur:
  //
  //   * Plain PIC table (x64 `lea table(%rip),%rN; movslq (%rN,%idx,4),%r8;
  //     add %rN,%r8`): the register *is* the table, so Disp == 0 and the target
  //     is table_base + entry.  Fold the register to the table address.
  //
  //   * i386 PIC GOTOFF table (`mov disp(%ecx,%idx,4),%r; add %ecx,%r`): the
  //     register is the GOT base, which the loader treats as the image base 0,
  //     and the loader already baked that base into the resolved GOTOFF Disp.
  //     The GOT base is routinely spilled to a stack slot and reloaded, so a
  //     prefix-emulation fold of it is unreliable; use the image-base GOT (0)
  //     so the table sits at Disp and the target is 0 + entry.
  //
  //   * Pre-scaled computed goto: detectUnscaledRelocTableLoad already resolved
  //     the table VA (folded base, or GOTOFF disp) and confirmed its reloc run.
  uint64_t TableAddr;
  // The base register's value when its fold located the table.
  std::optional<uint64_t> FoldedTableBase;
  // A frame-register base (SP/FP) with a load displacement that is a *frame
  // offset* (not a data-segment VA) marks a stack-materialised local table: the
  // x86-64/i386 -O0 frame offset rides in the load displacement (`mov
  // (%rbp,%idx,8),-0x30`), so route it to the stack resolver (threading Disp in
  // as the frame offset).  But i386 -O2 PIC repurposes EBP as the GOT base with
  // a GOTOFF displacement that *is* a real data-segment table VA (`mov
  // 0x9c(%ebp,%idx,4),%r`) — that is a regular relative table, not a stack one
  // — so only divert a frame base when the displacement does not resolve to a
  // data segment.  (A genuine non-frame GOT-base table keeps GotOff
  // regardless.)
  const TargetRegInfo &TRIcg = getTargetRegInfo(Img.Arch);
  // A base register this block sets to a constant before the table read
  // holds that constant there, not a frame address, even when it is a frame
  // register: optimized x86-64 code keeps RBP as an ordinary register (`lea
  // table(%rip),%rbp`).
  const bool BaseHoldsConstant =
      BaseReg != InvalidVA && LoadIdx > 0 &&
      lastWriteMakesConstant(BlockOps, LoadIdx, BaseReg, Img.getPointerSize());
  const bool DispIsDataVA = Disp != 0 && Img.getSegmentFor(Disp) != nullptr;
  // Where numbers are addresses the load reads at the sum, and the low half of
  // an address is no address even if something is mapped there.
  const bool DispNamesData =
      DispIsDataVA && (Img.Arch == Arch::X86 || !Img.numbersAreAddresses());
  // An earlier block may set the base, before a loop of dispatches for one, and
  // code without a frame pointer keeps it in that register as in any other
  // (RISC-V's s0). An address that is one constant on every path is no frame
  // address, and in a large function that costs less to prove than following
  // the frame does.
  const bool GPRelative =
      mips::hasClassicProcedureMode(Img) && Img.MIPS->PICGP &&
      LoadWidth == Img.getPointerSize() && LoadIdx >= 0 &&
      mipsRelativeLoad(BlockOps, Img.Arch, Img.getPointerSize(),
                       getInsnAlignment(),
                       !Img.numbersAreAddresses()) == LoadIdx;
  std::optional<va_t> ConstantBase;
  // The GP can be outside every mapped segment. Its displaced table and the
  // target add must independently prove this particular anchor below.
  if (GPRelative && BaseReg == mipsreg::GP && Disp != 0)
    ConstantBase = mipsRegisterCodeAddress(Img.Arch, *Img.MIPS->PICGP);
  else if (BaseReg != InvalidVA && !BaseHoldsConstant && !FixedBase &&
           !Unscaled && !DispNamesData) {
    bool ConstantComplete = false;
    ConstantBase = queryConstantAddressAtUse(Img, FrameRuntimeBase.Use,
                                             CandidateEvidenceBudget,
                                             ConstantComplete, &AddressScope);
  }
  const bool MayBeFrame =
      BaseReg != InvalidVA && !BaseHoldsConstant && !ConstantBase;
  bool BaseIsFrame = MayBeFrame && TRIcg.isFrameReg(BaseReg);
  if (MayBeFrame && !BaseIsFrame && !FixedBase) {
    // AArch64/ARM commonly materialise a local table base in a scratch
    // register (`add x8, sp, #off`) before combining it with the scaled index.
    // This preflight only decides whether the full all-path stack-table
    // resolver should run; it does not authorise a source or a target.  Start
    // from the exact input occurrence recorded by analyzeTableLoadAddr and
    // accept only a bounded chain of address-preserving operations that
    // reaches an architectural frame register.
    auto derivedFromFrameAtExactUse = [&]() {
      bool EvidenceComplete = true;
      auto chargeEvidence = [&](size_t Amount = 1) {
        if (EvidenceComplete && consumeStackTableEvidence(Amount))
          return true;
        EvidenceComplete = false;
        StackTableEvidenceIncompleteBranches.insert(Rec.Addr);
        return false;
      };
      auto orderedLookupWork = [](size_t Count) {
        size_t Work = 1;
        for (size_t N = Count; N > 1; N = N / 2 + N % 2)
          ++Work;
        return Work;
      };

      const JumpTableValueOccurrence &Use = FrameRuntimeBase.Use;
      if (Use.Value.Size == 0 || Use.Addr == InvalidVA || Use.Seq < 0 ||
          Use.DefinedAtPoint || (!Use.Value.isReg() && !Use.Value.isTemp()))
        return false;

      if (!chargeEvidence(orderedLookupWork(Insns.size())))
        return false;
      const auto UseInsn = Insns.find(Use.Addr);
      if (UseInsn == Insns.end())
        return false;
      const LowOp *UseOp = nullptr;
      for (const LowOp &Op : UseInsn->second.Ops) {
        if (!chargeEvidence())
          return false;
        if (Op.Addr != Use.Addr || Op.Seq != Use.Seq)
          continue;
        unsigned ExactInputs = 0;
        for (unsigned N = 0; N < Op.NumInputs; ++N) {
          if (!chargeEvidence())
            return false;
          ExactInputs += Op.Inputs[N] == Use.Value;
        }
        if (UseOp || ExactInputs != 1)
          return false;
        UseOp = &Op;
      }
      if (!UseOp)
        return false;

      NdVar Value = Use.Value;
      va_t BeforeAddr = UseOp->Addr;
      int BeforeSeq = UseOp->Seq;
      for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
        if (!chargeEvidence())
          return false;
        if (Value.isReg() && TRIcg.isFrameReg(Value.Offset))
          return true;
        if (!Value.isReg() && !Value.isTemp())
          return false;

        if (!chargeEvidence(orderedLookupWork(Insns.size())))
          return false;
        const LowOp *Def = nullptr;
        auto It = Insns.upper_bound(BeforeAddr);
        while (It != Insns.begin()) {
          --It;
          if (It->first < CurrentFuncEntry)
            break;
          if (!chargeEvidence())
            return false;
          for (auto OpIt = It->second.Ops.rbegin();
               OpIt != It->second.Ops.rend(); ++OpIt) {
            if (!chargeEvidence())
              return false;
            if (OpIt->Addr > BeforeAddr ||
                (OpIt->Addr == BeforeAddr && OpIt->Seq >= BeforeSeq))
              continue;
            if (OpIt->Output == Value) {
              Def = &*OpIt;
              break;
            }
          }
          if (Def)
            break;
        }
        if (!Def)
          return false;

        NdVar Next;
        if (Def->Opcode == NdOp::COPY && Def->NumInputs >= 1 &&
            (Def->Inputs[0].isReg() || Def->Inputs[0].isTemp())) {
          Next = Def->Inputs[0];
        } else if (Def->Opcode == NdOp::INT_ZEXT && Def->NumInputs >= 1 &&
                   Def->Inputs[0].Size == Img.getPointerSize() &&
                   Def->Output.Size > Def->Inputs[0].Size &&
                   (Def->Inputs[0].isReg() || Def->Inputs[0].isTemp())) {
          Next = Def->Inputs[0];
        } else if (Def->Opcode == NdOp::INT_ADD && Def->NumInputs >= 2) {
          const bool LeftScalar =
              Def->Inputs[0].isConst() &&
              Def->Inputs[0].Provenance == ConstantAddressProvenance::Scalar;
          const bool RightScalar =
              Def->Inputs[1].isConst() &&
              Def->Inputs[1].Provenance == ConstantAddressProvenance::Scalar;
          if (LeftScalar == RightScalar)
            return false;
          Next = Def->Inputs[LeftScalar ? 1 : 0];
          if (!Next.isReg() && !Next.isTemp())
            return false;
        } else if (Def->Opcode == NdOp::INT_SUB && Def->NumInputs >= 2 &&
                   Def->Inputs[1].isConst() &&
                   Def->Inputs[1].Provenance ==
                       ConstantAddressProvenance::Scalar &&
                   (Def->Inputs[0].isReg() || Def->Inputs[0].isTemp())) {
          Next = Def->Inputs[0];
        } else {
          return false;
        }
        Value = Next;
        BeforeAddr = Def->Addr;
        BeforeSeq = Def->Seq;
      }
      return false;
    };
    BaseIsFrame = derivedFromFrameAtExactUse();
  }
  if (StackTableEvidenceIncompleteBranches.count(Rec.Addr))
    return false;

  // Only i386 ELF legitimately reuses a nominal frame register as its GOT
  // base.  A data-looking displacement must not redirect a derived ARM frame
  // base away from the all-path stack proof.
  const bool FrameMayBeI386GOT = BaseIsFrame && Img.Arch == Arch::X86 &&
                                 Img.isELF() && Img.getPointerSize() == 4 &&
                                 DispIsDataVA;
  // A loader-normalized relocation may place the complete table VA directly
  // in the displacement field.  Accept that interpretation only when the
  // displacement itself names mapped data; an unmapped PE RVA must instead be
  // added to its authenticated image-base occurrence below.
  const bool GotOff = DispNamesData && (!BaseIsFrame || FrameMayBeI386GOT);
  if (FixedBase) {
    TableAddr = *FixedBase;
  } else if (Unscaled) {
    TableAddr = UnscaledTableAddr;
  } else if (GotOff) {
    TableAddr = Disp;
  } else {
    // Fold the base register where the address reads it. By the branch it may
    // be reused (`add %r11,%r10; mov %edx,%r11d; jmp *%r10`), and by the load
    // it may hold the sum already (ARM `add rB,rB,idx,lsl#k; ldr [rB]`).
    const va_t FoldAt = FrameRuntimeBase.Use.Addr;
    // A local (non-`static`) computed-goto table is materialised on the stack
    // at -O0: the base register is a frame slot (SP/FP + const) into which the
    // read-only initializer run was copied.  Such a base folds to a bogus
    // low/stack address rather than a data segment, so try the stack-table
    // resolver first — it is gated on a frame-register base *and* a
    // code-pointer reloc run at the traced init source, returning InvalidVA for
    // any non-stack base, so a normal PIC/lea base falls through to the fold
    // below.
    bool StackTableMutated = false;
    std::vector<JumpTableFrameInitializerChunk> StackInitializers;
    std::vector<JumpTableValueOccurrence> StackStorageConsumers;
    va_t StackSrc = InvalidVA;
    if (BaseIsFrame)
      StackSrc = resolveStackMaterializedTableSource(
          Img, Rec, BlockOps, LoadIdx, BaseReg, LoadWidth,
          FrameRuntimeBase.ByteAddend, &StackTableMutated, &StackInitializers,
          &StackStorageConsumers);
    // Resource exhaustion is not negative table evidence.  Stop this strategy
    // transaction immediately so the same branch cannot be reinterpreted by a
    // cheaper numeric/folding fallback after its stack proof became incomplete.
    if (StackTableEvidenceIncompleteBranches.count(Rec.Addr))
      return false;
    if (StackSrc != InvalidVA) {
      FrameLabelTableSources.insert_or_assign(Rec.Addr, StackSrc);
      TableAddr = StackSrc;
      if (AddressOccurrence.Value.Size == 0 ||
          AddressOccurrence.Addr == InvalidVA || AddressOccurrence.Seq < 0 ||
          !AddressOccurrence.DefinedAtPoint)
        return false;
      if (FrameRuntimeBase.Use.Value.Size == 0 ||
          FrameRuntimeBase.Use.Addr == InvalidVA ||
          FrameRuntimeBase.Use.Seq < 0 || FrameRuntimeBase.Use.DefinedAtPoint ||
          StackInitializers.empty())
        return false;
      Info.AuthenticatedFrameStorage.RuntimeBase = FrameRuntimeBase;
      Info.AuthenticatedFrameStorage.CompleteAddress = AddressOccurrence;
      Info.AuthenticatedFrameStorage.Initializers =
          std::move(StackInitializers);
      Info.AuthenticatedStorageConsumers = std::move(StackStorageConsumers);
      // A runtime-permuted stack table keeps its (static) targets so the
      // dispatch retains successors, but is marked so the emitter traps rather
      // than dispatching on the now-stale index->target map.
      Info.MutatedUnsafe = StackTableMutated;
    } else {
      bool BaseComplete = ConstantBase.has_value();
      std::optional<va_t> RelBaseOpt = ConstantBase;
      if (!RelBaseOpt)
        RelBaseOpt = foldTableAddressAtUse(
            Img, Rec, FrameRuntimeBase.Use, BaseReg, FoldAt,
            CandidateEvidenceBudget, BaseComplete,
            /*AllowUnmappedCOFFImageBase=*/Disp != 0 && Img.isCOFF(),
            &AddressScope);
      if (!BaseComplete) {
        Info.IncompleteGuardDomain = true;
        return false;
      }
      // Clang -O0 spills the GOT register and reloads it for the dispatch,
      // which no block-local fold follows.  In a linked i386 image, propose
      // the GOT address the image records; the displaced-base role must still
      // prove that the reload holds it on every path.
      if (!RelBaseOpt && Disp != 0 && LoadWidth == 4 && LoadIdx > 0 &&
          lastWriteReloadsFrameCell(BlockOps, LoadIdx, BaseReg,
                                    Img.getPointerSize(), TRIcg))
        RelBaseOpt = Img.linkedI386GlobalOffsetTable();
      if (!RelBaseOpt)
        return false;
      FoldedTableBase = RelBaseOpt;
      TableAddr = *RelBaseOpt;
      if (Disp != 0) {
        const unsigned PointerBits =
            static_cast<unsigned>(Img.getPointerSize()) * 8u;
        if (PointerBits == 0 || PointerBits > 64)
          return false;
        const int64_t SignedDisp =
            llvm::APInt(PointerBits, Disp).sextOrTrunc(64).getSExtValue();
        if (FrameRuntimeBase.ByteAddend != SignedDisp ||
            FrameRuntimeBase.Use.Value.Size != Img.getPointerSize() ||
            FrameRuntimeBase.Use.Addr == InvalidVA ||
            FrameRuntimeBase.Use.Seq < 0 ||
            FrameRuntimeBase.Use.DefinedAtPoint ||
            (AddressOccurrence.Value.Size != Img.getPointerSize() &&
             !(hasMIPS32BitAddressIn64BitGPR(Img.Arch) &&
               AddressOccurrence.Value.Size == sizeof(uint64_t))) ||
            AddressOccurrence.Addr == InvalidVA || AddressOccurrence.Seq < 0 ||
            !AddressOccurrence.DefinedAtPoint)
          return false;
        const std::optional<va_t> WithDisp =
            checkedVAOffset(TableAddr, SignedDisp);
        if (!WithDisp)
          return false;
        Info.AuthenticatedDisplacedAddress = {
            FrameRuntimeBase.Use, AddressOccurrence,
            static_cast<va_t>(*RelBaseOpt), SignedDisp};
        TableAddr = *WithDisp;
      }
      if (!Img.getSegmentFor(TableAddr))
        return false;
    }
  }

  const auto *Seg = Img.getSegmentFor(TableAddr);
  if (!Seg || Seg->Data.empty())
    return false;

  Info.setBaseAddr(TableAddr);
  Info.EntrySize = LoadWidth;
  Info.IndexReg = IndexReg;
  Info.IndexValueAtUse = IndexValueAtUse;
  Info.IndexUseAddr = IndexUseAddr;
  Info.IndexUseSeq = IndexUseSeq;
  if (LoadIdx >= 0) {
    Info.TableLoadAddr = BlockOps[LoadIdx].Addr;
    Info.TableLoadSeq = BlockOps[LoadIdx].Seq;
    Info.TargetLoads = {{BlockOps[LoadIdx].Output, BlockOps[LoadIdx].Addr,
                         BlockOps[LoadIdx].Seq,
                         /*DefinedAtPoint=*/true}};
  } else if (Unscaled && UnscaledLoadAddr != InvalidVA) {
    Info.TargetLoads = {{UnscaledLoadOutput, UnscaledLoadAddr, UnscaledLoadSeq,
                         /*DefinedAtPoint=*/true}};
    Info.TableLoadAddr = UnscaledLoadAddr;
    Info.TableLoadSeq = UnscaledLoadSeq;
  }

  // Reloc-driven absolute table: a run of loader-applied absolute code-pointer
  // relocations starting at the base means the entries are absolute targets;
  // the bounded run length is authenticated physical capacity.  This recovers
  // a computed-goto or threaded dispatch (which has no comparison guard to
  // bound it) and resolves
  // the 4-byte absolute-vs-PIC-relative ambiguity — a PIC switch table carries
  // no relocations on its entries.
  uint32_t RelocRun = countCodePtrRelocRun(Img, TableAddr, LoadWidth);
  if (const uint64_t ObjectSize = Img.dataObjectSizeAt(TableAddr);
      ObjectSize != 0 && LoadWidth != 0 && ObjectSize % LoadWidth == 0) {
    const uint64_t Slots = ObjectSize / LoadWidth;
    if (Slots >= limits::kMinJumpTableEntries && Slots < RelocRun &&
        Slots <= limits::kMaxJumpTableEntries)
      RelocRun = static_cast<uint32_t>(Slots);
  }

  // A stack-table source proof is not complete until its exact initializer
  // occurrences have also been reconciled with the independently published
  // relocation anchors below.  Keep that post-processing on the same
  // resolver-stage allowance as the frame/memory proof: every candidate in
  // this graph shares one transactional scan budget.  Ordinary non-stack
  // tables retain their existing behaviour and do not consume this specialized
  // allowance.
  const bool BudgetAuthenticatedSources =
      !Info.AuthenticatedFrameStorage.Initializers.empty();
  bool AuthenticatedSourceEvidenceComplete = true;
  auto chargeAuthenticatedSourceEvidence = [&](size_t Amount = 1) {
    if (!BudgetAuthenticatedSources)
      return true;
    if (AuthenticatedSourceEvidenceComplete &&
        consumeStackTableEvidence(Amount))
      return true;
    AuthenticatedSourceEvidenceComplete = false;
    StackTableEvidenceIncompleteBranches.insert(Rec.Addr);
    return false;
  };

  // currentRelocatedInstructionTableAnchors() visits every published address
  // occurrence once.  Pre-charge that exact traversal so exhaustion happens
  // before it can construct a partial candidate-local anchor set.
  if (!chargeAuthenticatedSourceEvidence(
          RelocatedInstructionAddressOccurrences.size()))
    return false;
  std::set<va_t> CandidateAnchors =
      currentRelocatedInstructionTableAnchors(Img);
  // The source trace above authenticates the exact immutable LOADs that filled
  // this frame table.  Their address materializations are consumers of this
  // candidate's one storage owner, not independent adjacent table bases.  Drop
  // only exact source occurrences whose complete byte spans belong to this
  // candidate.  Loader-field authority remains field keyed; linked AArch64 may
  // instead use a field-less relocation-free dereference certificate.  Adjusted
  // pointers and unrelated anchors, including an adjacent table in the same
  // section, continue to bound the run.
  auto authenticatedSourceForOccurrence =
      [&](const RelocatedInstructionAddressOccurrence &Occurrence)
      -> std::optional<AuthenticatedSourceAnchorExemption> {
    auto Matches = [&](const JumpTableValueOccurrence &Producer, va_t FieldVA,
                       va_t TargetVA, va_t OwnerVA,
                       ConstantAddressProvenance Provenance,
                       va_t EffectiveSourceVA, uint64_t SourceByteCount)
        -> std::optional<AuthenticatedSourceAnchorExemption> {
      if (TargetVA == InvalidVA || OwnerVA == InvalidVA ||
          EffectiveSourceVA == InvalidVA || SourceByteCount == 0 ||
          Provenance != ConstantAddressProvenance::DataAddress ||
          Occurrence.TargetVA != TargetVA ||
          Occurrence.TargetOwnerVA != OwnerVA ||
          Occurrence.Provenance != Provenance ||
          Occurrence.InstructionAddr != Producer.Addr ||
          Occurrence.OpSeq != Producer.Seq || Occurrence.OutputMayDepend)
        return std::nullopt;
      const bool ExactLoaderField =
          Occurrence.Authority ==
              RelocatedInstructionAddressProofKind::LoaderField &&
          FieldVA != InvalidVA && Occurrence.FieldVA == FieldVA;
      const bool ExactRelocationFreeOccurrence =
          Occurrence.Authority == RelocatedInstructionAddressProofKind::
                                      AArch64RelocationFreeDataDereference &&
          FieldVA == InvalidVA && Occurrence.FieldVA == InvalidVA;
      if (!ExactLoaderField && !ExactRelocationFreeOccurrence)
        return std::nullopt;
      const bool ExactProducer =
          Producer.DefinedAtPoint
              ? Occurrence.DefinesOutput &&
                    Occurrence.OutputWitness == Producer.Value
              : !Occurrence.DefinesOutput && Occurrence.InputIndex >= 0 &&
                    Producer.Value.isConst() &&
                    Producer.Value.Offset == TargetVA &&
                    Producer.Value.Provenance == Provenance &&
                    Producer.Value.AddressOwnerVA == OwnerVA;
      if (!ExactProducer)
        return std::nullopt;
      return AuthenticatedSourceAnchorExemption{
          TableAddr, FieldVA,           TargetVA,
          OwnerVA,   EffectiveSourceVA, SourceByteCount};
    };
    std::optional<AuthenticatedSourceAnchorExemption> Exact;
    auto RecordExact =
        [&](std::optional<AuthenticatedSourceAnchorExemption> Candidate) {
          if (!Candidate)
            return true;
          if (Exact)
            return false;
          Exact = std::move(Candidate);
          return true;
        };
    for (const JumpTableFrameInitializerChunk &Initializer :
         Info.AuthenticatedFrameStorage.Initializers) {
      if (!chargeAuthenticatedSourceEvidence())
        return std::nullopt;
      if (Initializer.IsMemcpy &&
          !RecordExact(Matches(
              Initializer.StaticSourceProducer, Initializer.StaticSourceFieldVA,
              Initializer.StaticSourceProducerTargetVA,
              Initializer.StaticSourceOwnerVA,
              Initializer.StaticSourceProvenance,
              Initializer.StaticSourceAddress, Initializer.ByteCount)))
        return std::nullopt;
      for (const auto &Source : Initializer.StaticSources) {
        if (!chargeAuthenticatedSourceEvidence())
          return std::nullopt;
        if (!RecordExact(Matches(
                Source.StaticAddressProducer, Source.StaticAddressFieldVA,
                Source.StaticAddressProducerTargetVA,
                Source.StaticAddressOwnerVA, Source.StaticAddressProvenance,
                Source.StaticAddress, Source.ByteCount)))
          return std::nullopt;
      }
    }
    return Exact;
  };
  // Keep exact decoded identities instead of copying their variable-length
  // proof payloads.  Loader-field exemptions are also passed to the raw
  // loader-anchor helper; relocation-free identities have no FieldVA and can
  // only remove their already-published decoded anchor below.
  struct AuthenticatedOccurrenceSource {
    AuthenticatedSourceAnchorExemption Exemption;
    size_t OccurrenceIndex = 0;
  };
  std::map<va_t, AuthenticatedOccurrenceSource>
      AuthenticatedLoaderOccurrenceSources;
  std::vector<AuthenticatedOccurrenceSource>
      AuthenticatedRelocationFreeOccurrenceSources;
  std::map<va_t, AuthenticatedSourceAnchorExemption> AuthenticatedSources;
  std::set<va_t> AmbiguousAuthenticatedSourceFields;
  if (BudgetAuthenticatedSources) {
    for (size_t OccurrenceIndex = 0;
         OccurrenceIndex < RelocatedInstructionAddressOccurrences.size();
         ++OccurrenceIndex) {
      const RelocatedInstructionAddressOccurrence &Occurrence =
          RelocatedInstructionAddressOccurrences[OccurrenceIndex];
      if (!chargeAuthenticatedSourceEvidence())
        return false;
      std::optional<AuthenticatedSourceAnchorExemption> Exemption =
          authenticatedSourceForOccurrence(Occurrence);
      if (!AuthenticatedSourceEvidenceComplete)
        return false;
      if (!Exemption)
        continue;
      if (Occurrence.Width == 0)
        continue;

      unsigned LoaderFieldMatches = 0;
      bool HasCompleteRawField = false;
      const bool IsLoaderField =
          Occurrence.Authority ==
          RelocatedInstructionAddressProofKind::LoaderField;
      if (IsLoaderField) {
        // First validate the direct source span against the exact target/owner
        // already bound to this decoded operation. A synthetic complete field
        // is used only for the shared span/owner predicate; a separate check
        // below requires exactly one real loader-side field record.
        const RelocatedAddressField ExactDecodedField{
            0, Occurrence.TargetVA, Occurrence.Width, Occurrence.TargetOwnerVA};
        if (!authenticatedSourceAnchorExemptionMatches(
                *Exemption, TableAddr, LoadWidth, RelocRun, Exemption->FieldVA,
                ExactDecodedField))
          continue;

        const auto Field =
            Img.DataAddressRelocOperands.find(Exemption->FieldVA);
        if (Field != Img.DataAddressRelocOperands.end() &&
            Field->second.Width == Occurrence.Width &&
            Field->second.TargetOwnerVA == Occurrence.TargetOwnerVA &&
            Field->second.PCRelativeFromInstructionEnd ==
                Occurrence.PCRelativeFromInstructionEnd) {
          if (Field->second.PCRelativeFromInstructionEnd) {
            // The loader cannot know InsnEnd and therefore must not publish an
            // approximate target.  Occurrence.TargetVA is the sole target.
            if (Field->second.TargetVA == InvalidVA)
              ++LoaderFieldMatches;
          } else if (Field->second.TargetVA == Occurrence.TargetVA) {
            ++LoaderFieldMatches;
            HasCompleteRawField = true;
          }
        }
        const auto Materialized =
            Img.InstructionAddressMaterializations.find(Exemption->FieldVA);
        if (Materialized != Img.InstructionAddressMaterializations.end() &&
            Occurrence.DefinesOutput &&
            !Occurrence.PCRelativeFromInstructionEnd && Occurrence.Width == 4 &&
            Materialized->second.TargetVA == Occurrence.TargetVA &&
            Materialized->second.TargetOwnerVA == Occurrence.TargetOwnerVA)
          ++LoaderFieldMatches;
        const auto ARMRelative =
            Img.ARMRelativeLiteralFields.find(Exemption->FieldVA);
        if (ARMRelative != Img.ARMRelativeLiteralFields.end() &&
            Occurrence.DefinesOutput &&
            !Occurrence.PCRelativeFromInstructionEnd && Occurrence.Width == 4 &&
            ARMRelative->second.TargetVA == Occurrence.TargetVA &&
            ARMRelative->second.TargetOwnerVA == Occurrence.TargetOwnerVA)
          ++LoaderFieldMatches;
        if (LoaderFieldMatches != 1 ||
            AmbiguousAuthenticatedSourceFields.count(Exemption->FieldVA))
          continue;
        if (!AuthenticatedLoaderOccurrenceSources
                 .emplace(
                     Exemption->FieldVA,
                     AuthenticatedOccurrenceSource{*Exemption, OccurrenceIndex})
                 .second) {
          AuthenticatedLoaderOccurrenceSources.erase(Exemption->FieldVA);
          AuthenticatedSources.erase(Exemption->FieldVA);
          AmbiguousAuthenticatedSourceFields.insert(Exemption->FieldVA);
          continue;
        }
        if (HasCompleteRawField)
          AuthenticatedSources.emplace(Exemption->FieldVA, *Exemption);
        continue;
      }

      if (Img.Arch != Arch::AArch64 || Img.IsRelocatable ||
          !authenticatedSourceAnchorExemptionMatches(
              *Exemption, TableAddr, LoadWidth, RelocRun, Occurrence))
        continue;
      AuthenticatedRelocationFreeOccurrenceSources.push_back(
          {*Exemption, OccurrenceIndex});
    }

    std::set<va_t> AuthenticatedSourceTargets;
    for (const auto &[FieldVA, Source] : AuthenticatedLoaderOccurrenceSources) {
      if (!chargeAuthenticatedSourceEvidence())
        return false;
      (void)FieldVA;
      AuthenticatedSourceTargets.insert(Source.Exemption.TargetVA);
    }
    for (const AuthenticatedOccurrenceSource &Source :
         AuthenticatedRelocationFreeOccurrenceSources) {
      if (!chargeAuthenticatedSourceEvidence())
        return false;
      AuthenticatedSourceTargets.insert(Source.Exemption.TargetVA);
    }
    std::set<va_t> TargetsWithIndependentOccurrences;
    for (size_t OccurrenceIndex = 0;
         OccurrenceIndex < RelocatedInstructionAddressOccurrences.size();
         ++OccurrenceIndex) {
      const RelocatedInstructionAddressOccurrence &Occurrence =
          RelocatedInstructionAddressOccurrences[OccurrenceIndex];
      if (!chargeAuthenticatedSourceEvidence())
        return false;
      if (!AuthenticatedSourceTargets.count(Occurrence.TargetVA) ||
          !PublishedReachableInsns.count(Occurrence.InstructionAddr) ||
          Occurrence.OutputMayDepend ||
          Occurrence.Provenance != ConstantAddressProvenance::DataAddress ||
          (!Img.RelCodeRelocSlots.count(Occurrence.TargetVA) &&
           !Img.CodePtrRelocSlots.count(Occurrence.TargetVA)))
        continue;
      const size_t AuthenticatedOccurrenceCount =
          AuthenticatedLoaderOccurrenceSources.size() +
          AuthenticatedRelocationFreeOccurrenceSources.size();
      if (!chargeAuthenticatedSourceEvidence(AuthenticatedOccurrenceCount))
        return false;
      auto MatchesAuthenticatedSource =
          [&](const AuthenticatedOccurrenceSource &Source) {
            return Source.Exemption.TargetVA == Occurrence.TargetVA &&
                   Source.Exemption.TargetOwnerVA == Occurrence.TargetOwnerVA &&
                   Source.OccurrenceIndex == OccurrenceIndex;
          };
      const bool IsAuthenticatedSource =
          std::any_of(AuthenticatedLoaderOccurrenceSources.begin(),
                      AuthenticatedLoaderOccurrenceSources.end(),
                      [&](const auto &Item) {
                        return MatchesAuthenticatedSource(Item.second);
                      }) ||
          std::any_of(AuthenticatedRelocationFreeOccurrenceSources.begin(),
                      AuthenticatedRelocationFreeOccurrenceSources.end(),
                      MatchesAuthenticatedSource);
      if (!IsAuthenticatedSource)
        TargetsWithIndependentOccurrences.insert(Occurrence.TargetVA);
    }
    for (va_t Target : AuthenticatedSourceTargets) {
      if (!chargeAuthenticatedSourceEvidence())
        return false;
      if (!TargetsWithIndependentOccurrences.count(Target))
        CandidateAnchors.erase(Target);
    }
  }

  // boundCodePtrRunByNextAnchor() copies both anchor sets, scans every loader
  // address-relocation field once, then walks at most the union of those three
  // inventories.  Charge that provable upper bound before entering the helper;
  // this keeps an exhausted stack candidate transactional without changing the
  // shared helper's non-stack callers.
  if (RelocRun != 0) {
    if (!chargeAuthenticatedSourceEvidence(Img.RelCodeTableAnchors.size()) ||
        !chargeAuthenticatedSourceEvidence(CandidateAnchors.size()) ||
        !chargeAuthenticatedSourceEvidence(
            Img.DataAddressRelocOperands.size()) ||
        !chargeAuthenticatedSourceEvidence(Img.RelCodeTableAnchors.size()) ||
        !chargeAuthenticatedSourceEvidence(CandidateAnchors.size()) ||
        !chargeAuthenticatedSourceEvidence(Img.DataAddressRelocOperands.size()))
      return false;
  }
  RelocRun =
      boundCodePtrRunByNextAnchor(Img, TableAddr, LoadWidth, RelocRun,
                                  CandidateAnchors, AuthenticatedSources);
  // The pre-scaled form is only sound when a relocation run confirms the table;
  // without one there is no valid decoding for a bare base+index load.
  if (Unscaled && RelocRun < limits::kMinJumpTableEntries)
    return false;
  // A cross-block (decoupled-dispatch) table is trusted only when an absolute
  // code-pointer reloc run confirms it; otherwise the widened op window could
  // latch a coincidental scaled load on a non-jump-table indirect branch.  An
  // image that is loaded where it was linked has no such run to show.  There
  // the proof of the finished table decides alone: every way into the jump
  // brings this scaled index, and the guard bounds it.  MIPS code scales in
  // the delay slot of that guard.
  if (CrossBlockReloc && RelocRun < limits::kMinJumpTableEntries &&
      !Img.numbersAreAddresses() && !GPRelative)
    return false;
  if (RelocRun >= limits::kMinJumpTableEntries) {
    Info.IsRelative = false;
    Info.IsSigned = false;
    Info.PhysicalCapacity = RelocRun;
    Info.RelocAbsolute = true;
    // A pre-scaled index already byte-scales the entry (`table + entry*size`),
    // so its case values are the byte offsets {0, size, 2*size, ...} rather
    // than 0..N-1; record the stride so recoverCaseLabels emits matching
    // labels.
    if (Unscaled) {
      Info.Stride = LoadWidth;
      Info.PreScaledIndex = true;
    }
  } else if (GotOff) {
    // GOTOFF entries are target - GOT_base; with GOT_base = 0 they equal the
    // absolute target addresses.
    Info.IsRelative = false;
    Info.IsSigned = false;
  } else if (GPRelative) {
    Info.IsRelative = true;
    Info.IsSigned = true;
    Info.setTargetBase(mipsRegisterCodeAddress(Img.Arch, *Img.MIPS->PICGP));
  } else if (const EntryUse Use =
                 LoadIdx >= 0 && LoadWidth == sizeof(uint32_t)
                     ? entryUse(BlockOps, LoadIdx,
                                jumpAddressUse(Rec.Ops, Img.getPointerSize(),
                                               getInsnAlignment()))
                     : EntryUse::Other;
             Use != EntryUse::Other) {
    // The word is an address as the linker wrote it, which is where the code
    // stands only in an image that is loaded where it was linked.
    if (!Img.numbersAreAddresses())
      return false;
    Info.IsRelative = false;
    Info.IsSigned = Use == EntryUse::SignExtended;
  } else {
    Info.IsRelative = (LoadWidth < limits::kMaxEntryBytes);
    if (SawSext && SawZext)
      return false;
    Info.IsSigned = SawSext || (!SawZext && LoadWidth < limits::kMaxEntryBytes);
  }

  // AArch64 -O0 word tables add the signed entry to a separate `adr` anchor
  // rather than to the table base (`adr xA,.L; ldrsw xO,[tbl,idx,4]; add xA,xA,
  // xO; br xA`), so the target is anchor+entry, not table+entry.  Detect the
  // add feeding the branch whose other operand is a pure code-address constant
  // (an `adr`, traced through COPY only — never a LOAD, which is the
  // entry/offset) distinct from the (rodata) table, and use it as the target
  // base.  x64 PIC (added operand is the non-executable rodata table) and ARM32
  // (anchor *is* the table base) do not match, so they keep table-relative
  // targets.
  if (Info.IsRelative && !Info.HasTargetBase) {
    uint64_t BrReg = InvalidVA;
    for (auto &Op : Rec.Ops)
      if (Op.Opcode == NdOp::INDIR_BR && Op.NumInputs >= 1 &&
          Op.Inputs[0].isReg()) {
        BrReg = Op.Inputs[0].Offset;
        break;
      }
    int AddD = -1;
    if (BrReg != InvalidVA)
      for (int I = static_cast<int>(BlockOps.size()) - 1; I >= 0; --I)
        if (BlockOps[I].Opcode == NdOp::INT_ADD && BlockOps[I].Output.isReg() &&
            BlockOps[I].Output.Offset == BrReg && BlockOps[I].NumInputs >= 2) {
          AddD = I;
          break;
        }
    if (AddD >= 0) {
      va_t AddAddr = BlockOps[AddD].Addr;
      // foldRegConstant can evaluate a concrete LOAD along the current path.
      // Such a value is not an independent target anchor: for an inline ARM
      // table the first loaded relative offset may itself name executable
      // code and would otherwise be mistaken for a separate base.  Admit only
      // bounded, load-free arithmetic rooted in constants before consulting
      // the fold.  Unsupported or over-deep expressions fail closed here and
      // simply retain the ordinary table-relative anchor.
      auto isLoadFreeAnchor = [&](NdVar Root,
                                  int Before) -> std::optional<bool> {
        size_t WorkRemaining = limits::kMaxSliceDepth * 4;
        std::function<std::optional<bool>(NdVar, int, int)> Visit =
            [&](NdVar Value, int From, int Depth) -> std::optional<bool> {
          if (WorkRemaining == 0 || Depth > limits::kMaxSliceDepth)
            return std::nullopt;
          --WorkRemaining;
          if (Value.isConst())
            return true;
          if (!Value.isReg() && !Value.isTemp())
            return false;
          const int DefIdx = reachingDefIdx(BlockOps, From, Value);
          if (DefIdx < 0)
            return std::nullopt;
          const LowOp &Def = BlockOps[DefIdx];
          if (Def.Opcode == NdOp::LOAD)
            return false;
          switch (Def.Opcode) {
          case NdOp::COPY:
          case NdOp::INT_ZEXT:
          case NdOp::INT_SEXT:
          case NdOp::SUBBYTES:
            if (Def.NumInputs < 1)
              return std::nullopt;
            return Visit(Def.Inputs[0], DefIdx - 1, Depth + 1);
          case NdOp::INT_ADD:
          case NdOp::INT_SUB:
            if (Def.NumInputs < 2)
              return std::nullopt;
            for (int Input = 0; Input < 2; ++Input) {
              const std::optional<bool> LoadFree =
                  Visit(Def.Inputs[Input], DefIdx - 1, Depth + 1);
              if (!LoadFree || !*LoadFree)
                return LoadFree;
            }
            return true;
          default:
            return false;
          }
        };
        return Visit(Root, Before, /*Depth=*/0);
      };
      auto traceConstAnchor = [&](NdVar V,
                                  int From) -> std::optional<uint64_t> {
        bool AddressComplete = false;
        const auto Address = queryConstantAddressAtUse(
            Img, {V, BlockOps[AddD].Addr, BlockOps[AddD].Seq, false},
            CandidateEvidenceBudget, AddressComplete, &AddressScope);
        if (!AddressComplete) {
          Info.IncompleteGuardDomain = true;
          return std::nullopt;
        }
        if (Address)
          return Address;
        const std::optional<bool> LoadFree = isLoadFreeAnchor(V, From);
        // A Win64 switch can keep the image base it located the table with in
        // a register set before an earlier dispatch, so the anchor has no
        // definition in this block.  That register's fold already gave the
        // table address; the point-sensitive anchor proof in
        // branchTargetDependsOnTableLoad must still establish it on every
        // path before publication.
        if (!LoadFree && Img.isCOFF() && Img.Arch == Arch::X64 &&
            FoldedTableBase && V.isReg() && V.Offset == BaseReg)
          return *FoldedTableBase;
        if (!LoadFree || !*LoadFree)
          return std::nullopt;
        for (int G = 0; G < limits::kMaxSliceDepth; ++G) {
          if (V.isConst())
            return V.Offset;
          if (!V.isReg() && !V.isTemp())
            return std::nullopt;
          // A PC-relative LEA commonly reaches the final target ADD through a
          // named register.  Fold that register at this exact use before the
          // structural COPY-only walk: the LEA itself is represented as an
          // address plus a scalar INT_ADD, which is intentionally not a plain
          // transport.  Publication still requires the point-sensitive
          // anchor occurrence in branchTargetDependsOnTableLoad below.
          if (V.isReg()) {
            auto Folded = foldRegConstant(Img, Rec, V.Offset, AddAddr, {},
                                          /*RequireMappedValue=*/true,
                                          /*AllowUnmappedCOFFImageBase=*/
                                          Disp != 0 && Img.isCOFF());
            if (Folded)
              return *Folded;
          }
          int D = reachingDefIdx(BlockOps, From, V);
          if (D < 0) {
            return std::nullopt;
          }
          const LowOp &O = BlockOps[D];
          if (O.Opcode != NdOp::COPY || O.NumInputs < 1)
            return std::nullopt;
          if (O.Inputs[0].isConst())
            return O.Inputs[0].Offset;
          V = O.Inputs[0];
          From = D - 1;
        }
        return std::nullopt;
      };
      // The entry is no anchor, and asking where it leads means asking for
      // every index the table was read with.
      auto isLoadedEntry = [&](NdVar V, int From) {
        for (int G = 0; G < limits::kMaxSliceDepth; ++G) {
          if (!V.isReg() && !V.isTemp())
            return false;
          const int D = reachingDefIdx(BlockOps, From, V);
          if (D < 0)
            return false;
          if (D == LoadIdx)
            return true;
          const LowOp &O = BlockOps[D];
          if ((O.Opcode != NdOp::COPY && O.Opcode != NdOp::INT_ZEXT &&
               O.Opcode != NdOp::INT_SEXT && O.Opcode != NdOp::SUBBYTES) ||
              O.NumInputs < 1)
            return false;
          V = O.Inputs[0];
          From = D - 1;
        }
        return false;
      };
      const std::optional<va_t> I386GOT = Img.linkedI386GlobalOffsetTable();
      for (int W = 0; W < 2; ++W) {
        const NdVar &Input = BlockOps[AddD].Inputs[W];
        if (isLoadedEntry(Input, AddD - 1))
          continue;
        auto Anchor = traceConstAnchor(Input, AddD - 1);
        if (Info.IncompleteGuardDomain)
          return false;
        // Linked i386 PIC code adds each entry to the GOT register it read
        // the table through.  Clang computes that register from the return
        // address its call/pop pushed, which the load-free walk rejects but
        // the base fold above emulated.  branchTargetDependsOnTableLoad
        // proves that the register holds the GOT address on every path.
        if (!Anchor && I386GOT && FoldedTableBase == *I386GOT &&
            Input.isReg() && Input.Offset == BaseReg)
          Anchor = *I386GOT;
        if (!Anchor || *Anchor == TableAddr)
          continue;
        const bool IsCOFFImageBaseRVA =
            !Img.IsRelocatable && Img.isCOFF() && Img.Arch == Arch::X64 &&
            Img.getPointerSize() == 8 && Info.EntrySize == sizeof(uint32_t) &&
            SawZext && !SawSext && !Info.IsSigned && *Anchor == Img.Base &&
            Info.EntryScale == 1;
        const bool IsI386GOTRelative = I386GOT && *Anchor == *I386GOT &&
                                       Info.EntrySize == sizeof(uint32_t) &&
                                       Info.EntryScale == 1;
        if (Img.hasExecutableCodeOwnerAt(*Anchor, ExecutableCodeOwners) ||
            IsCOFFImageBaseRVA || IsI386GOTRelative) {
          Info.setTargetBase(*Anchor);
          Info.EntryScale = 1;
          Info.IsPEImageRelativeRVA = IsCOFFImageBaseRVA;
          break;
        }
      }
    }
  }
  return true;
}

} // namespace neverd
