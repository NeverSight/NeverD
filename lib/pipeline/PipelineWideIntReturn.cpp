//===- PipelineWideIntReturn.cpp - Wide integer return recovery ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Whole-module recovery of register-pair wide-integer returns on 32-bit
/// targets.
///
//===----------------------------------------------------------------------===//

#include "PipelineRegisterCalls.h"
#include "PipelineReturnModelingDetail.h"
#include "PipelineSourceStackAccesses.h"
#include "PipelineWideIntReturnDetail.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/med/ARM/ARMCallObservations.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {

// The falling-through iteration sampled equal high words around the low
// word. Both return registers carry this sample across the return itself.
bool returnsRV32Counter(const LowFunc &F, const TargetRegInfo &TRI) {
  if (F.Blocks.size() != 2)
    return false;
  const LowBlock &Loop = F.Blocks.front(), &Exit = F.Blocks.back();
  if (Loop.StartAddr != F.Entry || Loop.Ops.size() != 5 ||
      Loop.Succs.size() != 2 || !Loop.hasSucc(Loop.Id) ||
      !Loop.hasSucc(Exit.Id) || !Exit.Succs.empty() || Exit.Ops.empty() ||
      Exit.Ops.back().Opcode != NdOp::RETURN ||
      llvm::any_of(Exit.Ops, [&](const LowOp &Op) {
        return Op.Addr != Exit.StartAddr || Op.Output.isReg();
      }))
    return false;

  auto Sample = [&](const LowOp &Op) -> std::optional<riscv::CounterSample> {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
        Op.Inputs[0].Offset >= unsigned(Intrinsic::_Count) ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.Output.isReg() || Op.Output.Size != TRI.PointerSize)
      return std::nullopt;
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    if (Id == Intrinsic::RISCVHPMRead && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst() && Op.Inputs[1].Size == sizeof(uint16_t))
      return riscv::hpmCounter(Op.Inputs[1].Offset, Arch::RISCV32);
    if (Op.NumInputs == 1)
      if (const auto *Read = riscv::counterRead(Id))
        return riscv::CounterSample{static_cast<unsigned>(Read->Kind),
                                    Read->HighHalf};
    return std::nullopt;
  };
  const LowOp &First = Loop.Ops[0], &Low = Loop.Ops[1], &Last = Loop.Ops[2];
  const auto HighRead = Sample(First), LowRead = Sample(Low);
  if (!HighRead || !HighRead->HighHalf || !LowRead || LowRead->HighHalf ||
      HighRead->Index != LowRead->Index || Sample(Last) != HighRead ||
      Low.Output.Offset != TRI.IntReturnReg || First.Output == Last.Output ||
      First.Output == Low.Output || Last.Output == Low.Output ||
      (First.Output.Offset != TRI.IntReturnReg2 &&
       Last.Output.Offset != TRI.IntReturnReg2))
    return false;
  const LowOp &Compare = Loop.Ops[3], &Branch = Loop.Ops[4];
  return Compare.Opcode == NdOp::INT_NOTEQUAL && Compare.NumInputs == 2 &&
         Compare.Output.isTemp() &&
         ((Compare.Inputs[0] == First.Output &&
           Compare.Inputs[1] == Last.Output) ||
          (Compare.Inputs[1] == First.Output &&
           Compare.Inputs[0] == Last.Output)) &&
         Branch.Opcode == NdOp::COND_BR && Branch.NumInputs == 2 &&
         Branch.Inputs[0].isConst() &&
         Branch.Inputs[0].Offset == Loop.StartAddr &&
         Branch.Inputs[1] == Compare.Output;
}

// A direct call followed by an unconditional native store of both result
// words supplies caller-side demand for the result of each of its tail exits.
// Take the stored values from the original instruction, before SSA propagates
// other registers' values into those operands.
void collectStoredPairResults(const LowFunc &Func, const TargetRegInfo &TRI,
                              std::set<va_t> &Targets) {
  for (const LowBlock &Block : Func.Blocks) {
    const auto &Insns = Block.InstructionBoundaries;
    for (size_t I = 1; I < Insns.size(); ++I) {
      const auto &Call = Insns[I - 1], &Store = Insns[I];
      if (Call.Control != LowInstructionControl::Call ||
          Store.Control != LowInstructionControl::None ||
          Store.ControlFlags != LowInstructionControlFlag::None ||
          Store.Address < Call.Address ||
          Store.Address - Call.Address != Call.Size)
        continue;
      const auto CallOps = checkedInstructionOperations(Block, Call);
      if (!CallOps || CallOps->empty())
        continue;
      const LowOp &Transfer = CallOps->back();
      if (Transfer.Opcode != NdOp::CALL || Transfer.NumInputs != 1 ||
          !Transfer.Inputs[0].isConst())
        continue;
      const auto Ops = checkedInstructionOperations(Block, Store);
      if (!Ops)
        continue;
      bool Low = false, High = false;
      for (const LowOp &Op : *Ops) {
        if (Op.Output.isReg() && (Op.Output.Offset == TRI.IntReturnReg ||
                                  Op.Output.Offset == TRI.IntReturnReg2))
          break;
        if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
            !Op.Inputs[1].isReg() || Op.Inputs[1].Size != TRI.PointerSize)
          continue;
        Low |= Op.Inputs[1].Offset == TRI.IntReturnReg;
        High |= Op.Inputs[1].Offset == TRI.IntReturnReg2;
        if (Low && High) {
          Targets.insert(Transfer.Inputs[0].Offset);
          break;
        }
      }
    }
  }
}

struct ARMStubObservations {
  std::set<va_t> Pairs;
  // A high word can be tested before either arm reads the low word.
  std::map<va_t, std::set<std::tuple<va_t, int, va_t>>> HighReads;
  std::map<va_t, va_t> Definitions;

  // A high-word test can precede a branch whose successors read both
  // halves. Only re-convert a still-narrow call at the observed operation
  // when the definition has independently passed the exit proof.
  std::set<va_t> narrowCalls(const MedFunc &Caller,
                             const std::set<va_t> &Proven) const {
    std::set<va_t> Targets;
    const auto Reads = HighReads.find(Caller.Entry);
    if (Reads == HighReads.end())
      return Targets;
    const auto &TRI = getTargetRegInfo(Arch::ARM);
    for (const auto &Block : Caller.Blocks)
      for (const auto &Call : Block.Ops) {
        if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
            !Call.Inputs[0].isConst() || Call.SourceCallHint ||
            Call.Output.Kind != MedVar::Reg ||
            Call.Output.RegOff != TRI.IntReturnReg)
          continue;
        const va_t Target = Call.Inputs[0].ConstVal;
        if (!Reads->second.count({Call.Addr, Call.OriginSeq, Target}))
          continue;
        const auto Own = Definitions.find(Target);
        if (Own != Definitions.end() && Proven.count(Own->second))
          Targets.insert(Target);
      }
    return Targets;
  }
};

bool readsHighAtARMEntry(const LowBlock &Next, InstructionMode Mode,
                         const TargetRegInfo &TRI) {
  va_t Address = Next.StartAddr;
  for (const auto &Insn : Next.InstructionBoundaries) {
    if (Insn.Address != Address || Insn.Mode != Mode ||
        Insn.Control != LowInstructionControl::None ||
        Insn.ControlFlags != LowInstructionControlFlag::None)
      return false;
    const auto Body = checkedInstructionOperations(Next, Insn);
    if (!Body)
      return false;
    for (const auto &Op : *Body) {
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const auto &In = Op.Inputs[I];
        if (In.isReg() && In.Offset == TRI.IntReturnReg2)
          return In.Size == TRI.integerReturnWordBytes();
      }
      if (Op.Output.isReg() && Op.Output.Offset == TRI.IntReturnReg2)
        return false;
    }
    Address += Insn.Size;
  }
  return false;
}

// A check before either read can branch away to an error path. Only the
// physical fallthrough with a unique predecessor inherits the unread r1.
bool readsHighOnARMFallthrough(const LowFunc &F, const LowBlock &Block,
                               const LowInstructionBoundary &Branch,
                               const TargetRegInfo &TRI) {
  using Flag = LowInstructionControlFlag;
  if (Branch.Control != LowInstructionControl::Branch ||
      Branch.ControlFlags != (Flag::Branch | Flag::Conditional) ||
      &Branch != &Block.InstructionBoundaries.back() ||
      Branch.TargetMode != LowInstructionTargetMode::Preserve ||
      !Branch.Immediate || Block.Succs.size() != 2 ||
      !Block.ExceptionalSuccs.empty() || !F.hasCompleteInstructionLift())
    return false;
  const va_t Address = Branch.Address + Branch.Size;
  if (Address <= Branch.Address || Address == *Branch.Immediate)
    return false;
  const auto Ops = checkedInstructionOperations(Block, Branch);
  if (!Ops || Ops->empty())
    return false;
  // CBZ and CBNZ branch to the encoded target and fall through implicitly.
  // A predicated B instead skips the explicit branch on the opposite test.
  const bool Explicit = Ops->back().Opcode == NdOp::BRANCH;
  if (Explicit && (Ops->size() < 2 || Ops->back().NumInputs != 1 ||
                   !Ops->back().Inputs[0].isConst() ||
                   Ops->back().Inputs[0].Offset != *Branch.Immediate))
    return false;
  const LowOp &Test = (*Ops)[Ops->size() - (Explicit ? 2 : 1)];
  if (Test.Opcode != NdOp::COND_BR || Test.NumInputs != 2 ||
      !Test.Inputs[0].isConst() ||
      Test.Inputs[0].Offset != (Explicit ? Address : *Branch.Immediate))
    return false;
  for (const LowOp &Op : *Ops)
    if (Op.Output.isReg() && Op.Output.Offset == TRI.IntReturnReg2)
      return false;
  const LowBlock *Next = nullptr;
  for (int Id : Block.Succs) {
    if (Id < 0 || static_cast<size_t>(Id) >= F.Blocks.size() ||
        F.Blocks[Id].Id != Id || Id == Block.Id)
      return false;
    const auto &Succ = F.Blocks[Id];
    if (Succ.StartAddr == Address && !Next)
      Next = &Succ;
    else if (Succ.StartAddr != *Branch.Immediate)
      return false;
  }
  if (!Next || Next->StartAddr == F.Entry || Next->Preds.size() != 1 ||
      Next->Preds.front() != Block.Id || !Next->ExceptionalPreds.empty())
    return false;
  return readsHighAtARMEntry(*Next, Branch.Mode, TRI);
}

// Require physical reads of both original words to infer a pair. On ARM a
// conditional branch can also leave r1 live on its unique fallthrough edge.
void collectObservedPairs(const LowFunc &F, const TargetRegInfo &TRI,
                          const std::set<va_t> &Candidates,
                          const std::set<va_t> &HighReaders,
                          std::set<va_t> &Pairs,
                          ARMStubObservations *Stubs = nullptr) {
  const auto Word = TRI.integerReturnWordBytes();
  for (const auto &Block : F.Blocks) {
    const LowOp *Site = nullptr;
    va_t Next = 0;
    bool Low = false, High = false;
    for (const auto &Insn : Block.InstructionBoundaries) {
      if (Insn.Control == LowInstructionControl::Call) {
        const LowOp *Previous = Site;
        Site = nullptr;
        const auto Ops = checkedInstructionOperations(Block, Insn);
        if (!Ops || Ops->empty() ||
            hasLowInstructionControlFlag(
                Insn.ControlFlags, LowInstructionControlFlag::Conditional))
          continue;
        const LowOp &Call = Ops->back();
        if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
            !Call.Inputs[0].isConst())
          continue;
        // The second call can take r1 without a move. It only consumes
        // a pair independently proved elsewhere. Its own instruction
        // must leave r1 intact up to the transfer.
        if (Stubs && Previous && !High && Next == Insn.Address &&
            HighReaders.count(Call.Inputs[0].Offset) &&
            llvm::none_of(*Ops, [&](const LowOp &Op) {
              return Op.Output.isReg() && Op.Output.Offset == TRI.IntReturnReg2;
            }))
          Stubs->HighReads[F.Entry].emplace(Previous->Addr, Previous->Seq,
                                            Previous->Inputs[0].Offset);
        if (!Candidates.count(Call.Inputs[0].Offset))
          continue;
        Site = &Call;
        Low = High = false;
        Next = Insn.Address + Insn.Size;
        continue;
      }
      if (!Site)
        continue;
      if (Stubs && !High && Insn.Address == Next &&
          readsHighOnARMFallthrough(F, Block, Insn, TRI)) {
        Stubs->HighReads[F.Entry].emplace(Site->Addr, Site->Seq,
                                          Site->Inputs[0].Offset);
        // A status check can precede both reads. This site still needs
        // r1 when another caller proves the pair, but seeing only r1 at
        // the fallthrough cannot establish a second result word.
        if (Low)
          Pairs.insert(Site->Inputs[0].Offset);
        Site = nullptr;
        continue;
      }
      const auto Ops = checkedInstructionOperations(Block, Insn);
      if (!Ops || Insn.Address != Next ||
          Insn.Control != LowInstructionControl::None ||
          Insn.ControlFlags != LowInstructionControlFlag::None) {
        Site = nullptr;
        continue;
      }
      Next = Insn.Address + Insn.Size;
      for (const auto &Op : *Ops) {
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          const auto &In = Op.Inputs[I];
          if (In.isReg() && In.Size == Word) {
            Low |= In.Offset == TRI.IntReturnReg;
            if (!High && In.Offset == TRI.IntReturnReg2) {
              High = true;
              if (Stubs)
                Stubs->HighReads[F.Entry].emplace(Site->Addr, Site->Seq,
                                                  Site->Inputs[0].Offset);
            }
          }
        }
        if (Low && High) {
          Pairs.insert(Site->Inputs[0].Offset);
          Site = nullptr;
          break;
        }
        if (Op.Output.isReg() &&
            ((!Low && Op.Output.Offset == TRI.IntReturnReg) ||
             (!High && Op.Output.Offset == TRI.IntReturnReg2))) {
          Site = nullptr;
          break;
        }
      }
    }
    // A join cannot prove a result width. Once another caller and the
    // definition prove it, the join's first read still needs the original
    // R1 on the incoming fallthrough edge, before SSA creates its phi.
    if (!Stubs || !Site || High || Block.Succs.size() != 1 ||
        !Block.ExceptionalSuccs.empty() || !F.hasCompleteInstructionLift())
      continue;
    const int Id = Block.Succs.front();
    if (Id < 0 || static_cast<size_t>(Id) >= F.Blocks.size() || Id == Block.Id)
      continue;
    const auto &Join = F.Blocks[Id];
    if (Join.Id == Id && Join.StartAddr != F.Entry && Join.Preds.size() > 1 &&
        llvm::is_contained(Join.Preds, Block.Id) &&
        Join.ExceptionalPreds.empty() && Join.StartAddr == Next &&
        Next > Block.InstructionBoundaries.back().Address &&
        readsHighAtARMEntry(Join, Block.InstructionBoundaries.back().Mode, TRI))
      Stubs->HighReads[F.Entry].emplace(Site->Addr, Site->Seq,
                                        Site->Inputs[0].Offset);
  }
}

bool canInferPair(const MedFunc &F) {
  return !F.SourceTypeHint && !F.SourceParametersBound &&
         F.MultiReturn.empty() && !F.SkippedSSA &&
         (!F.ReturnType || F.ReturnType->Kind == NdTypeKind::Int);
}

// A 68000 caller can consume both words after several JSR/RTS wrappers
// and tail jumps. Walk only those providers reached from a physical pair
// read. Each exit must either compute both words or preserve a local call's
// result intact. A back edge finds an unproved provider and fails closed.
void proveForwardedPairs(const BinaryImage &Img, const TargetRegInfo &TRI,
                         const std::map<va_t, const MedFunc *> &ByEntry,
                         const std::set<va_t> &Roots, std::set<va_t> &Proven) {
  struct Evidence {
    std::set<va_t> Providers;
    bool Valid = false;
  };
  std::map<va_t, Evidence> Checked;
  std::vector<std::pair<va_t, bool>> Work;
  for (va_t Root : Roots)
    Work.emplace_back(Root, false);
  while (!Work.empty()) {
    const auto [Entry, Finish] = Work.back();
    Work.pop_back();
    auto [It, New] = Checked.try_emplace(Entry);
    Evidence &Node = It->second;
    if (Finish) {
      Node.Valid = llvm::all_of(Node.Providers, [&](va_t Target) {
        return Checked.at(Target).Valid;
      });
      continue;
    }
    if (!New)
      continue;
    const auto F = ByEntry.find(Entry);
    if (F == ByEntry.end() || !F->second->CompleteLiftCoverage ||
        !canInferPair(*F->second) || Img.functionHasBytePatch(Entry))
      continue;
    auto Forward = [&](const MedOp &Call) {
      if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
          !Call.Inputs[0].isConst() || Call.SourceCallHint ||
          Call.Output.Kind != MedVar::Reg ||
          Call.Output.RegOff != TRI.IntReturnReg ||
          Call.Output.Size != TRI.integerReturnWordBytes())
        return false;
      Node.Providers.insert(Call.Inputs[0].ConstVal);
      return true;
    };
    if (!returnsRegisterPairI64(*F->second, TRI, Forward, false, Forward))
      continue;
    Work.emplace_back(Entry, true);
    for (va_t Target : Node.Providers)
      Work.emplace_back(Target, false);
  }
  // Demand on a failed wrapper must not widen a provider reached only
  // through that wrapper, even when the provider has a valid pair.
  std::vector<va_t> Pending(Roots.begin(), Roots.end());
  while (!Pending.empty()) {
    va_t Entry = Pending.back();
    Pending.pop_back();
    const auto &Node = Checked.at(Entry);
    if (Node.Valid && Proven.insert(Entry).second)
      Pending.insert(Pending.end(), Node.Providers.begin(),
                     Node.Providers.end());
  }
}

bool isDoubleWordShift(llvm::StringRef Name) {
  return llvm::StringSwitch<bool>(Name)
#define NEVERD_DOUBLE_WORD_RESULT(Name, WordBytes)
#define NEVERD_DOUBLE_WORD_SHIFT(Name, WordBytes) .Case(Name, true)
#include "neverd/libc/CompilerRuntimeDoubleWord.def"
      .Default(false);
}

// Resolve a call-target operand to its absolute VA, folding the COPY / INT_ADD
// / INT_SUB / literal-pool LOAD chain the emitter resolves — so an ARM32
// PC-relative function pointer (`add rT, pc, [litpool]`), which never appears
// as a single constant operand, is still recognized as targeting a known
// function. Returns nullopt for a genuine runtime pointer (loaded from a
// writable slot, an argument, etc.).
std::optional<va_t> resolveCallTargetVA(const MedFunc &MF,
                                        const BinaryImage &Img, const MedVar &V,
                                        int Depth = 0) {
  if (V.isConst())
    return V.ConstVal;
  if (Depth > ::neverd::limits::pipeline::
                  kPipelineWideIntReturnResolveCallTargetVADepthLimit)
    return std::nullopt;

  const MedOp *Def = nullptr;
  for (const auto &Blk : MF.Blocks) {
    for (const auto &Op : Blk.Ops)
      if (Op.Output.Kind == V.Kind && Op.Output.Id == V.Id &&
          Op.Output.SSAVer == V.SSAVer) {
        Def = &Op;
        break;
      }
    if (Def)
      break;
  }
  if (!Def)
    return std::nullopt;

  switch (Def->Opcode) {
  case NdOp::COPY:
    return Def->NumInputs >= 1
               ? resolveCallTargetVA(MF, Img, Def->Inputs[0], Depth + 1)
               : std::nullopt;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (Def->NumInputs < 2)
      return std::nullopt;
    auto A = resolveCallTargetVA(MF, Img, Def->Inputs[0], Depth + 1);
    auto B = resolveCallTargetVA(MF, Img, Def->Inputs[1], Depth + 1);
    if (!A || !B)
      return std::nullopt;
    return Def->Opcode == NdOp::INT_ADD ? *A + *B : *A - *B;
  }
  case NdOp::LOAD: {
    // Literal-pool word: it lives in a read-only segment with relocations
    // already applied, so read it directly (a writable slot is a real pointer).
    if (Def->NumInputs < 1)
      return std::nullopt;
    auto Addr = resolveCallTargetVA(MF, Img, Def->Inputs[0], Depth + 1);
    if (!Addr)
      return std::nullopt;
    const auto *Seg = Img.getSegmentFor(*Addr);
    if (!Seg || Seg->isWritable() || Seg->Data.empty())
      return std::nullopt;
    size_t Off = static_cast<size_t>(*Addr - Seg->VA);
    uint16_t Sz = Def->Output.Size ? Def->Output.Size : 4;
    if (Sz > 8 || !rangeInBounds(Off, Sz, Seg->Data.size()))
      return std::nullopt;
    uint64_t Val = 0;
    for (unsigned I = 0; I < Sz; ++I)
      Val |= uint64_t(Seg->Data[Off + I])
             << (8 * (archLittleEndian(Img.Arch) ? I : Sz - I - 1));
    // The literal holds a signed PC-relative displacement; sign-extend so the
    // subsequent `+ pc` yields the absolute target.
    if (Sz < 8 && (Val & (1ull << (Sz * 8 - 1))))
      Val |= ~uint64_t(0) << (Sz * 8);
    return Val;
  }
  default:
    return std::nullopt;
  }
}

/// The function that an indirect call of \p V enters, if its address is known.
/// The low bit of a pointer to Thumb code is no part of that address.
std::optional<va_t>
resolveCalledEntry(const MedFunc &MF, const BinaryImage &Img, const MedVar &V) {
  const std::optional<va_t> Target = resolveCallTargetVA(MF, Img, V);
  if (!Target)
    return std::nullopt;
  return normalizeCodeAddress(*Target, Img.Arch, Img.Mode);
}

/// Where the function would begin that the constant \p V points to. An odd
/// number points to Thumb code only if it is known to be an address of code.
va_t entryNamedBy(const MedVar &V, const BinaryImage &Img) {
  return V.Provenance == ConstantAddressProvenance::CodeAddress
             ? normalizeCodeAddress(V.ConstVal, Img.Arch, Img.Mode)
             : V.ConstVal;
}

} // anonymous namespace

// A 32-bit target returns a 64-bit integer in a register pair (i386 EDX:EAX,
// ARM32 R1:R0).  modelCallWideIntReturn (LowToMed) already rewrote every call
// whose caller consumes the high half into one producing a 64-bit temp; the
// target of such a call returns i64, so override its (low-half-only) inferred
// return type to match the call site and splice both halves at its RETURN.
void modelWideIntReturns(const BinaryImage &Img, PipelineResult &Result,
                         MedStackProjection StackProjection) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if ((TRI.integerReturnWordBytes() == 4 || isAVR(Img.Arch)) &&
      TRI.IntReturnReg2 != 0) {
    const auto LinuxCalls =
        Img.Arch == Arch::X86 ? x86LinuxCalls(Img) : nullptr;
    ARMStubObservations Stubs;
    // A proved wrapper needs the full result of its provider even when
    // neither word is read between the call and the return.
    std::map<va_t, std::set<va_t>> ForwardedPairs;
    // Keep only calls whose results were already split by the i386
    // register-pair analysis. Later guesses from an adjacent call or loop
    // merge do not establish demand through a PLT entry.
    const bool I386PLT = Img.Arch == Arch::X86 && Img.isELF() &&
                         !Img.IsRelocatable &&
                         !Result.callArgumentSources().empty();
    std::map<va_t, va_t> I386SplitCalls;
    std::set<va_t> WideRetCallees;
    bool HasIndirectWideRet = false;
    for (const auto &MF : Result.MedFuncs)
      for (const auto &Blk : MF.Blocks)
        for (const auto &Op : Blk.Ops) {
          if (Op.Output.Kind != MedVar::Temp ||
              Op.Output.Size != 2 * TRI.integerReturnWordBytes())
            continue;
          if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
              Op.Inputs[0].isConst()) {
            const auto Target = Op.Inputs[0].ConstVal;
            WideRetCallees.insert(Target);
            if (!I386PLT || Op.NumInputs != 1 || Op.SourceCallHint || Op.Dead ||
                !MF.CompleteLiftCoverage ||
                !Img.ImportStubIndices.count(Target) ||
                I386SplitCalls.count(Target) ||
                Img.functionHasBytePatch(MF.Entry) ||
                Img.functionHasBytePatch(Target) ||
                Result.CallUserPrototypes.count(Target))
              continue;
            const auto *Stub = Img.findImportStubAt(Target);
            if (!Stub || Result.CallUserPrototypes.count(Stub->IATAddr) ||
                Img.hasBytePatchIn(Stub->IATAddr, TRI.PointerSize))
              continue;
            if (const auto Own = importOwnRoutine(
                    Img, &Result.callArgumentSources(), Target);
                Own && !Img.functionHasBytePatch(*Own) &&
                !Result.CallUserPrototypes.count(*Own))
              I386SplitCalls.emplace(Target, *Own);
          } else if (Op.Opcode == NdOp::INDIR_CALL)
            HasIndirectWideRet = true;
        }

    // A caller that reads the high register after a direct call, before
    // anything redefines it, uses the callee's high result: the register is
    // caller-saved, so nothing else of the caller's can be there.  It need
    // not read the low half (`(uint32_t)(f() >> 32)`, or a `mov r0, r1`
    // that returns it), which the per-function scan requires.  Nor need the
    // read be visible: arguments are not recovered yet, so a high result
    // passed unchanged into the next call is a parameter that callee reads
    // (ARM's `add64(add64(a, b), c)` keeps it in r1).  Only an in-module
    // callee qualifies, and its body must still return the pair on every
    // path (below): a callee that leaves the register alone, as
    // __aeabi_read_tp leaves r1, fails that.
    std::map<va_t, const MedFunc *> InModule;
    for (const auto &MF : Result.MedFuncs)
      InModule.emplace(MF.Entry, &MF);
    const auto takesHighRegister = [&](va_t Entry) {
      const auto It = InModule.find(Entry);
      return It != InModule.end() &&
             llvm::any_of(It->second->Params, [&](const MedVar &Param) {
               return Param.Kind == MedVar::Param &&
                      Param.RegOff == TRI.IntReturnReg2;
             });
    };
    {
      auto directTarget = [](const MedOp &Op) -> std::optional<va_t> {
        if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
            !Op.Inputs[0].isConst())
          return std::nullopt;
        return Op.Inputs[0].ConstVal;
      };
      // The addresses of a function's instructions that read the high
      // register as the code names it.  Copy propagation leaves MedIR reads
      // of it where the code read another register holding the same value
      // (`mov esi, edx` kept across a call), which are no reads of a later
      // call's result.
      const auto highReadsOf =
          [&](size_t Index) -> std::optional<std::set<va_t>> {
        if (Index >= Result.LowFuncs.size() ||
            Result.LowFuncs[Index].Entry != Result.MedFuncs[Index].Entry)
          return std::nullopt;
        return integerHighWordReads(Result.LowFuncs[Index], TRI);
      };
      for (const auto &[Index, MF] : llvm::enumerate(Result.MedFuncs)) {
        const std::optional<std::set<va_t>> HighReads = highReadsOf(Index);
        for (const auto &Blk : MF.Blocks)
          for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
            const std::optional<va_t> Target = directTarget(Blk.Ops[OI]);
            if (!Target || !InModule.count(*Target) ||
                WideRetCallees.count(*Target))
              continue;
            for (size_t J = OI + 1; J < Blk.Ops.size(); ++J) {
              const MedOp &Next = Blk.Ops[J];
              const bool ReadsHigh = llvm::any_of(
                  llvm::ArrayRef(Next.Inputs.data(), Next.NumInputs),
                  [&](const MedVar &In) {
                    return In.Kind == MedVar::Reg &&
                           In.RegOff == TRI.IntReturnReg2 &&
                           (!HighReads || HighReads->count(Next.Addr));
                  });
              if (Next.Opcode == NdOp::CALL ||
                  Next.Opcode == NdOp::INDIR_CALL) {
                const std::optional<va_t> Following = directTarget(Next);
                if (Following && takesHighRegister(*Following))
                  WideRetCallees.insert(*Target);
                break;
              }
              if (ReadsHigh) {
                WideRetCallees.insert(*Target);
                break;
              }
              if (Next.Opcode == NdOp::RETURN ||
                  (Next.Output.Kind == MedVar::Reg &&
                   Next.Output.RegOff == TRI.IntReturnReg2))
                break;
            }
          }
      }
    }

    // When the indirect target itself folds to a known function (notably an
    // ARM32 PC-relative literal-pool pointer), the widened call site is direct
    // evidence for that callee's register-pair return.  The address-taken scan
    // below cannot see this shape because no operand contains the final target
    // VA as a standalone constant.
    if (HasIndirectWideRet)
      for (const auto &MF : Result.MedFuncs)
        for (const auto &Blk : MF.Blocks)
          for (const auto &Op : Blk.Ops) {
            if (Op.Opcode != NdOp::INDIR_CALL ||
                Op.Output.Kind != MedVar::Temp ||
                Op.Output.Size != 2 * TRI.integerReturnWordBytes() ||
                Op.NumInputs < 1)
              continue;
            auto Tgt = resolveCalledEntry(MF, Img, Op.Inputs[0]);
            if (!Tgt)
              continue;
            for (const auto &Callee : Result.MedFuncs)
              if (Callee.Entry == *Tgt && returnsRegisterPairI64(Callee, TRI)) {
                WideRetCallees.insert(*Tgt);
                break;
              }
          }

    // A register-pair i64 callee reached ONLY through a function pointer
    // never appears as a direct-call target, so the scan above misses it; its
    // RETURN would splice only the low half and drop the high 32 bits the
    // (already widened) indirect call site reads.  When the program has at
    // least one indirect 64-bit-returning call, widen every ADDRESS-TAKEN
    // function whose body materializes the high return register at its
    // RETURN.  A function's address is "taken" when its (non-zero) entry VA
    // appears as a constant operand somewhere other than a direct call's
    // target slot; a bare 0 is a literal, never a code address, and would
    // otherwise collide with the entry function at VA 0.
    // In a linked kernel the selection is not a closed set of callbacks.
    // As for threaded calls below, require a resolved target (above) or
    // independent evidence for each definition. A comparison routine can
    // leave an unrelated operand in EDX on every exit.
    if (HasIndirectWideRet && !LinuxCalls) {
      std::set<va_t> Entries;
      for (const auto &MF : Result.MedFuncs)
        Entries.insert(MF.Entry);
      std::set<va_t> AddressTaken;
      for (const auto &MF : Result.MedFuncs)
        for (const auto &Blk : MF.Blocks)
          for (const auto &Op : Blk.Ops) {
            bool DirectCall = Op.Opcode == NdOp::CALL;
            for (uint8_t I = 0; I < Op.NumInputs; ++I) {
              if (DirectCall && I == 0)
                continue; // the call's own constant target, not a taken addr
              const auto &In = Op.Inputs[I];
              if (!In.isConst() || In.ConstVal == 0)
                continue;
              if (const va_t Entry = entryNamedBy(In, Img);
                  Entries.count(Entry))
                AddressTaken.insert(Entry);
            }
          }
      for (const auto &MF : Result.MedFuncs)
        if (AddressTaken.count(MF.Entry) && returnsRegisterPairI64(MF, TRI))
          WideRetCallees.insert(MF.Entry);
    }

    // A register-pair i64 callee whose result is THREADED as a 64-bit
    // accumulator — `acc = f(acc, ...)` in a loop — is missed by the
    // wide-temp scan: the high half (EDX/R1) is consumed only as the NEXT
    // iteration's call argument, which argument recovery has not run yet, so
    // the straight- line scan saw only the low half read and produced a
    // low-only call.  Both a DIRECT call (the constant target's body is the
    // signal) and an INDIRECT call through a function pointer (no constant
    // target — an address-taken register-pair i64 callee is the plausible
    // target) need the same fix; the gate in both is that the low result is
    // carried to a successor PHI on a loop back-edge, which rejects an i32
    // callee merely leaving scratch in the high register (e.g. an idiv
    // remainder) at its epilogue.
    std::map<va_t, std::set<va_t>> IndirectI64SitesByFunc;
    {
      // Every call asks the same per-function question, and no function
      // changes until the last query below. Index each function once: its
      // blocks by id, and the blocks whose return-register PHIs take each
      // non-constant value (equal exactly when Kind, Id and SSAVer are).
      // Rebuilding the block map and scanning every PHI for each call was
      // quadratic in a 12k-block function.
      struct CarriedResultIndex {
        std::map<int, const MedBlock *> ById;
        std::optional<std::set<va_t>> WithoutPair;
        std::map<std::tuple<int, int, int>, std::set<int>> PhiBlocksByArg;
      };
      std::map<const MedFunc *, CarriedResultIndex> CarriedResultIndexes;
      auto carriedResultIndex = [&](const MedFunc &MF) -> CarriedResultIndex & {
        auto [It, Inserted] = CarriedResultIndexes.try_emplace(&MF);
        if (!Inserted)
          return It->second;
        for (const auto &Block : MF.Blocks) {
          It->second.ById[Block.Id] = &Block;
          for (const auto &Phi : Block.Phis) {
            if (Phi.Output.Kind != MedVar::Reg ||
                Phi.Output.RegOff != TRI.IntReturnReg)
              continue;
            for (const auto &A : Phi.Args)
              if (!A.second.isConst())
                It->second
                    .PhiBlocksByArg[{static_cast<int>(A.second.Kind),
                                     A.second.Id, A.second.SSAVer}]
                    .insert(Block.Id);
          }
        }
        return It->second;
      };
      // A function takes the high word where it reads that register, or hands
      // it on untouched to one that does.
      std::optional<std::set<va_t>> HighTakers;
      const auto takesHighWord = [&](va_t Entry) {
        if (!HighTakers) {
          HighTakers.emplace();
          std::vector<va_t> Work;
          std::map<va_t, std::vector<va_t>> HandedBy;
          for (const auto &[Index, F] : llvm::enumerate(Result.MedFuncs))
            if (takesHighRegister(F.Entry))
              Work.push_back(F.Entry);
            else if (Index < Result.LowFuncs.size() &&
                     Result.LowFuncs[Index].Entry == F.Entry)
              for (va_t Callee :
                   callsHandedHighWord(Img.Arch, Result.LowFuncs[Index]))
                HandedBy[Callee].push_back(F.Entry);
          while (!Work.empty()) {
            const va_t Taker = Work.back();
            Work.pop_back();
            if (HighTakers->insert(Taker).second)
              if (const auto It = HandedBy.find(Taker); It != HandedBy.end())
                Work.insert(Work.end(), It->second.begin(), It->second.end());
          }
        }
        return HighTakers->count(Entry) != 0;
      };
      auto lowResultLoopCarried = [&](size_t FunctionIndex, const MedFunc &MF,
                                      const MedBlock &B,
                                      const MedOp &Call) -> bool {
        if (Call.Output.Kind != MedVar::Reg ||
            Call.Output.RegOff != TRI.IntReturnReg)
          return false;

        CarriedResultIndex &Index = carriedResultIndex(MF);
        const auto PhiBlocks =
            Index.PhiBlocksByArg.find({static_cast<int>(Call.Output.Kind),
                                       Call.Output.Id, Call.Output.SSAVer});
        if (PhiBlocks == Index.PhiBlocksByArg.end())
          return false;
        if (FunctionIndex < Result.LowFuncs.size()) {
          if (!Index.WithoutPair) {
            std::map<va_t, const MedVar *> Pointers;
            for (const MedBlock &Block : MF.Blocks)
              for (const MedOp &Op : Block.Ops)
                if (Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs)
                  Pointers.emplace(Op.Addr, &Op.Inputs[0]);
            Index.WithoutPair = callsWithoutPairResult(
                Img.Arch, Result.LowFuncs[FunctionIndex], MF,
                [&](const LowOp &Op) -> std::optional<bool> {
                  if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                      Op.Inputs[0].isConst())
                    return takesHighWord(Op.Inputs[0].Offset);
                  const auto It = Pointers.find(Op.Addr);
                  if (It != Pointers.end())
                    if (auto Entry = resolveCalledEntry(MF, Img, *It->second))
                      return takesHighWord(*Entry);
                  // Only a kernel's convention passes an argument in EDX.
                  if (Img.Arch == Arch::X86 && !LinuxCalls)
                    return false;
                  return std::nullopt;
                });
          }
          if (Index.WithoutPair->count(Call.Addr))
            return false;
        }

        // A loop header need not be an immediate successor of the call block:
        // size-oriented ARM code commonly branches through a separate latch.
        // Conversely, an ordinary post-call merge can have the same register
        // PHI shape without being a loop.  Collect every block that can reach
        // the call by walking predecessor edges once, then require the exact
        // call result as an incoming value of a PHI in that set.  This accepts
        // transparent latches while rejecting return-only joins.
        std::set<int> CanReachCall;
        std::vector<int> Work{B.Id};
        while (!Work.empty()) {
          int Id = Work.back();
          Work.pop_back();
          if (!CanReachCall.insert(Id).second)
            continue;
          auto It = Index.ById.find(Id);
          if (It == Index.ById.end())
            continue;
          Work.insert(Work.end(), It->second->Preds.begin(),
                      It->second->Preds.end());
        }

        for (int PhiBlock : PhiBlocks->second)
          if (CanReachCall.count(PhiBlock))
            return true;
        return false;
      };

      // Direct threaded calls: the callee is the constant target.
      std::set<va_t> ThreadedTargets;
      for (const auto &[Index, MF] : llvm::enumerate(Result.MedFuncs))
        for (const auto &Blk : MF.Blocks)
          for (const auto &Op : Blk.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
                Op.Inputs[0].isConst() &&
                lowResultLoopCarried(Index, MF, Blk, Op))
              ThreadedTargets.insert(Op.Inputs[0].ConstVal);
      if (!ThreadedTargets.empty())
        for (const auto &MF : Result.MedFuncs)
          if (ThreadedTargets.count(MF.Entry) &&
              returnsRegisterPairI64(MF, TRI))
            WideRetCallees.insert(MF.Entry);

      // Indirect threaded calls: no constant target, so require an address-
      // taken function returning the register pair as the plausible callee.
      // An address is "taken" when its non-zero entry VA appears as a
      // constant operand outside a direct call's target slot (a bare 0 is a
      // literal).
      bool HasThreadedIndirect = false;
      for (const auto &[Index, MF] : llvm::enumerate(Result.MedFuncs))
        for (const auto &Blk : MF.Blocks)
          for (const auto &Op : Blk.Ops)
            if (Op.Opcode == NdOp::INDIR_CALL &&
                lowResultLoopCarried(Index, MF, Blk, Op))
              HasThreadedIndirect = true;
      if (HasThreadedIndirect) {
        std::map<va_t, const MedFunc *> ByEntry;
        for (const auto &MF : Result.MedFuncs)
          ByEntry[MF.Entry] = &MF;
        auto returnsI64 = [&](va_t VA) -> bool {
          auto It = ByEntry.find(VA);
          return It != ByEntry.end() &&
                 returnsRegisterPairI64(*It->second, TRI);
        };

        // x86/i386 fold a function pointer to a constant operand, so an i64
        // callee whose address is taken (its non-zero entry VA appears as a
        // constant outside a direct call's target slot) is the plausible
        // indirect target when the actual target cannot be resolved.
        // A vmlinux batch contains unrelated callback tables. Seeing the
        // address of a wide function elsewhere cannot widen a different
        // slot (e.g. a boolean vcpu_is_preempted call in a loop). Kernel
        // slots require a resolved target or their own carrier contract.
        bool HasAddrTakenI64 = false;
        if (!LinuxCalls)
          for (const auto &MF : Result.MedFuncs)
            for (const auto &Blk : MF.Blocks)
              for (const auto &Op : Blk.Ops) {
                bool DirectCall = Op.Opcode == NdOp::CALL;
                for (uint8_t I = 0; I < Op.NumInputs; ++I) {
                  if (DirectCall && I == 0)
                    continue;
                  const auto &In = Op.Inputs[I];
                  if (!In.isConst() || In.ConstVal == 0)
                    continue;
                  if (const va_t Entry = entryNamedBy(In, Img);
                      returnsI64(Entry)) {
                    WideRetCallees.insert(Entry);
                    HasAddrTakenI64 = true;
                  }
                }
              }

        // Flag each threaded INDIR_CALL site.  Resolve its actual target VA
        // first (folds an ARM32 PC-relative literal-pool pointer that never
        // appears as a constant operand); fall back to the address-taken i64
        // callee when the target is an opaque runtime pointer.
        for (const auto &[Index, MF] : llvm::enumerate(Result.MedFuncs))
          for (const auto &Blk : MF.Blocks)
            for (const auto &Op : Blk.Ops) {
              if (Op.Opcode != NdOp::INDIR_CALL ||
                  !lowResultLoopCarried(Index, MF, Blk, Op) || Op.NumInputs < 1)
                continue;
              std::optional<va_t> Tgt =
                  resolveCalledEntry(MF, Img, Op.Inputs[0]);
              bool TargetI64 = Tgt && returnsI64(*Tgt);
              if (TargetI64)
                WideRetCallees.insert(*Tgt);
              if (TargetI64 || HasAddrTakenI64)
                IndirectI64SitesByFunc[MF.Entry].insert(Op.Addr);
            }
      }
    }

    // Caller liveness proposes a pair; it cannot supply a missing high word
    // on a callee's independent return path. Authenticate every return before
    // propagating the contract through tail calls. Grow from computed results
    // so a cycle of unproved forwarders cannot justify itself.
    {
      std::map<va_t, const MedFunc *> ByEntry;
      std::set<va_t> Proven;
      std::set<va_t> Shifts;
      for (const auto &[Index, MF] : llvm::enumerate(Result.MedFuncs)) {
        ByEntry[MF.Entry] = &MF;
        const auto Name = cNameOfSymbol(MF.Name, Img.Format, Img.Arch);
        if (libc::returnsDoubleWord(Name, TRI.integerReturnWordBytes())) {
          WideRetCallees.insert(MF.Entry);
          if ((isRISCV(Img.Arch) || isPowerPC(Img.Arch) || isSPARC(Img.Arch) ||
               isXtensa(Img.Arch)) &&
              isDoubleWordShift(Name))
            Shifts.insert(MF.Entry);
        } else if (isRISCV(Img.Arch) || isPowerPC(Img.Arch) ||
                   isSPARC(Img.Arch) || isXtensa(Img.Arch)) {
          const auto Order = archLittleEndian(Img.Arch)
                                 ? llvm::endianness::little
                                 : llvm::endianness::big;
          if ((!WideRetCallees.count(MF.Entry) &&
               returnsDoubleWordSum(MF, TRI)) ||
              (Index < Result.LowFuncs.size() &&
               Result.LowFuncs[Index].Entry == MF.Entry &&
               ((isRISCV32(Img.Arch) && !MF.SourceTypeHint &&
                 !MF.SourceParametersBound && MF.MultiReturn.empty() &&
                 returnsRV32Counter(Result.LowFuncs[Index], TRI)) ||
                returnsDoubleWordShift(Result.LowFuncs[Index], MF, TRI,
                                       Order))))
            Proven.insert(MF.Entry);
        }
      }
      // The caller names the stub, which may have its own lifted body.
      // Ask the linked definition to prove both words at every return.
      std::erase_if(I386SplitCalls, [&](const auto &Binding) {
        const auto It = ByEntry.find(Binding.second);
        return It == ByEntry.end() || !It->second->CompleteLiftCoverage ||
               !canInferPair(*It->second);
      });
      for (const auto &[Stub, Entry] : I386SplitCalls)
        WideRetCallees.insert(Entry);
      // A selected i386 definition may have no caller to observe EDX.
      // A checked helper ABI or an exact C definition supplies the demand,
      // not the high word: every exit must still prove that word below.
      // Linux register arguments are already attached here. They follow
      // the direct target and say nothing about the width of EDX:EAX.
      auto NarrowProvider = [&](const MedOp &Call) {
        return Call.Opcode == NdOp::CALL && Call.NumInputs >= 1 &&
               Call.Inputs[0].isConst() && !Call.SourceCallHint &&
               Call.Output.Kind == MedVar::Reg &&
               Call.Output.RegOff == TRI.IntReturnReg &&
               Call.Output.Size == TRI.integerReturnWordBytes();
      };
      std::set<va_t> DeclaredPairs, ExternalPairs;
      if (LinuxCalls && StackProjection == MedStackProjection::Source) {
        const bool Embedded = Img.hasSection(".debug_aranges");
        auto Omitted = [&](va_t Target) {
          return !ByEntry.contains(Target) &&
                 !Result.CallUserPrototypes.count(Target);
        };
        auto FixedNullaryPair = [&](va_t Target) {
          const auto It = LinuxCalls->Direct.find(Target);
          return It != LinuxCalls->Direct.end() &&
                 LinuxCalls->Pairs.contains(Target) &&
                 It->second.Arguments.Parameters.empty() &&
                 It->second.Result == TRI.IntReturnReg;
        };
        // A selected slot has no C definition. Require its own lift to
        // carry the fixed provider's pair on the tagged tail transfer.
        // The all-exit proof still has to find the high word below.
        auto FixedSlot = [&](const MedFunc &F) {
          if (F.Blocks.size() != 1 || LinuxCalls->Direct.contains(F.Entry))
            return false;
          const auto Initial = x86LinuxStaticCallTarget(Img, F.Entry);
          if (!Initial || !Omitted(*Initial) || !FixedNullaryPair(*Initial))
            return false;
          return llvm::any_of(F.Blocks.front().Ops, [&](const MedOp &Op) {
            return Op.Addr == F.Entry && Op.Opcode == NdOp::CALL &&
                   Op.IsTailCall && !Op.SourceCallHint && Op.NumInputs == 1 &&
                   Op.Inputs[0].isConst() &&
                   Op.Inputs[0].ConstVal == *Initial &&
                   Op.Output.Size == 2 * TRI.integerReturnWordBytes();
          });
        };
        std::vector<va_t> Candidates;
        for (const auto &[Entry, F] : ByEntry) {
          if (!F->CompleteLiftCoverage || !canInferPair(*F) ||
              Result.CallUserPrototypes.count(Entry))
            continue;
          // A known scalar pair need not have a fixed parameter list.
          // It supplies demand only; every exit still needs a producer.
          if (LinuxCalls->Pairs.contains(Entry) || FixedSlot(*F))
            DeclaredPairs.insert(Entry);
          else if (Embedded)
            Candidates.push_back(Entry);
        }
        for (va_t Entry : DWARFDebugContext::embeddedIntegerDefinitions(
                 Img, Candidates, 2 * TRI.integerReturnWordBytes(),
                 /*IncludeConstantCopies=*/true))
          DeclaredPairs.insert(Entry);
        WideRetCallees.insert(DeclaredPairs.begin(), DeclaredPairs.end());

        // A guard between call and ret can leave EDX:EAX intact. For
        // declared pair wrappers only, batch the missing provider lookups.
        // Never substitute DWARF for a selected body's exit proof.
        if (!DeclaredPairs.empty()) {
          Candidates.clear();
          std::vector<std::pair<va_t, va_t>> StaticCalls;
          for (va_t Entry : DeclaredPairs)
            for (const auto &Block : ByEntry.at(Entry)->Blocks)
              for (const auto &Op : Block.Ops) {
                if (!NarrowProvider(Op))
                  continue;
                const va_t Target = Op.Inputs[0].ConstVal;
                if (!Omitted(Target) || LinuxCalls->Direct.contains(Target))
                  continue;
                if (Embedded)
                  Candidates.push_back(Target);
                // A static-call slot has no C definition. Its initial
                // implementation can corroborate a declared wrapper's
                // result width. Keep calling the patchable slot itself.
                if (Op.NumInputs != 1)
                  continue;
                if (auto Initial = x86LinuxStaticCallTarget(Img, Target);
                    Initial && Omitted(*Initial)) {
                  StaticCalls.emplace_back(Target, *Initial);
                  if (Embedded && !LinuxCalls->Direct.contains(*Initial))
                    Candidates.push_back(*Initial);
                }
              }
          llvm::sort(Candidates);
          Candidates.erase(std::unique(Candidates.begin(), Candidates.end()),
                           Candidates.end());
          for (va_t Target : DWARFDebugContext::embeddedIntegerDefinitions(
                   Img, Candidates, 2 * TRI.integerReturnWordBytes()))
            ExternalPairs.insert(Target);
          // Never let one newly accepted slot vouch for another slot.
          std::erase_if(StaticCalls, [&](const auto &Call) {
            // A fixed nullary clock ABI already describes the initial
            // provider. Do not look past an incompatible fixed contract.
            if (LinuxCalls->Direct.contains(Call.second))
              return !FixedNullaryPair(Call.second);
            return !ExternalPairs.contains(Call.second);
          });
          for (const auto &Call : StaticCalls)
            ExternalPairs.insert(Call.first);
        }
      }
      // Linux bpf_func_proto.func is a u64-returning callback. An isolated
      // definition can have no ordinary caller to observe EDX. Require the
      // matching linked descriptor and its actual first field, then leave
      // the all-exit proof below in charge of accepting the pair.
      if (LinuxCalls && StackProjection == MedStackProjection::Source &&
          llvm::any_of(Result.MedFuncs, [](const MedFunc &F) {
            return llvm::StringRef(F.Name).starts_with("bpf_");
          })) {
        for (const auto &S : Img.Symbols) {
          if (S.IsFunc || S.IsSection || S.IsBoundaryGuess ||
              S.Origin != NameOrigin::Stated || S.Size <= TRI.PointerSize)
            continue;
          llvm::StringRef Name(S.Name);
          if (!Name.starts_with("bpf_") || !Name.consume_back("_proto") ||
              !Img.isDataAddress(S.Addr) ||
              Img.hasBytePatchIn(S.Addr, TRI.PointerSize))
            continue;
          const auto *Slot = Img.readVA(S.Addr, TRI.PointerSize);
          if (!Slot)
            continue;
          const auto It = ByEntry.find(llvm::support::endian::read32le(Slot));
          if (It == ByEntry.end())
            continue;
          const auto &F = *It->second;
          if (F.Name == Name && F.CompleteLiftCoverage && canInferPair(F) &&
              !Img.functionHasBytePatch(F.Entry))
            WideRetCallees.insert(F.Entry);
        }
      }
      std::set<va_t> StoredPairTargets, ObservedPairTargets;
      if (Img.Arch == Arch::M68K && !WideRetCallees.empty()) {
        for (const LowFunc &LF : Result.LowFuncs)
          if (LF.hasCompleteInstructionLift() &&
              !Img.functionHasBytePatch(LF.Entry))
            collectObservedPairs(LF, TRI, WideRetCallees, {},
                                 ObservedPairTargets);
        proveForwardedPairs(Img, TRI, ByEntry, ObservedPairTargets, Proven);
      }
      if (Img.Arch == Arch::ARM)
        for (const LowFunc &LF : Result.LowFuncs)
          collectStoredPairResults(LF, TRI, StoredPairTargets);
      // Only a physical read of both words can transfer demand through a
      // local PLT binding. A loop merge or a following call's implicit
      // arguments alone are ambiguous at a stub. Keep the actual targets
      // and the caller's existing split results intact.
      if (Img.Arch == Arch::ARM && Img.isELF() && !Img.IsRelocatable &&
          !Result.callArgumentSources().empty() && !WideRetCallees.empty()) {
        // A split read may leave the stub narrow even when the local
        // definition already has independent pair demand.
        std::set<va_t> Candidates;
        for (va_t Target : llvm::make_first_range(Img.ImportStubIndices)) {
          if (ByEntry.count(Target) || Img.functionHasBytePatch(Target) ||
              Result.CallUserPrototypes.count(Target))
            continue;
          const auto Own =
              importOwnRoutine(Img, &Result.callArgumentSources(), Target);
          if (Own &&
              (WideRetCallees.count(Target) || WideRetCallees.count(*Own)))
            Candidates.insert(Target);
        }
        if (!Candidates.empty()) {
          std::set<va_t> HighReaders;
          for (const auto &F : Result.LowFuncs) {
            if (F.Blocks.empty() || F.Blocks.front().StartAddr != F.Entry ||
                F.Blocks.front().InstructionBoundaries.empty() ||
                !F.hasCompleteInstructionLift() ||
                Img.functionHasBytePatch(F.Entry))
              continue;
            const LowBlock &Entry = F.Blocks.front();
            if (readsHighAtARMEntry(
                    Entry, Entry.InstructionBoundaries.front().Mode, TRI))
              HighReaders.insert(F.Entry);
          }
          for (const auto &F : Result.LowFuncs)
            collectObservedPairs(F, TRI, Candidates, HighReaders, Stubs.Pairs,
                                 &Stubs);
        }
        for (va_t Target : Stubs.Pairs) {
          const auto Own =
              importOwnRoutine(Img, &Result.callArgumentSources(), Target);
          if (!Own || Img.functionHasBytePatch(Target))
            continue;
          const auto It = ByEntry.find(*Own);
          if (It == ByEntry.end() || !canInferPair(*It->second))
            continue;
          Stubs.Definitions.emplace(Target, *Own);
          ObservedPairTargets.insert(*Own);
          WideRetCallees.insert(*Own);
          if (StoredPairTargets.count(Target))
            StoredPairTargets.insert(*Own);
        }
      }
      for (va_t Entry : WideRetCallees)
        if (!ByEntry.count(Entry))
          Proven.insert(Entry);
      std::map<va_t, bool> IndependentPairEvidence;
      bool Changed;
      do {
        Changed = false;
        for (va_t Entry : WideRetCallees) {
          if (Proven.count(Entry))
            continue;
          const MedFunc &Callee = *ByEntry.at(Entry);
          const bool StoredPair =
              StoredPairTargets.count(Entry) && canInferPair(Callee);
          std::set<va_t> TailTargets;
          auto TailReturnsPair = [&](const MedOp &Call) {
            if (Call.NumInputs != 1 || !Call.Inputs[0].isConst())
              return false;
            if (Call.Opcode == NdOp::CALL) {
              const va_t Target = Call.Inputs[0].ConstVal;
              if (Proven.count(Target))
                return true;
              const auto It = ByEntry.find(Target);
              if (StoredPair && It != ByEntry.end()) {
                auto [Evidence, Inserted] =
                    IndependentPairEvidence.try_emplace(Target, false);
                if (Inserted) {
                  const MedFunc &F = *It->second;
                  Evidence->second =
                      canInferPair(F) && returnsRegisterPairI64(F, TRI);
                }
                if (Evidence->second) {
                  TailTargets.insert(Target);
                  return true;
                }
              }
            }
            const Import *Import = Img.findImportAt(Call.Inputs[0].ConstVal);
            // An opaque import's caller reading EDX/R1 cannot override the
            // import's ABI. Only a declared double-word runtime is evidence.
            return Import &&
                   libc::returnsDoubleWord(
                       cNameOfSymbol(Import->Name, Img.Format, Img.Arch),
                       TRI.PointerSize);
          };
          // A wrapper may check an out-parameter or its stack guard
          // without changing the returned pair. Require a physical reader
          // of both words and an independently proved provider.
          std::set<va_t> Forwarded, Indirect;
          auto ForwardsPair = [&](const MedOp &Call) {
            if (Call.Opcode == NdOp::INDIR_CALL) {
              if (!DeclaredPairs.contains(Entry) ||
                  resolveCalledEntry(Callee, Img, Call.Inputs[0]))
                return false;
              Indirect.insert(Call.Addr);
              return true;
            }
            if (!NarrowProvider(Call))
              return false;
            const va_t Target = Call.Inputs[0].ConstVal;
            if (DeclaredPairs.count(Entry)) {
              if (!ExternalPairs.count(Target) &&
                  !(DeclaredPairs.count(Target) && Proven.count(Target)))
                return false;
              Forwarded.insert(Target);
              return true;
            }
            if (Img.Arch != Arch::ARM || Call.NumInputs != 1 ||
                (!StoredPair && !ObservedPairTargets.count(Entry)))
              return false;
            const auto It = Stubs.Definitions.find(Target);
            if (It == Stubs.Definitions.end() || !Proven.count(It->second))
              return false;
            Forwarded.insert(It->first);
            return true;
          };
          if (!returnsRegisterPairI64(Callee, TRI, TailReturnsPair,
                                      Shifts.count(Entry), ForwardsPair,
                                      DeclaredPairs.contains(Entry)))
            continue;
          // A rejected exit also invalidates demand on its siblings. Publish
          // the independently authenticated targets only with the whole parent.
          if (!Forwarded.empty())
            ForwardedPairs.emplace(Entry, std::move(Forwarded));
          if (!Indirect.empty())
            IndirectI64SitesByFunc[Entry].merge(Indirect);
          Proven.insert(TailTargets.begin(), TailTargets.end());
          Proven.insert(Entry);
          Changed = true;
          for (const MedBlock &Block : Callee.Blocks)
            for (const MedOp &Call : Block.Ops)
              if (Call.Opcode == NdOp::INDIR_CALL && TailReturnsPair(Call))
                IndirectI64SitesByFunc[Entry].insert(Call.Addr);
        }
      } while (Changed);
      WideRetCallees = std::move(Proven);
    }

    // An exact intra-module callee already inferred as a scalar floating-point
    // return cannot also be an integer register-pair return.  Caller-side
    // EAX/EDX (or R0/R1) liveness is ambiguous across a following call and may
    // otherwise manufacture a false wide-return candidate for a genuine
    // XMM0/D0 result.
    for (const auto &MF : Result.MedFuncs)
      if (MF.ReturnType && MF.ReturnType->Kind == NdTypeKind::Float &&
          MF.MultiReturn.empty())
        WideRetCallees.erase(MF.Entry);

    // Once any call proves that an indirectly reached callee returns i64,
    // apply that signature to every resolvable call of the same callee.  In a
    // back-to-back `acc = fp(fp(acc))` chain only the final call reaches the
    // loop PHI; the first result is consumed solely as the next call's
    // argument, which is still implicit in the register file at this stage.
    // Re-converting both sites pre-SSA is what carries both return halves into
    // that argument.
    if (!WideRetCallees.empty())
      for (const auto &MF : Result.MedFuncs)
        for (const auto &Blk : MF.Blocks)
          for (const auto &Op : Blk.Ops) {
            if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs < 1)
              continue;
            auto Tgt = resolveCalledEntry(MF, Img, Op.Inputs[0]);
            if (Tgt && WideRetCallees.count(*Tgt))
              IndirectI64SitesByFunc[MF.Entry].insert(Op.Addr);
          }

    if (!WideRetCallees.empty())
      for (auto &MF : Result.MedFuncs)
        if (WideRetCallees.count(MF.Entry))
          MF.ReturnType = NdType::makeInt(2 * TRI.integerReturnWordBytes());

    // Conversely, a call whose callee is now known to return i64 but whose
    // high half is consumed only as the *next* call's argument escapes the
    // per-function heuristic (call arguments are not recovered until below,
    // so the high register has no visible reader at low->med time).  Remodel
    // those call sites here, where callee return-type inference is the
    // reliable signal, so the high 32 bits reach the next call instead of
    // resolving to a stale pre-call value (acc = f(acc, ...) i64 threading).
    std::set<va_t> I64RetCallees;
    for (const auto &[Stub, Entry] : I386SplitCalls)
      if (WideRetCallees.count(Entry))
        I64RetCallees.insert(Stub);
    // A caller of a checked forwarder has read both returned words.
    // Keep the same pair when another caller passes it straight
    // on, without introducing any demand on an unobserved stub.
    for (const auto &[Target, Own] : Stubs.Definitions)
      if (ForwardedPairs.count(Own) && WideRetCallees.count(Own))
        I64RetCallees.insert(Target);
    for (const auto &MF : Result.MedFuncs)
      if (MF.ReturnType && MF.ReturnType->Kind == NdTypeKind::Int &&
          MF.ReturnType->Size == 2 * TRI.integerReturnWordBytes())
        I64RetCallees.insert(MF.Entry);
    // An imported base PCS double or an Arm runtime helper can feed
    // the next call without an explicit read of either word. Keep local
    // definitions subject to the return proof above, even behind a stub.
    if (Img.Arch == Arch::ARM) {
      const auto &Sources = Result.callArgumentSources();
      const auto *Convention =
          callArgumentConvention(Img.Arch, Img.abiFormat());
      const bool CoreFloats = Convention &&
                              Convention->ExternalFloatsInCoreRegisters &&
                              Convention->ExternalFloatsInCoreRegisters(Img);
      const auto LibC = libc::libcVariantOf(Img);
      for (va_t Target : llvm::make_first_range(Img.ImportStubIndices)) {
        const Import *Stub = Img.findImportStubAt(Target);
        if (!Stub)
          continue;
        const auto Name = cNameOfSymbol(Stub->Name, Img.Format, Img.Arch);
        const bool Helper =
            Name.starts_with("__aeabi_") &&
            libc::returnsDoubleWord(Name, TRI.integerReturnWordBytes());
        if (Img.functionHasBytePatch(Target))
          continue;
        if (!Helper) {
          if (!CoreFloats || Result.CallUserPrototypes.count(Target) ||
              Result.CallUserPrototypes.count(Stub->IATAddr))
            continue;
          const auto Arity = libc::libcArity(Name, LibC, TRI.PointerSize);
          if (!Arity || libc::floatReturnBytes(*Arity) != sizeof(double))
            continue;
        }
        const auto Source = Sources.find(Stub->IATAddr);
        if (Source == Sources.end() || Source->second == Stub->IATAddr)
          I64RetCallees.insert(Target);
      }
    }
    if (!I64RetCallees.empty()) {
      // Re-lift every DIRECT caller of an i64 callee from LowIR with the
      // i64-callee set known, so the call is modeled as defining the EDX:EAX
      // / R1:R0 pair BEFORE buildSsa.  SSA construction then creates the
      // loop- carried high-half PHI a post-SSA patch cannot — the threaded
      // i64 accumulator `acc = f(acc, ...)` carries BOTH halves around the
      // loop and the high 32 bits reach the next call rather than a stale
      // pre-call value.
      std::map<va_t, int> CalleePop;
      for (const auto &LF : Result.LowFuncs)
        if (LF.CalleePopBytes > 0)
          CalleePop[LF.Entry] = LF.CalleePopBytes;
      for (const auto &[Address, Bytes] : Result.CallEntryStackPops)
        CalleePop.try_emplace(Address, Bytes);

      // Stack-probe slot set for the i64-caller re-conversion (mirrors
      // buildMedIR): keep the prologue chkstk call from killing the live-in
      // argument registers.  Mach-O only -> empty/no-op elsewhere.
      std::set<va_t> StackProbeSlots;
      for (const auto &[SlotVA, SymName] : Img.ImportPtrSlots) {
        if (isDarwinStackProbeName(SymName))
          StackProbeSlots.insert(SlotVA);
      }

      const auto CallReturns = StackProjection == MedStackProjection::Source
                                   ? sourceCallReturnRanges(Img, Result)
                                   : MedCallReturnRanges{};
      for (size_t I = 0; I < Result.MedFuncs.size(); ++I) {
        auto Extra = Stubs.narrowCalls(Result.MedFuncs[I], WideRetCallees);
        if (const auto It = ForwardedPairs.find(Result.MedFuncs[I].Entry);
            It != ForwardedPairs.end())
          Extra.merge(It->second);
        std::erase_if(Extra,
                      [&](va_t Target) { return I64RetCallees.count(Target); });
        bool CallsI64 = false;
        for (const auto &Blk : Result.MedFuncs[I].Blocks) {
          for (const auto &Op : Blk.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
                Op.Inputs[0].isConst() &&
                I64RetCallees.count(Op.Inputs[0].ConstVal)) {
              CallsI64 = true;
              break;
            }
          if (CallsI64)
            break;
        }
        // A caller threading an i64 accumulator through an INDIRECT call also
        // needs re-lifting so the flagged INDIR_CALL sites are modeled pre-SSA.
        auto IndIt = IndirectI64SitesByFunc.find(Result.MedFuncs[I].Entry);
        bool HasIndI64 = IndIt != IndirectI64SitesByFunc.end();
        if (!CallsI64 && !HasIndI64 && Extra.empty())
          continue;
        // Re-conversion re-infers this function's own return type from
        // scratch, so a function that is ITSELF an i64 callee must have its
        // widening restored afterwards.
        bool SelfWide = WideRetCallees.count(Result.MedFuncs[I].Entry) != 0;
        LowToMedConverter Reconv;
        Reconv.setBinaryImage(&Img);
        Reconv.setX86LinuxCalls(LinuxCalls);
        // Keep the original source view of guarded MIPS divisions and of
        // the Linux exchange mask, byte lanes and call entry ABI.
        if (LinuxCalls || isMIPS(Img.Arch))
          Reconv.setSourceReturnProjectionEnabled(StackProjection ==
                                                  MedStackProjection::Source);
        if (LinuxCalls)
          Reconv.setUserPrototypeCallees(&Result.CallUserPrototypes.get());
        Reconv.setCalleePopMap(&CalleePop);
        // SharedValue 字段经 .get() 取内部容器地址传递。
        Reconv.setCallMayWriteGPRs(&Result.CallMayWriteGPRs.get());
        Reconv.setCallExitConstants(&Result.CallExitConstants.get());
        Reconv.setCallEntryReadGPRs(&Result.CallEntryReadGPRs.get());
        Reconv.setCallUnreadGPRs(&Result.CallUnreadGPRs.get());
        Reconv.setCallArgumentSources(&Result.CallArgumentSources.get());
        Reconv.setCallEntryStackArgs(&Result.CallEntryStackArgs.get());
        Reconv.setCallEntryStackSlots(&Result.CallEntryStackSlots);
        Reconv.setCallEntryArgumentCounts(&Result.CallEntryArgumentCounts);
        Reconv.setCallEntryIntegerArguments(
            &Result.CallEntryIntegerArguments.get());
        Reconv.setCallEntryFloatingArguments(
            &Result.CallEntryFloatingArguments.get());
        Reconv.setCallDispatchThunks(&Result.CallDispatchThunks.get());
        Reconv.setCallArgumentForwarders(&Result.CallArgumentForwarders.get());
        Reconv.setCallVariadicFrom(&Result.CallVariadicFrom.get());
        Reconv.setHandlerArguments(&Result.HandlerArguments.get());
        Reconv.setCallEntryVariadicArguments(
            &Result.CallEntryVariadicArguments.get());
        Reconv.setFormattedCalls(&Result.FormattedCalls);
        Reconv.setStackProbeSlots(&StackProbeSlots);
        Reconv.setI64Callees(&I64RetCallees);
        if (HasIndI64)
          Reconv.setI64IndirectSites(&IndIt->second);
        // MedFuncs[I] is the first conversion of the same LowFunc.
        Reconv.setRegistrationFrameFacts(
            {Result.MedFuncs[I].Entry,
             Result.MedFuncs[I].RegistrationCallerCleanupABIComplete,
             Result.MedFuncs[I].RegistrationCxxEntryPopBytes,
             Result.MedFuncs[I].RegistrationSEHEntryPopBytes});
        // Extra bindings are specific to this proved caller. A stub is
        // not a definition and must not become a candidate in its own right.
        I64RetCallees.insert(Extra.begin(), Extra.end());
        MedFunc NewMF =
            Reconv.convert(Result.LowFuncs[I], Img.Arch, Img.abiFormat());
        for (va_t Target : Extra)
          I64RetCallees.erase(Target);
        NewMF.OriginalSize = Result.LowFuncs[I].OriginalSize;
        NewMF.DebugName = Result.LowFuncs[I].DebugName;
        NewMF.SourceFile = Result.LowFuncs[I].SourceFile;
        NewMF.SourceLine = Result.LowFuncs[I].SourceLine;
        // Reconversion replaces the operation sequence. Repeat the same stack
        // proofs as the initial conversion before either source emitter reads
        // it.
        prepareMedStackAccesses(NewMF, Result.LowFuncs[I], Img, StackProjection,
                                &CallReturns);
        if (StackProjection == MedStackProjection::Source)
          expandSourceRegisterCalls(NewMF, Img, Result.CallRegisterLeaves);
        Result.MedFuncs[I] = std::move(NewMF);
        inferMedTypes(Result.MedFuncs[I], Img.Arch);
        if (SelfWide)
          Result.MedFuncs[I].ReturnType =
              NdType::makeInt(2 * TRI.integerReturnWordBytes());
        debugVerifyMedFunc(Result.MedFuncs[I], "reconvert(i64 caller)");
      }

      // Safety net for high halves the pre-SSA modeling does not reach — an
      // INDIRECT i64 call (no constant target) or a call whose low result is
      // not the return register: the post-SSA heuristic still rewires the
      // straight-line / loop-carried reads (a wide-temp direct call is
      // already remodeled, so it is skipped here).
      for (auto [Index, MF] : llvm::enumerate(Result.MedFuncs)) {
        const LowFunc *Low = Index < Result.LowFuncs.size() &&
                                     Result.LowFuncs[Index].Entry == MF.Entry
                                 ? &Result.LowFuncs[Index]
                                 : nullptr;
        modelCallWideIntReturn(MF, Img.Arch, &I64RetCallees, Low,
                               LinuxCalls != nullptr);
        debugVerifyMedFunc(MF, "modelCallWideIntReturn(forced)");
      }
    }
  }
}

} // namespace neverd
