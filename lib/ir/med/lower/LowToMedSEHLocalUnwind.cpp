//===- LowToMedSEHLocalUnwind.cpp - Local unwinds as handler calls -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A `return` or `goto` that leaves a Windows `__try` with a `__finally`
/// compiles to a call of the runtime's local unwind,
/// `_local_unwind(TargetFrame, TargetIp)`.  The runtime runs the termination
/// handler of each scope the jump leaves, innermost first, with the
/// abnormal-termination flag set and the EstablisherFrame, then resumes at
/// TargetIp in the same frame; the call never returns.  Read as an ordinary
/// call it would fall through into the compiler's normal-path code and pass
/// an interior code address.  Where the saved-frame protocol certifies the
/// call (SEHLocalUnwindProtocol.h), it becomes what it does, before SSA: the
/// handler calls, then a jump to the target.  A termination handler's call
/// that resumes the function it belongs to stays a call, and ends its path.
///
//===----------------------------------------------------------------------===//

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd {
namespace {

using Handler = MedSEHLocalUnwindExit::Handler;

/// The termination handlers a target unwind of this frame from \p ControlPc
/// to \p TargetPc runs, innermost first, as `__C_specific_handler` walks the
/// scope table: only a scope guarding ControlPc takes part, and the walk
/// stops at the first one whose `__try` also guards TargetPc (any record with
/// its handler and jump target does, as one `__try` the compiler split over
/// several ranges) or whose `__except` handler is TargetPc; an `__except`
/// scope runs nothing.  \p CallPc must take the same part ControlPc does in
/// every scope.  Nullopt when a range is not exact or a handler is not an
/// out-of-line routine.
std::optional<std::vector<Handler>> unwindHandlers(const ExceptionFunction &EH,
                                                   Arch TargetArch, va_t CallPc,
                                                   va_t ControlPc,
                                                   va_t TargetPc) {
  const std::vector<SEHScopeRecord> &Scopes = EH.SEH->Scopes;
  if (Scopes.size() > limits::kMaxSEHEstablisherFrameWork)
    return std::nullopt;
  std::vector<ExceptionAddressRange> Ranges;
  Ranges.reserve(Scopes.size());
  for (const SEHScopeRecord &Scope : Scopes) {
    // MSVC's ARM table lists the scopes of a nested handler's own try too; the
    // code they guard runs under that handler's table, not this frame's.
    if (Scope.ParseStatus == ExceptionParseStatus::Complete &&
        !EH.codeChunkContaining(Scope.GuardedRange) &&
        !EH.ownsCode(Scope.GuardedRange.Begin)) {
      Ranges.emplace_back();
      continue;
    }
    const std::optional<ExceptionAddressRange> Range =
        getSemanticSEHGuardedRange(Scope, TargetArch, EH);
    if (Scope.ParseStatus != ExceptionParseStatus::Complete || !Range)
      return std::nullopt;
    Ranges.push_back(*Range);
  }
  auto SameTry = [&](size_t A, size_t B) {
    return Scopes[A].Kind == Scopes[B].Kind &&
           Scopes[A].FilterOrFinallyVA == Scopes[B].FilterOrFinallyVA &&
           Scopes[A].HandlerVA == Scopes[B].HandlerVA;
  };
  std::vector<Handler> Handlers;
  for (size_t I = 0; I < Scopes.size(); ++I) {
    const bool Guards = Ranges[I].contains(ControlPc);
    if (Guards != Ranges[I].contains(CallPc))
      return std::nullopt;
    if (!Guards)
      continue;
    if (llvm::any_of(llvm::seq<size_t>(0, Scopes.size()), [&](size_t J) {
          return SameTry(I, J) && Ranges[J].contains(TargetPc);
        }))
      break;
    const SEHScopeRecord &Scope = Scopes[I];
    if (Scope.Kind != SEHScopeKind::Finally) {
      if (Scope.HandlerVA == TargetPc)
        break;
      continue;
    }
    if (!Scope.FilterOrFinallyVA || EH.ownsCode(Scope.FilterOrFinallyVA))
      return std::nullopt;
    Handlers.push_back({Scope.FilterOrFinallyVA, static_cast<uint32_t>(I)});
  }
  return Handlers;
}

/// Spell what a runtime local unwind call is given where nothing declares the
/// routine: its two arguments, and a target that a register copy takes from a
/// literal pool as the constant the pool holds, which nothing folds otherwise.
/// A register the call does not read is no argument of it.
void settleLocalUnwindCalls(MedFunc &Func, const BinaryImage &Image,
                            const TargetRegInfo &TRI) {
  const llvm::ArrayRef<uint64_t> Args =
      TRI.integerParamRegs(BinaryFormat::COFF);
  if (Args.size() < 2)
    return;
  for (MedBlock &Block : Func.Blocks) {
    // The values of the block's own constant arithmetic, the program counter's
    // among them, by variable.
    std::map<int, uint64_t> Known;
    MedOp *TargetWrite = nullptr;
    auto ValueOf = [&](const MedVar &V) -> std::optional<uint64_t> {
      if (V.isConst())
        return V.ConstVal;
      const auto It = Known.find(V.Id);
      return It == Known.end() ? std::nullopt
                               : std::optional<uint64_t>(It->second);
    };
    for (MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst()) {
        const va_t Callee = static_cast<va_t>(Op.Inputs[0].ConstVal);
        const Import *Imported = Image.findImportStubAt(Callee);
        if (Imported ? isLowSEHLocalUnwindRoutine(
                           stripLeadingUnderscores(Imported->Name))
                     : isLowSEHLocalUnwindCallee(Image, Callee)) {
          if (Op.CalleeRegisterArgs <= 0)
            Op.CalleeRegisterArgs = 2;
          if (TargetWrite && TargetWrite->Opcode == NdOp::COPY &&
              TargetWrite->NumInputs == 1 && !TargetWrite->Inputs[0].isConst())
            if (const auto Value = ValueOf(TargetWrite->Output))
              TargetWrite->Inputs[0] =
                  MedVar::makeConst(*Value, TRI.PointerSize,
                                    ConstantAddressProvenance::CodeAddress);
        }
      }
      std::optional<uint64_t> Value;
      const auto In = [&](unsigned I) { return ValueOf(Op.Inputs[I]); };
      switch (Op.Opcode) {
      case NdOp::COPY:
        if (Op.NumInputs == 1)
          Value = In(0);
        break;
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_AND:
        if (Op.NumInputs == 2 && In(0) && In(1))
          Value = Op.Opcode == NdOp::INT_ADD   ? *In(0) + *In(1)
                  : Op.Opcode == NdOp::INT_SUB ? *In(0) - *In(1)
                                               : *In(0) & *In(1);
        break;
      case NdOp::LOAD:
        if (Op.NumInputs == 1 && Op.Output.Size == TRI.PointerSize && In(0) &&
            Image.isCodeRange(static_cast<va_t>(*In(0)), TRI.PointerSize))
          if (const uint8_t *Bytes =
                  Image.readVA(static_cast<va_t>(*In(0)), TRI.PointerSize))
            Value = readPtr(Bytes, TRI.PointerSize == 8);
        break;
      default:
        break;
      }
      if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == Args[1])
        TargetWrite = &Op;
      if (Op.Output.Id >= 0) {
        if (Value)
          Known[Op.Output.Id] = *Value;
        else
          Known.erase(Op.Output.Id);
      }
    }
  }
}

/// The address that the routine's call at \p Index of \p Block resumes at,
/// where the block writes it to \p TargetReg as a constant.
std::optional<uint64_t> resumedAddress(const MedBlock &Block, size_t Index,
                                       uint64_t TargetReg) {
  for (const MedOp &Op :
       llvm::reverse(llvm::ArrayRef(Block.Ops).take_front(Index))) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != TargetReg)
      continue;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Inputs[0].isConst())
      return Op.Inputs[0].ConstVal;
    break;
  }
  return std::nullopt;
}

/// An ARM prologue may ask a helper to allocate its cookie. The call
/// itself remains observable. Account for the helper's word before SSA,
/// so loads relative to the body SP reach the right register homes.
void modelARMStackCookie(MedFunc &Func, const LowFunc &Low,
                         const BinaryImage &Image) {
  if (Func.Blocks.empty() || !Low.ExceptionMetadata ||
      !Low.ExceptionMetadata->GSCookie || Image.functionHasBytePatch(Low.Entry))
    return;
  const auto &EH = *Low.ExceptionMetadata;
  const auto &Cookie = *EH.GSCookie;
  // The 32-bit alignment flag changes how the runtime locates the
  // cookie. The SP delta comes from the unwind codes and the decoded
  // prologue, independently of the address used by the runtime.
  if (Cookie.ParseStatus != ExceptionParseStatus::Complete ||
      Cookie.CookieOffset >= 0 || EH.CodeRange.Begin != Low.Entry ||
      !EH.PrologueSize)
    return;
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  size_t Work = limits::kMaxSEHEstablisherFrameWork;
  auto Convention = sehLocalUnwindConvention(Low, TRI, Work);
  if (!Convention) {
    llvm::consumeError(Convention.takeError());
    return;
  }
  if (!Convention->CookieInCallee)
    return;
  const uint16_t Word = TRI.PointerSize;
  MedVar SP;
  int64_t Offset = 0;
  auto &Entry = Func.Blocks.front().Ops;
  const auto Adjust = [&](NdOp Code, const MedOp &Call) {
    MedOp Op;
    Op.Opcode = Code;
    Op.Addr = Call.Addr;
    Op.Output = SP;
    Op.addInput(SP);
    Op.addInput(MedVar::makeConst(Word, Word));
    return Op;
  };
  bool Allocated = false;
  for (auto It = Entry.begin(); It != Entry.end(); ++It) {
    const MedOp &Op = *It;
    if (Op.Addr < Low.Entry || Op.Addr - Low.Entry >= EH.PrologueSize)
      break;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == TRI.StackPointer) {
      if (Op.Opcode != NdOp::INT_SUB || Op.NumInputs != 2 ||
          Op.Inputs[0] != Op.Output || Op.Output.Size != Word ||
          !Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal > UINT32_MAX)
        return;
      SP = Op.Output;
      Offset -= static_cast<int64_t>(Op.Inputs[1].ConstVal);
    }
    if (Op.Opcode != NdOp::CALL)
      continue;
    if (!Op.NumInputs || !Op.Inputs[0].isConst() || Op.SourceCallHint ||
        !SP.Size || Offset - Word != Cookie.CookieOffset ||
        Image.functionHasBytePatch(Op.Inputs[0].ConstVal))
      return;
    Entry.insert(std::next(It), Adjust(NdOp::INT_SUB, Op));
    Allocated = true;
    break;
  }
  if (!Allocated)
    return;
  // Only an unwind operation paired with the actual call instruction
  // can establish a matching pop on an ordinary epilogue path.
  std::set<va_t> Pops;
  for (const auto &Epilog : EH.Epilogs) {
    if (Epilog.StartOffset < 0 ||
        Epilog.LastInstructionOffset > EH.CodeRange.End - Low.Entry)
      continue;
    va_t At = Epilog.StartOffset
                  ? Low.Entry + Epilog.StartOffset
                  : EH.CodeRange.End - Epilog.LastInstructionOffset;
    for (const auto &Op : Epilog.Operations) {
      if (Op.Kind == UnwindOperationKind::AllocateStack &&
          Op.StackOffset == Word && Op.InstructionSize)
        Pops.insert(At);
      At += Op.InstructionSize;
    }
  }
  if (!Pops.empty())
    for (auto &Block : Func.Blocks)
      for (auto It = Block.Ops.begin(); It != Block.Ops.end(); ++It)
        if (It->Opcode == NdOp::CALL && It->NumInputs &&
            It->Inputs[0].isConst() && !It->SourceCallHint &&
            Pops.contains(It->Addr) &&
            !Image.functionHasBytePatch(It->Inputs[0].ConstVal))
          It = Block.Ops.insert(std::next(It), Adjust(NdOp::INT_ADD, *It));
}

} // namespace

void LowToMedConverter::modelSEHLocalUnwindExits(MedFunc &Func,
                                                 const LowFunc &Low) {
  if (!Image || TargetFormat != BinaryFormat::COFF)
    return;
  const bool CallsRoutine = callsLowSEHLocalUnwind(Low, *Image);
  // The decoded unwind convention includes the helper word in the
  // distance from body SP to the establisher frame. A local unwind in
  // the body does not change what the prologue allocated.
  if (TargetArch == Arch::ARM &&
      (SEHFrameUse == LowSEHFrameUse::SourceProjection ||
       SourceReturnProjectionEnabled))
    modelARMStackCookie(Func, Low, *Image);
  if (CallsRoutine)
    settleLocalUnwindCalls(Func, *Image, getTargetRegInfo(TargetArch));
  static const std::map<va_t, const LowFunc *> NoBodies;
  const std::map<va_t, const LowFunc *> &Bodies =
      SEHFrameCallees ? *SEHFrameCallees : NoBodies;
  const ExceptionFunction *EH =
      Low.ExceptionMetadata && Low.ExceptionMetadata->SEH
          ? &*Low.ExceptionMetadata
          : nullptr;
  if (!SEHLocalUnwindExitsEnabled || Func.Blocks.empty() ||
      (!CallsRoutine &&
       (!EH || !handlersCallLowSEHLocalUnwind(Low, *Image, Bodies))))
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  const llvm::ArrayRef<uint64_t> ArgRegs = TRI.integerParamRegs(TargetFormat);
  const uint16_t Pointer = static_cast<uint16_t>(TRI.PointerSize);
  if (ArgRegs.size() < 2 || !Pointer)
    return;
  size_t Work = limits::kMaxSEHEstablisherFrameWork;
  LowSEHHandlerUnwinds HandlerUnwinds;
  std::vector<LowSEHLocalUnwind> Sites;
  if (EH) {
    auto Certified = certifyLowSEHLocalUnwinds(
        Low, *Image, TRI, Bodies, Work, CallUnreadGPRs, /*Refused=*/nullptr,
        &HandlerUnwinds);
    if (!Certified) {
      // An uncertified call keeps its runtime form.
      llvm::consumeError(Certified.takeError());
      return;
    }
    Sites = std::move(*Certified);
  }

  std::map<va_t, int> BlockAt;
  for (const MedBlock &Block : Func.Blocks) {
    if (Block.Id < 0 || static_cast<size_t>(Block.Id) >= Func.Blocks.size() ||
        &Func.Blocks[Block.Id] != &Block)
      return;
    BlockAt.emplace(Block.StartAddr, Block.Id);
  }
  for (const auto &[Target, Handlers] : HandlerUnwinds.Targets)
    if (BlockAt.count(Target)) {
      Func.SEHHandlerUnwindTargets.insert(Target);
      Func.SEHUnwindingHandlers.emplace(Target, Handlers);
    }
  Func.SEHResumeReturnValue = HandlerUnwinds.ResumeReturnValue;
  for (const auto &[Handler, Target] : HandlerUnwinds.Resumes)
    if (Func.SEHHandlerUnwindTargets.count(Target))
      Func.SEHHandlerResumes.emplace(Handler, Target);
  if (!Func.SEHHandlerUnwindTargets.empty())
    Func.SEHTerminationFrameBytes = collectLowSEHTerminationFrames(
        Low, TargetArch, Func.SEHHandlerUnwindTargets);

  // Each certified call this replaces: its block, its position there, the
  // target's block and the handlers the jump runs.  A target the exception
  // runtime enters as well keeps the runtime call: a block is one or the
  // other.  A call that resumes another function, as a termination handler's
  // does, has no target here: its path ends at it.
  struct Plan {
    const LowSEHLocalUnwind *Call = nullptr;
    int Site = -1;
    size_t Index = 0;
    int Target = -1;
    std::vector<Handler> Handlers;
  };
  std::vector<Plan> Plans;
  std::map<int, size_t> PlanAt;
  // A second call in the same block follows one that never returns.
  auto Add = [&](Plan P) {
    if (const auto Earlier = PlanAt.find(P.Site); Earlier != PlanAt.end()) {
      if (Plans[Earlier->second].Index < P.Index)
        return;
      Plans[Earlier->second].Site = -1;
    }
    PlanAt[P.Site] = Plans.size();
    Plans.push_back(std::move(P));
  };
  for (const LowSEHLocalUnwind &Call : Sites) {
    const auto TargetBlock = BlockAt.find(Call.Target);
    std::optional<std::vector<Handler>> Handlers = unwindHandlers(
        *EH, TargetArch, Call.CallAddr, Call.ControlPc, Call.Target);
    if (TargetBlock == BlockAt.end() || !Handlers ||
        !Func.Blocks[TargetBlock->second].ExceptionalPreds.empty())
      continue;
    // The runtime call, exactly once.
    Plan P;
    bool Unique = true;
    for (const MedBlock &Block : Func.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::CALL || Op.Addr != Call.CallAddr ||
            Op.OriginSeq != Call.CallSeq)
          continue;
        Unique &= P.Site < 0 && !Op.IsTailCall;
        P.Site = Block.Id;
        P.Index = I;
      }
    if (P.Site < 0 || !Unique)
      continue;
    P.Call = &Call;
    P.Target = TargetBlock->second;
    P.Handlers = std::move(*Handlers);
    Add(std::move(P));
  }
  auto Owns = [&](va_t Address) {
    return (Low.ExceptionMetadata &&
            Low.ExceptionMetadata->ownsCode(Address)) ||
           llvm::any_of(Low.Blocks, [&](const LowBlock &Block) {
             return Address >= Block.StartAddr && Address < Block.EndAddr;
           });
  };
  if (CallsRoutine)
    for (const MedBlock &Block : Func.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
            !Op.Inputs[0].isConst() ||
            !isLowSEHLocalUnwindCallee(*Image, Op.Inputs[0].ConstVal))
          continue;
        const auto Address = resumedAddress(Block, I, ArgRegs[1]);
        if (!Address || Owns(static_cast<va_t>(normalizeCodeAddress(
                            *Address, TargetArch, InstructionMode::Thumb))))
          continue;
        Plan P;
        P.Site = Block.Id;
        P.Index = I;
        Add(std::move(P));
      }
  std::erase_if(Plans, [](const Plan &P) { return P.Site < 0; });
  ModeledSEHLocalUnwindExits |=
      !Plans.empty() || !Func.SEHHandlerUnwindTargets.empty();
  // A target nothing else names is entered by ordinary flow and the handlers'
  // unwinds alone; one that ordinary flow does not reach stays a root for them.
  auto OwnHandlerTargets = [&] {
    for (va_t Target : Func.SEHHandlerUnwindTargets)
      if (!Func.Blocks[BlockAt.at(Target)].Preds.empty())
        Func.ModuleAnalysisRoots.erase(Target);
  };
  if (Plans.empty()) {
    OwnHandlerTargets();
    return;
  }
  PlanAt.clear();
  for (size_t K = 0; K < Plans.size(); ++K)
    PlanAt[Plans[K].Site] = K;

  // What runs: the blocks reached from the entry, from every block a code
  // address enters, and from any other block no edge enters, with each planned
  // call's block leading only to its target once \p Cut.  A handler of code
  // that does not run is entered by nothing: the walk reaches one from the
  // code it handles.
  const size_t N = Func.Blocks.size();
  auto HandlesOnly = [&](const MedBlock &Block) {
    return !Block.ExceptionalPreds.empty() &&
           !Low.OrdinaryModuleAnalysisRoots.count(Block.StartAddr) &&
           !llvm::is_contained(Low.CodeRefTargets, Block.StartAddr) &&
           llvm::all_of(Block.ExceptionalPreds, [&](const ExceptionalEdge &E) {
             return E.BlockId >= 0 && static_cast<size_t>(E.BlockId) < N;
           });
  };
  std::vector<bool> Independent(N, false);
  for (const MedBlock &Block : Func.Blocks)
    Independent[Block.Id] =
        Block.Id == 0 ||
        (!HandlesOnly(Block) &&
         (Block.Preds.empty() || !Block.ExceptionalPreds.empty() ||
          Low.ModuleAnalysisRoots.count(Block.StartAddr)));
  auto SuccsOf = [&](int B, bool Cut) -> std::vector<int> {
    if (Cut)
      if (const auto It = PlanAt.find(B); It != PlanAt.end()) {
        const Plan &P = Plans[It->second];
        return P.Call ? std::vector<int>{P.Target} : std::vector<int>{};
      }
    return Func.Blocks[B].Succs;
  };
  auto Reached = [&](bool Cut) {
    std::vector<bool> Seen(N, false);
    std::vector<int> Work;
    for (size_t B = 0; B < N; ++B)
      if (Independent[B])
        Work.push_back(static_cast<int>(B));
    while (!Work.empty()) {
      const int B = Work.back();
      Work.pop_back();
      if (B < 0 || static_cast<size_t>(B) >= N || Seen[B])
        continue;
      Seen[B] = true;
      for (int Succ : SuccsOf(B, Cut))
        Work.push_back(Succ);
      for (const ExceptionalEdge &Edge : Func.Blocks[B].ExceptionalSuccs)
        Work.push_back(Edge.BlockId);
    }
    return Seen;
  };
  const std::vector<bool> Before = Reached(false);
  const std::vector<bool> After = Reached(true);
  std::set<int> Dead;
  for (size_t B = 0; B < N; ++B)
    if (Before[B] && !After[B])
      Dead.insert(static_cast<int>(B));

  // The code after a call that never returned runs no more where nothing
  // else leads to it.  The proofs that read the decoded CFG still see it
  // enter its successors, so a block a code address enters, which only that
  // code entered by an edge, would be a root here and not there: such a
  // function keeps its runtime calls.  An `__except` arm the runtime still
  // enters takes the same frame on the decoded edge (MedSSA proves it does).
  // The edges that enter each block from code that runs.
  auto Entering = [&](bool Cut, const std::vector<bool> &Runs) {
    std::vector<std::pair<unsigned, unsigned>> Edges(N);
    for (size_t B = 0; B < N; ++B) {
      if (!Runs[B])
        continue;
      for (int Succ : SuccsOf(static_cast<int>(B), Cut))
        if (Succ >= 0 && static_cast<size_t>(Succ) < N)
          ++Edges[Succ].first;
      for (const ExceptionalEdge &Edge : Func.Blocks[B].ExceptionalSuccs)
        if (Edge.BlockId >= 0 && static_cast<size_t>(Edge.BlockId) < N)
          ++Edges[Edge.BlockId].second;
    }
    return Edges;
  };
  const auto EnteredBefore = Entering(/*Cut=*/false, Before);
  const auto EnteredAfter = Entering(/*Cut=*/true, After);
  for (size_t B = 0; B < N; ++B)
    if (After[B] && Independent[B] &&
        ((EnteredBefore[B].first && !EnteredAfter[B].first &&
          !EnteredAfter[B].second) ||
         (EnteredBefore[B].second && !EnteredAfter[B].second)))
      return;

  for (const Plan &P : Plans) {
    MedBlock &Site = Func.Blocks[P.Site];
    // The call never returns: its block now leads only to the target.
    for (int Succ : Site.Succs)
      std::erase(Func.Blocks[Succ].Preds, Site.Id);
    Site.Succs.clear();
    if (!P.Call) {
      Site.Ops.resize(P.Index + 1);
      Site.Ops.back().DoesNotReturn = true;
      continue;
    }
    const LowSEHLocalUnwind &Call = *P.Call;
    const uint32_t RemovedCallSite = Site.Ops[P.Index].CallSiteId;
    const auto At = [&](MedOp Op) {
      Op.Addr = Call.CallAddr;
      Op.OriginSeq = -1;
      return Op;
    };
    std::vector<MedOp> Ops(Site.Ops.begin(),
                           Site.Ops.begin() + static_cast<ptrdiff_t>(P.Index));
    const NdVar SP = NdVar::reg(TRI.StackPointer, Pointer);
    for (const Handler &H : P.Handlers) {
      // The arguments the LLVM route's cleanup passes too: the flag, then the
      // EstablisherFrame, which the call's own stack pointer locates.
      // Written as `mov ecx, 1` / `mov w0, #1` writes it: the low word, which
      // the full register then zero-extends.
      const uint16_t Word = std::min<uint16_t>(Pointer, 4);
      MedOp Flag;
      Flag.Opcode = NdOp::COPY;
      Flag.Output = ndVarToMedVar(NdVar::reg(ArgRegs[0], Word));
      Flag.addInput(
          MedVar::makeConst(1, Word, ConstantAddressProvenance::Scalar));
      Ops.push_back(At(std::move(Flag)));
      if (Word < Pointer) {
        MedOp Extend;
        Extend.Opcode = NdOp::INT_ZEXT;
        Extend.Output = ndVarToMedVar(NdVar::reg(ArgRegs[0], Pointer));
        Extend.addInput(ndVarToMedVar(NdVar::reg(ArgRegs[0], Word)));
        Ops.push_back(At(std::move(Extend)));
      }
      // The frame register itself where the runtime passes that.
      const bool ByRegister = Call.HandlerFrameRegister.has_value();
      MedOp Frame;
      Frame.Opcode =
          !ByRegister && Call.HandlerFrameFromSP ? NdOp::INT_ADD : NdOp::COPY;
      Frame.Output = ndVarToMedVar(NdVar::reg(ArgRegs[1], Pointer));
      Frame.addInput(ndVarToMedVar(
          ByRegister ? NdVar::reg(*Call.HandlerFrameRegister, Pointer) : SP));
      if (Frame.Opcode == NdOp::INT_ADD)
        Frame.addInput(
            MedVar::makeConst(static_cast<uint64_t>(Call.HandlerFrameFromSP),
                              Pointer, ConstantAddressProvenance::Scalar));
      Ops.push_back(At(std::move(Frame)));

      // The handler returns nothing the unwind passes on: the target reads
      // no result of it, so the call defines none.
      LowOp Source;
      Source.Opcode = NdOp::CALL;
      Source.Addr = Call.CallAddr;
      Source.addInput(NdVar::cst(H.Entry, Pointer));
      MedOp Invoke;
      Invoke.Opcode = NdOp::CALL;
      Invoke.CallSiteId = NextCallSiteId++;
      Invoke.addInput(ndVarToMedVar(Source.Inputs[0]));
      Invoke = At(std::move(Invoke));
      RegisterCallSlot = 0;
      CallArgumentsFrom = 0;
      MayCallAnotherRoutine = false;
      DispatchCallSetup = {};
      MedBlock Setup;
      applyCallRegisterEffect(Setup, Invoke, Source, /*TailCall=*/false);
      // A handler that ignores the flag still receives it: an unread slot's
      // placeholder spells the value the runtime passes.
      if (Invoke.NumInputs > 1 && Invoke.Inputs[1].isConst())
        Invoke.Inputs[1].ConstVal = 1;
      for (MedOp &Op : Setup.Ops)
        Ops.push_back(std::move(Op));
      Ops.push_back(std::move(Invoke));
    }
    if (Call.ResumeReturnValue) {
      MedOp Result;
      Result.Opcode = NdOp::COPY;
      Result.Output = ndVarToMedVar(NdVar::reg(TRI.IntReturnReg, Pointer));
      Result.addInput(MedVar::makeConst(*Call.ResumeReturnValue, Pointer,
                                        ConstantAddressProvenance::Scalar));
      Ops.push_back(At(std::move(Result)));
    }
    MedOp Jump;
    Jump.Opcode = NdOp::BRANCH;
    Jump.addInput(ndVarToMedVar(NdVar::cst(Call.Target, Pointer)));
    Ops.push_back(At(std::move(Jump)));
    Site.Ops = std::move(Ops);

    Site.Succs = {P.Target};
    Func.Blocks[P.Target].Preds.push_back(Site.Id);
    std::erase_if(Func.CallUnreadRegisters, [&](const auto &Entry) {
      return Entry.first == RemovedCallSite;
    });

    MedSEHLocalUnwindExit Exit;
    Exit.CallAddr = Call.CallAddr;
    Exit.CallSeq = Call.CallSeq;
    Exit.Target = Call.Target;
    Exit.TargetFrame = Call.TargetFrame;
    Exit.Handlers = P.Handlers;
    Func.SEHLocalUnwindExits.push_back(std::move(Exit));
  }

  for (MedBlock &Block : Func.Blocks) {
    if (Dead.count(Block.Id)) {
      Block.Ops.clear();
      Block.Succs.clear();
      Block.ExceptionalSuccs.clear();
      Block.Preds.clear();
      Block.ExceptionalPreds.clear();
      Func.ModuleAnalysisRoots.erase(Block.StartAddr);
      continue;
    }
    std::erase_if(Block.Preds, [&](int Id) { return Dead.count(Id); });
    std::erase_if(Block.ExceptionalPreds, [&](const ExceptionalEdge &Edge) {
      return Dead.count(Edge.BlockId);
    });
  }
  // A replaced call in code another one's jump left dead goes with it.
  std::erase_if(Func.SEHLocalUnwindExits,
                [&](const MedSEHLocalUnwindExit &Exit) {
                  return llvm::any_of(Plans, [&](const Plan &P) {
                    return P.Call && P.Call->CallAddr == Exit.CallAddr &&
                           Dead.count(P.Site);
                  });
                });
  std::sort(Func.SEHLocalUnwindExits.begin(), Func.SEHLocalUnwindExits.end(),
            [](const MedSEHLocalUnwindExit &A, const MedSEHLocalUnwindExit &B) {
              return A.CallAddr < B.CallAddr;
            });

  // A target only exits enter is no independent root: every certified call
  // to it is a live exit, only those calls name it, and no relocation does.
  if (!SharedCodePointerTargets && !CodePointerTargets)
    CodePointerTargets = codePointerTargetsOf(*Image);
  const std::vector<va_t> &PointerTargets = SharedCodePointerTargets
                                                ? *SharedCodePointerTargets
                                                : *CodePointerTargets;
  for (MedSEHLocalUnwindExit &Exit : Func.SEHLocalUnwindExits) {
    const va_t Target = Exit.Target;
    Exit.OwnsTarget =
        llvm::all_of(Sites,
                     [&](const LowSEHLocalUnwind &Call) {
                       return Call.Target != Target ||
                              (Call.OnlyExitsName &&
                               llvm::any_of(Func.SEHLocalUnwindExits,
                                            [&](const auto &Live) {
                                              return Live.CallAddr ==
                                                     Call.CallAddr;
                                            }));
                     }) &&
        !std::binary_search(PointerTargets.begin(), PointerTargets.end(),
                            Target) &&
        llvm::none_of(Image->CodeAddressRelocOperands, [&](const auto &Field) {
          return Field.second.TargetVA == Target;
        });

    if (!Exit.OwnsTarget)
      continue;
    Func.ModuleAnalysisRoots.erase(Target);

    // A termination handler can resume the same return block as the
    // parent's local unwind without going through the parent's call site.
    // Both transfers use the certified ABI. Place its return value at
    // their common entry, but never overwrite a normal predecessor's X0.
    if (TargetArch != Arch::AArch64 ||
        !Func.SEHHandlerUnwindTargets.contains(Target))
      continue;
    MedBlock &Dest = Func.Blocks[BlockAt.at(Target)];
    if (Dest.Id == 0 || Dest.Preds.size() != 1 ||
        !Dest.ExceptionalPreds.empty() || !Dest.Succs.empty() ||
        Dest.Ops.empty() || Dest.Ops.back().Opcode != NdOp::RETURN)
      continue;
    const auto It = PlanAt.find(Dest.Preds.front());
    if (It == PlanAt.end())
      continue;
    const Plan &P = Plans[It->second];
    if (P.Target != Dest.Id || P.Call->CallAddr != Exit.CallAddr ||
        !P.Call->ResumeReturnValue)
      continue;
    // The last two operations above are the ABI result and the jump.
    auto &Ops = Func.Blocks[P.Site].Ops;
    auto Result = std::prev(Ops.end(), 2);
    Result->Addr = Target;
    Dest.Ops.insert(Dest.Ops.begin(), std::move(*Result));
    Ops.erase(Result);
  }
  OwnHandlerTargets();
}

} // namespace neverd
