//===- CFGBuilderException.cpp - Exceptional CFG edges -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Links exceptional successors and predecessors from normalized platform and
/// language-runtime exception metadata.
///
//===----------------------------------------------------------------------===//

#include "LowStackOffsets.h"
#include "X86/RegistrationOrdinaryGraph.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/RegistrationCxxState.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/ReadOnlyBytesScope.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {
struct PhysicalRegistrationGraphRequest {
  const CFGBuilder *Builder;
  const BinaryImage *Image;
  va_t Entry;
  llvm::function_ref<bool(const LowFunc &)> UsePhysicalPaths;
};
thread_local const PhysicalRegistrationGraphRequest *CurrentPhysicalGraph =
    nullptr;

/// A stack-relative address alone does not prove a read safe. Only a
/// straight-line epilogue that gives back the entire range read proves
/// these ordinary loads restore already allocated storage. Every other
/// memory access keeps the exceptional edge.
template <typename OpsT>
bool restoresStack(const OpsT &Ops, const StackFrameModel &Model,
                   size_t &Work) {
  if (!Model.Width)
    return false;
  StackOffsetState State{{Model.StackPointer, {}}};
  int64_t Top = 0, End = 0;
  for (const LowOp &Op : Ops) {
    if (State.size() > Work) {
      Work = 0;
      return false;
    }
    Work -= State.size();
    if (Op.Opcode == NdOp::LOAD) {
      if (Op.NumInputs != 1 || Op.Inputs[0].Size != Model.Width ||
          !Op.Output.Size || Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      const NdVar &Address = Op.Inputs[0];
      const auto At = State.find({Address.Space, Address.Offset, Address.Size});
      if (At == State.end() || At->second.Base ||
          At->second.Lo != At->second.Hi || At->second.Lo < Top ||
          At->second.Lo > limits::kMaxFrameSize - Op.Output.Size)
        return false;
      End = std::max(End, At->second.Lo + Op.Output.Size);
    }
    transferStackOffsets(Model, Op, State);
    const auto SP = State.find(Model.StackPointer);
    if (SP == State.end() || SP->second.Base ||
        SP->second.Lo != SP->second.Hi || SP->second.Lo < Top ||
        SP->second.Lo > limits::kMaxFrameSize)
      return false;
    Top = SP->second.Lo;
  }
  return End <= Top;
}

bool raisesNothing(const LowBlock &Block, const StackFrameModel &Model) {
  if (Block.Ops.empty())
    return false;
  bool Loads = false;
  for (const LowOp &Op : Block.Ops) {
    if (Op.Opcode == NdOp::LOAD)
      Loads = true;
    else if (opcodeMayRaise(Op.Opcode))
      return false;
  }
  if (!Loads)
    return true;
  size_t Work = limits::kMaxItaniumRestoreWork;
  return Block.Ops.back().Opcode == NdOp::RETURN &&
         restoresStack(Block.Ops, Model, Work);
}
} // namespace

// A fault and a normal epilogue can occupy the same call-site row and
// even the same basic block. The pad needs the registers at the fault.
// Separate the earliest proven restore suffix at an instruction boundary
// before the CFG acquires block identities.
void CFGBuilder::splitLandingPadRestore(va_t Return) {
  if (!CurrentImg || BlockStarts.count(Return))
    return;
  auto After = BlockStarts.upper_bound(Return);
  if (After == BlockStarts.begin())
    return;
  const va_t Start = *std::prev(After);
  llvm::SmallVector<const LowOp *, 32> Ops;
  llvm::SmallVector<std::pair<va_t, size_t>, 8> Candidates;
  Candidates.emplace_back(Start, 0);
  size_t LastLoad = 0;
  va_t Next = Start;
  size_t Scan = limits::kMaxItaniumRestoreWork;
  for (auto I = Insns.lower_bound(Start); I != Insns.end(); ++I) {
    const auto &[Addr, Rec] = *I;
    if (Addr != Next || !Scan || Rec.Ops.size() > Scan || Rec.DelaySlot ||
        DecodeFailureAddresses.count(Addr) ||
        UnsupportedInstructionAddresses.count(Addr))
      return;
    Scan -= std::max<size_t>(1, Rec.Ops.size());
    Next = Addr + Rec.Size;
    bool Raises = false;
    for (const LowOp &Op : Rec.Ops) {
      Ops.push_back(&Op);
      if (Op.Opcode == NdOp::LOAD) {
        LastLoad = Ops.size();
        Raises = true;
      } else if (opcodeMayRaise(Op.Opcode)) {
        // No stack proof can explain this instruction.
        Candidates.clear();
        Raises = true;
      }
    }
    if (Addr == Return)
      break;
    if (Rec.IsBranch || Rec.IsCall || Rec.IsRet)
      return;
    if (Raises)
      Candidates.emplace_back(Next, Ops.size());
  }
  if (!LastLoad || Ops.back()->Opcode != NdOp::RETURN)
    return;

  // Try the complete block first when all its potential faults are loads.
  // Every candidate shares the same budget. Failure to prove a suffix
  // leaves the original exceptional edge intact.
  const StackFrameModel Model(*CurrentImg, CurrentFuncEntry);
  size_t Work = limits::kMaxItaniumRestoreWork;
  for (auto [Address, Begin] : Candidates) {
    if (Begin >= LastLoad || !Work)
      break;
    const auto Tail = llvm::ArrayRef(Ops).drop_front(Begin);
    if (restoresStack(llvm::make_pointee_range(Tail), Model, Work)) {
      if (Address != Start)
        BlockStarts.insert(Address);
      break;
    }
  }
}

LowFunc registration_abi::buildPhysicalRegistrationGraph(
    const BinaryImage &Image, Decoder &Decode, va_t Entry,
    RegistrationCallCalleeIndex &Callees,
    llvm::function_ref<bool(const LowFunc &)> UsePhysicalPaths) {
  if (!Callees.ownsImage(Image))
    return {};
  CFGBuilder Builder;
  Builder.setRegistrationCalleeIndex(&Callees);
  const PhysicalRegistrationGraphRequest Request{&Builder, &Image, Entry,
                                                 UsePhysicalPaths};
  llvm::SaveAndRestore<const PhysicalRegistrationGraphRequest *> Scope(
      CurrentPhysicalGraph, &Request);
  return Builder.buildIntegerFrameProof(Image, Decode, Entry,
                                        "physical-registration-frame");
}

LowFunc registration_abi::buildOrdinaryCxxFrameGraph(
    const BinaryImage &Image, Decoder &Decode, va_t Entry,
    RegistrationCallCalleeIndex &Callees) {
  return buildPhysicalRegistrationGraph(
      Image, Decode, Entry, Callees, [](const LowFunc &Func) {
        const auto &EH = *Func.ExceptionMetadata;
        return EH.Cxx && EH.ParseStatus == ExceptionParseStatus::Complete &&
               EH.CodeRange.Begin == Func.Entry &&
               !EH.Registration->RealignedFrame &&
               EH.Registration->Scopes.empty() && EH.Cxx->TryBlocks.empty();
      });
}

std::optional<va_t>
CFGBuilder::unguardedLastCall(const SEHScopeRecord &Scope) const {
  const ExceptionAddressRange &Range = Scope.GuardedRange;
  if (!CurrentImg || CurrentImg->Arch != Arch::X64 || !Range.isValid())
    return std::nullopt;
  const auto Behind = Insns.lower_bound(Range.End);
  if (Behind == Insns.begin())
    return std::nullopt;
  const auto &[Address, Last] = *std::prev(Behind);
  if (!Last.IsCall || Address <= Range.Begin || Address + Last.Size < Range.End)
    return std::nullopt;
  return Address;
}

void CFGBuilder::linkExceptionalSuccessors(LowFunc &Func) {
  for (LowBlock &Block : Func.Blocks) {
    Block.ExceptionalSuccs.clear();
    Block.ExceptionalPreds.clear();
  }
  if (!CurrentExceptionalEntries.empty() && CurrentImg &&
      CurrentImg->AArch64LinuxKernel) {
    const auto Paths = CurrentImg->AArch64LinuxKernel->assemblyExceptions(
        *CurrentImg, Func.Entry);
    for (auto Sites : {Paths.Main, Paths.Fragment})
      for (const auto &Site : Sites) {
        auto *From = Func.blockFor(Site.PC);
        auto *To = Func.blockFor(Site.Fixup);
        if (!From || !To)
          continue;
        ExceptionalEdge Edge(To->Id, Site.Fixup,
                             ExceptionalEdgeKind::LinuxFixup, 0, -1, Site.PC);
        From->ExceptionalSuccs.push_back(Edge);
        Edge.BlockId = From->Id;
        To->ExceptionalPreds.push_back(Edge);
      }
  }
  if (!Func.ExceptionMetadata)
    return;
  if (Func.ExceptionMetadata->SEH)
    for (SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes)
      Scope.GuardedCodeEnd = unguardedLastCall(Scope).value_or(0);
  const ExceptionFunction &Metadata = *Func.ExceptionMetadata;
  Func.RegistrationStates.reset();
  if (usesAnalysisRecovery() && Metadata.Registration) {
    // Standalone and pipeline callers share one immutable fixup inventory
    // across stack contracts, callback entries and the state solve.
    std::optional<ReadOnlyBytesScope> Bytes;
    if (CurrentImg)
      Bytes.emplace(*CurrentImg);
    // Decoding retains the handler roots and original metadata. Native frame
    // closure is a separate request, not a prerequisite for displaying code.
    Func.AnalysisOnly = true;
    Func.RegistrationStates.emplace();
    Func.RegistrationStates->CallbackStatesComplete = false;
    Func.RegistrationStates->CxxContinuationsComplete = false;
    Func.RegistrationStates->Diagnostics.push_back(
        "analysis view: native registration-frame proof deferred");
    return;
  }
  if (CurrentPhysicalGraph && CurrentPhysicalGraph->Builder == this &&
      CurrentPhysicalGraph->Image == CurrentImg &&
      CurrentPhysicalGraph->Entry == Func.Entry && Metadata.Registration &&
      CurrentPhysicalGraph->UsePhysicalPaths(Func))
    return;
  // The x87 projection reads exceptional edges, not the registration
  // proof. A registration chain without scopes supplies no such edges on
  // its own. Keep C++ continuations and all other handler sources intact.
  if (X87ProjectionOnly && Metadata.Registration &&
      Metadata.Registration->Scopes.empty() && !Metadata.Cxx && !Metadata.SEH &&
      !Metadata.Itanium && !Metadata.Delphi && !Metadata.DelphiScopes &&
      !Metadata.Go)
    return;
  if (Metadata.Registration) {
    std::optional<std::vector<RegistrationCalleeFrameContract>> Callees;
    std::optional<std::vector<RegistrationCleanupFrameContract>> Cleanups;
    std::optional<std::vector<RegistrationCalleeStackContract>> Stacks;
    std::optional<std::vector<RegistrationLocalUnwindContract>> LocalUnwinds;
    std::optional<std::vector<RegistrationSEHControlContract>> SEHControls;
    const bool CheckCalls = CurrentImg && Metadata.Cxx.has_value();
    RegistrationCallCalleeIndex *CalleeIndex = nullptr;
    if (CurrentImg) {
      if (BorrowedRegistrationCallees &&
          BorrowedRegistrationCallees->ownsImage(*CurrentImg))
        CalleeIndex = BorrowedRegistrationCallees;
      else {
        if (!RegistrationCallees)
          RegistrationCallees = std::make_shared<RegistrationCallCalleeIndex>(
              *CurrentImg, nullptr, &absoluteRelocationRootIndex(*CurrentImg));
        CalleeIndex = RegistrationCallees.get();
      }
      Stacks = CalleeIndex->stackContracts(Func);
      LocalUnwinds = CalleeIndex->localUnwindContracts(Func);
      SEHControls = CalleeIndex->sehControlContracts(Func);
    }
    if (CheckCalls) {
      Callees = CalleeIndex->contracts(Func);
      Cleanups = CalleeIndex->cleanupContracts(Func);
    }
    if (CurrentImg && !Metadata.Cxx &&
        (Metadata.Personality == ExceptionPersonality::ExceptHandler3 ||
         Metadata.Personality == ExceptionPersonality::ExceptHandler4))
      Func.RegistrationStates = analyzeCheckedX86SEHStates(
          *CurrentImg, Func, Stacks ? &*Stacks : nullptr,
          LocalUnwinds ? &*LocalUnwinds : nullptr,
          SEHControls ? &*SEHControls : nullptr, CalleeIndex);
    else if (CheckCalls)
      Func.RegistrationStates = analyzeCheckedX86CxxStates(
          *CurrentImg, Func, Callees ? &*Callees : nullptr,
          Cleanups ? &*Cleanups : nullptr, Stacks ? &*Stacks : nullptr,
          LocalUnwinds ? &*LocalUnwinds : nullptr,
          SEHControls ? &*SEHControls : nullptr, CalleeIndex);
    else
      Func.RegistrationStates = analyzeRegistrationStates(
          Func,
          CurrentImg && CurrentImg->DynInfo.SecurityCookieRVA
              ? CurrentImg->Base + CurrentImg->DynInfo.SecurityCookieRVA
              : 0,
          0, CheckCalls && Callees ? &*Callees : nullptr,
          CheckCalls && Cleanups ? &*Cleanups : nullptr,
          Stacks ? &*Stacks : nullptr, LocalUnwinds ? &*LocalUnwinds : nullptr,
          SEHControls ? &*SEHControls : nullptr);
    if (Stacks)
      Func.RegistrationStates->CalleeStacks = std::move(*Stacks);
    if (CurrentImg && !SEHControls) {
      Func.RegistrationStates->Complete = false;
      Func.RegistrationStates->SEHStateStoresComplete = false;
      Func.RegistrationStates->SEHStateStores.clear();
      Func.RegistrationStates->SEHInvocationExitsComplete = false;
      Func.RegistrationStates->Diagnostics.push_back(
          "SEH physical-control proof budget exhausted");
    }
    if (CurrentImg && !LocalUnwinds) {
      Func.RegistrationStates->Complete = false;
      Func.RegistrationStates->Diagnostics.push_back(
          "registration runtime-call proof budget exhausted");
    }
    if (CheckCalls && (!Callees || !Cleanups))
      Func.RegistrationStates->Diagnostics.push_back(
          "registration callee proof budget exhausted");
  }

  std::map<va_t, LowBlock *> BlocksByAddress;
  std::map<int, LowBlock *> BlocksById;
  std::map<int, const RegistrationBlockState *> StatesByBlock;
  if (Func.RegistrationStates)
    for (const auto &State : Func.RegistrationStates->Blocks)
      StatesByBlock.emplace(State.BlockId, &State);
  for (LowBlock &Block : Func.Blocks) {
    BlocksByAddress.emplace(Block.StartAddr, &Block);
    BlocksById.emplace(Block.Id, &Block);
  }
  auto TargetBlockId = [&](va_t TargetVA) {
    auto It = BlocksByAddress.upper_bound(TargetVA);
    if (It != BlocksByAddress.begin()) {
      const LowBlock &Block = *std::prev(It)->second;
      if (TargetVA < Block.EndAddr)
        return Block.Id;
    }
    return -1;
  };
  std::set<std::tuple<int, va_t, ExceptionalEdgeKind, uint32_t, int32_t, va_t>>
      Edges;
  size_t RegistrationEdgeWork = 0;
  bool RegistrationEdgesExhausted = false;
  const char *RegistrationEdgeFailure =
      "registration exceptional-edge expansion budget exhausted";
  auto ChargeRegistrationEdge = [&](size_t Amount = 1) {
    if (!Metadata.Registration)
      return true;
    if (Amount > limits::kMaxRegistrationEHStateWork - RegistrationEdgeWork) {
      RegistrationEdgesExhausted = true;
      return false;
    }
    RegistrationEdgeWork += Amount;
    return true;
  };
  auto RejectExhaustedRegistrationEdges = [&] {
    if (!RegistrationEdgesExhausted)
      return false;
    for (LowBlock &Block : Func.Blocks) {
      Block.ExceptionalSuccs.clear();
      Block.ExceptionalPreds.clear();
    }
    Func.RegistrationStates->Complete = false;
    Func.RegistrationStates->RegistrationLifetimeComplete = false;
    Func.RegistrationStates->Blocks.clear();
    Func.RegistrationStates->Diagnostics.push_back(RegistrationEdgeFailure);
    return true;
  };
  auto AppendEdge = [&](LowBlock &Source, const ExceptionalEdge &Edge) {
    Source.ExceptionalSuccs.push_back(Edge);
    if (auto It = BlocksById.find(Edge.BlockId); It != BlocksById.end()) {
      ExceptionalEdge Pred = Edge;
      Pred.BlockId = Source.Id;
      It->second->ExceptionalPreds.push_back(Pred);
    }
  };
  auto AddEdge = [&](LowBlock &Source, va_t TargetVA, ExceptionalEdgeKind Kind,
                     uint32_t Region, int32_t State,
                     va_t SourceVA = InvalidVA) {
    if (TargetVA == 0 || !ChargeRegistrationEdge() ||
        !Edges.emplace(Source.Id, TargetVA, Kind, Region, State, SourceVA)
             .second)
      return;
    ExceptionalEdge Edge;
    Edge.BlockId = TargetBlockId(TargetVA);
    Edge.TargetVA = TargetVA;
    Edge.Kind = Kind;
    Edge.ExplicitContext = {Region, State};
    Edge.SourceVA = SourceVA;
    AppendEdge(Source, Edge);
  };
  auto ForProtectedBlocks = [&](const ExceptionAddressRange &Range, auto &&Fn) {
    for (LowBlock &Block : Func.Blocks)
      if (Block.StartAddr < Range.End && Block.EndAddr > Range.Begin)
        Fn(Block);
  };

  if (Metadata.SEH) {
    for (size_t I = 0; I < Metadata.SEH->Scopes.size(); ++I) {
      const SEHScopeRecord &Scope = Metadata.SEH->Scopes[I];
      const std::optional<ExceptionAddressRange> SemanticRange =
          getSemanticSEHGuardedRange(
              Scope, CurrentImg ? CurrentImg->Arch : Arch::Unknown, Metadata);
      if (!SemanticRange)
        continue;
      ForProtectedBlocks(*SemanticRange, [&](LowBlock &Block) {
        switch (Scope.Kind) {
        case SEHScopeKind::Filter:
          AddEdge(Block, Scope.FilterOrFinallyVA,
                  ExceptionalEdgeKind::SEHFilter, static_cast<uint32_t>(I), -1);
          AddEdge(Block, Scope.HandlerVA, ExceptionalEdgeKind::SEHHandler,
                  static_cast<uint32_t>(I), -1);
          break;
        case SEHScopeKind::CatchAll:
          AddEdge(Block, Scope.HandlerVA, ExceptionalEdgeKind::SEHHandler,
                  static_cast<uint32_t>(I), -1);
          break;
        case SEHScopeKind::Finally:
          AddEdge(Block, Scope.FilterOrFinallyVA,
                  ExceptionalEdgeKind::SEHFinally, static_cast<uint32_t>(I),
                  -1);
          break;
        }
      });
    }
  }

  if (Metadata.Cxx) {
    const CxxExceptionInfo &Cxx = *Metadata.Cxx;
    std::optional<std::vector<int32_t>> NextCleanup;
    std::map<const std::vector<int32_t> *, std::vector<ExceptionalEdge>>
        SharedCleanupEdges;
    const auto CleanupEdges = [&](const std::vector<int32_t> &Levels)
        -> const std::vector<ExceptionalEdge> * {
      auto Found = SharedCleanupEdges.find(&Levels);
      if (Found != SharedCleanupEdges.end())
        return &Found->second;
      if (!NextCleanup) {
        if (!ChargeRegistrationEdge(Cxx.UnwindMap.size() + Cxx.IPMap.size() +
                                    Cxx.TryBlocks.size() + 1))
          return nullptr;
        if (!Cxx.hasValidStateGraph()) {
          RegistrationEdgesExhausted = true;
          RegistrationEdgeFailure =
              "registration exceptional-edge state graph is invalid";
          return nullptr;
        }
        NextCleanup.emplace(Cxx.UnwindMap.size(), -1);
        // Valid transitions only point to older states. Skip empty suffixes
        // once, instead of walking thousands of empty entries for each level.
        for (size_t I = 0; I != Cxx.UnwindMap.size(); ++I) {
          const auto &Action = Cxx.UnwindMap[I];
          (*NextCleanup)[I] = Action.ActionVA ? int32_t(I)
                              : Action.ToState < 0
                                  ? -1
                                  : (*NextCleanup)[Action.ToState];
        }
      }
      std::map<va_t, size_t> TargetIndices;
      std::vector<std::vector<ExceptionalEdgeContext>> Contexts;
      std::vector<ExceptionalEdge> Pattern;
      for (int32_t State : Levels) {
        if (!ChargeRegistrationEdge())
          return nullptr;
        if (State < 0 || size_t(State) >= NextCleanup->size())
          continue;
        for (int32_t Walk = (*NextCleanup)[State]; Walk >= 0;) {
          if (!ChargeRegistrationEdge(1 + std::bit_width(TargetIndices.size())))
            return nullptr;
          const auto &Action = Cxx.UnwindMap[Walk];
          auto [It, Inserted] =
              TargetIndices.emplace(Action.ActionVA, Pattern.size());
          if (Inserted) {
            Pattern.emplace_back(TargetBlockId(Action.ActionVA),
                                 Action.ActionVA,
                                 ExceptionalEdgeKind::CxxCleanup);
            Contexts.emplace_back();
          }
          Contexts[It->second].push_back({uint32_t(Walk), State});
          Walk = Action.ToState < 0 ? -1 : (*NextCleanup)[Action.ToState];
        }
      }
      for (size_t I = 0; I != Pattern.size(); ++I) {
        auto &Values = Contexts[I];
        // Charge sorting, storage and the content digest once per owning
        // domain. Publishing a reference at each source is charged below.
        if (!ChargeRegistrationEdge(Values.size() *
                                    (3 + std::bit_width(Values.size()))))
          return nullptr;
        if (Values.size() == 1)
          Pattern[I].ExplicitContext = Values.front();
        else
          Pattern[I].SharedContexts =
              std::make_shared<const ExceptionalEdgeContextDomain>(
                  std::move(Values));
      }
      return &SharedCleanupEdges.emplace(&Levels, std::move(Pattern))
                  .first->second;
    };
    const bool SyncARM64 =
        Cxx.IsSynchronous && CurrentImg && CurrentImg->Arch == Arch::AArch64 &&
        Cxx.NativeEncoding == CxxExceptionInfo::Encoding::FH3;
    // A separated catch has its own activation. The dispatch in the
    // invoking frame searches the enclosing tries and runs their cleanups.
    const int32_t Floor = SyncARM64 && Cxx.IsCatchFunclet && Cxx.IsSeparated
                              ? coff_loader::msvcCxxPart(Cxx, Func.Entry).Floor
                              : -1;
    auto AddCxxEdges = [&](LowBlock &Block, va_t IP, va_t SourceVA) {
      const int32_t State = coff_loader::msvcCxxStateAt(Cxx, IP);
      if (State < 0 || State < Floor ||
          State >= static_cast<int32_t>(Cxx.UnwindMap.size()))
        return;

      const CxxUnwindAction &Cleanup = Cxx.UnwindMap[State];
      if (Cleanup.ActionVA != 0)
        AddEdge(Block, Cleanup.ActionVA, ExceptionalEdgeKind::CxxCleanup,
                static_cast<uint32_t>(State), State, SourceVA);

      for (size_t I = 0; I < Cxx.TryBlocks.size(); ++I) {
        const CxxTryBlock &Try = Cxx.TryBlocks[I];
        if (!coff_loader::msvcCxxTryMeets(Try, State, Floor))
          continue;
        for (const CxxCatchHandler &Catch : Try.Handlers)
          AddEdge(Block, Catch.HandlerVA, ExceptionalEdgeKind::CxxCatch,
                  static_cast<uint32_t>(I), State, SourceVA);
      }
    };
    for (LowBlock &Block : Func.Blocks) {
      if (RegistrationEdgesExhausted)
        break;
      if (Metadata.Registration) {
        if (!Func.RegistrationStates)
          continue;
        auto It = StatesByBlock.find(Block.Id);
        if (It == StatesByBlock.end() || !It->second->CanDispatch)
          continue;
        const auto &StateFacts = *It->second;
        const auto &Levels = StateFacts.levels();
        if (StateFacts.SharedLevels) {
          const auto *Pattern = CleanupEdges(Levels);
          if (!Pattern || !ChargeRegistrationEdge(Pattern->size()))
            break;
          Block.ExceptionalSuccs.reserve(Block.ExceptionalSuccs.size() +
                                         Pattern->size());
          for (const auto &Edge : *Pattern)
            AppendEdge(Block, Edge);
        } else {
          for (int32_t State : Levels) {
            if (!ChargeRegistrationEdge())
              break;
            int32_t Walk = State;
            for (size_t Step = 0; Step < Cxx.UnwindMap.size(); ++Step) {
              if (!ChargeRegistrationEdge())
                break;
              if (Walk < 0 || size_t(Walk) >= Cxx.UnwindMap.size())
                break;
              const CxxUnwindAction &Cleanup = Cxx.UnwindMap[Walk];
              AddEdge(Block, Cleanup.ActionVA, ExceptionalEdgeKind::CxxCleanup,
                      static_cast<uint32_t>(Walk), State);
              Walk = Cleanup.ToState;
            }
          }
        }
        // Searches carry their exact originating level already. Re-scanning
        // an entire unknown level domain for an empty search set adds no edge.
        for (const auto &Search : StateFacts.CxxSearches) {
          if (!ChargeRegistrationEdge(1 + std::bit_width(Levels.size())))
            break;
          if (!std::binary_search(Levels.begin(), Levels.end(), Search.Level) ||
              Search.TryIndex >= Cxx.TryBlocks.size())
            continue;
          const CxxTryBlock &Try = Cxx.TryBlocks[Search.TryIndex];
          for (const CxxCatchHandler &Catch : Try.Handlers) {
            if (!ChargeRegistrationEdge())
              break;
            AddEdge(Block, Catch.HandlerVA, ExceptionalEdgeKind::CxxCatch,
                    Search.TryIndex, Search.Level);
          }
        }
        continue;
      }
      if (SyncARM64 ||
          (Cxx.IsSynchronous && CurrentImg && CurrentImg->Arch == Arch::X64)) {
        // An IP-map boundary can be inside an x64 instruction. On ARM64
        // the last entry can be a throw in the parent, followed by a
        // call-free catch with no entry of its own. Looking up the block
        // start would then give that catch a dispatch edge to itself.
        for (const LowInstructionBoundary &Insn : Block.InstructionBoundaries)
          if (Insn.Control == LowInstructionControl::Call && Insn.Size &&
              Insn.Address <= InvalidVA - Insn.Size)
            AddCxxEdges(Block,
                        coff_loader::msvcCxxCallIP(CurrentImg->Arch,
                                                   Insn.Address, Insn.Size),
                        Insn.Address);
      } else {
        AddCxxEdges(Block, Block.StartAddr, InvalidVA);
      }
    }
  }
  if (RejectExhaustedRegistrationEdges())
    return;

  // x86-32 registration chain.  This table is indexed by the try level the
  // frame holds rather than by address, so a scope guards exactly those blocks
  // that run while its level is current, and the recovered stores are the only
  // record of which those are.  Nesting is by level, not by containment: when
  // an exception arrives the runtime offers it to the current level's scope and
  // then to each enclosing one in turn, so every scope on that chain gets an
  // edge and not just the innermost.
  if (Metadata.Registration && Func.RegistrationStates &&
      !Metadata.Registration->Scopes.empty()) {
    const RegistrationChainInfo &Chain = *Metadata.Registration;
    const size_t ScopeCount = Chain.Scopes.size();
    for (LowBlock &Block : Func.Blocks) {
      if (RegistrationEdgesExhausted)
        break;
      auto It = StatesByBlock.find(Block.Id);
      if (It == StatesByBlock.end() || !It->second->CanDispatch)
        continue;
      for (int32_t Level : It->second->levels()) {
        if (!ChargeRegistrationEdge())
          break;
        // The scope count bounds the walk even for manually supplied cycles.
        for (size_t Step = 0; Step < ScopeCount; ++Step) {
          if (!ChargeRegistrationEdge())
            break;
          if (Level < 0 || static_cast<size_t>(Level) >= ScopeCount)
            break;
          const RegistrationScopeRecord &Scope = Chain.Scopes[Level];
          const uint32_t Region = static_cast<uint32_t>(Level);
          if (Scope.IsFinally) {
            AddEdge(Block, Scope.HandlerVA, ExceptionalEdgeKind::SEHFinally,
                    Region, Level);
          } else {
            AddEdge(Block, Scope.FilterVA, ExceptionalEdgeKind::SEHFilter,
                    Region, Level);
            AddEdge(Block, Scope.HandlerVA, ExceptionalEdgeKind::SEHHandler,
                    Region, Level);
          }
          Level = Scope.EnclosingLevel;
        }
      }
    }
  }
  if (RejectExhaustedRegistrationEdges())
    return;

  // Itanium.  A Rust frame is deliberately not walked separately: its landing
  // pads are a reclassification of these same call sites (or, on MSVC targets,
  // of the `Cxx` maps handled above), so reading both would double every edge.
  if (Metadata.Itanium && Metadata.Itanium->IsCallSiteAddressForm) {
    const ItaniumEHInfo &Itanium = *Metadata.Itanium;
    // Personality alone does not specify compiler fault policy. With
    // -fnon-call-exceptions a division or a load can share an LSDA row
    // with a later call across a conditional branch.
    std::map<const LowBlock *, bool> Raises;
    const auto MayRaise = [&](const LowBlock *Block) {
      auto [It, Fresh] = Raises.try_emplace(Block, true);
      if (Fresh && CurrentImg) {
        const auto Failed = [&](const std::set<va_t> &Addresses) {
          const auto A = Addresses.lower_bound(Block->StartAddr);
          return A != Addresses.end() && *A < Block->EndAddr;
        };
        It->second =
            Failed(DecodeFailureAddresses) ||
            Failed(UnsupportedInstructionAddresses) ||
            !raisesNothing(*Block, StackFrameModel(*CurrentImg, Func.Entry));
      }
      return It->second;
    };
    auto FindAction = [&](uint64_t Offset) -> const ItaniumAction * {
      for (const ItaniumAction &Action : Itanium.Actions)
        if (Action.TableOffset == Offset)
          return &Action;
      return nullptr;
    };
    for (size_t I = 0; I < Itanium.CallSites.size(); ++I) {
      const ItaniumCallSite &Site = Itanium.CallSites[I];
      // A zero landing pad is how the table spells "no local handler": the
      // exception leaves the frame instead of entering it, so there is no edge.
      if (Site.LandingPadVA == 0)
        continue;

      // One clause per distinct (kind, filter) the chain names.  A chain that
      // repeats a kind describes one pad entry, not several.
      llvm::SmallVector<std::pair<ExceptionalEdgeKind, int32_t>, 4> Clauses;
      auto AddClause = [&](ExceptionalEdgeKind Kind, int64_t Filter) {
        auto Clause = std::make_pair(Kind, static_cast<int32_t>(Filter));
        if (std::find(Clauses.begin(), Clauses.end(), Clause) == Clauses.end())
          Clauses.push_back(Clause);
      };
      if (!Site.FirstActionOffset) {
        // The ABI defines a landing pad with no action record as an
        // unconditional cleanup, which is the shape every destructor-only
        // frame has.
        AddClause(ExceptionalEdgeKind::ItaniumCleanupPad, 0);
      } else {
        std::optional<uint64_t> Offset = Site.FirstActionOffset;
        // The chain is a linked list inside a table the decoder already
        // bounded, so a step budget of the action count both terminates a
        // cycle and cannot cut a well-formed chain short.
        for (size_t Step = 0; Offset && Step <= Itanium.Actions.size();
             ++Step) {
          const ItaniumAction *Action = FindAction(*Offset);
          if (!Action)
            break;
          AddClause(Action->isCleanup() ? ExceptionalEdgeKind::ItaniumCleanupPad
                    : Action->isCatch() ? ExceptionalEdgeKind::ItaniumCatchPad
                                        : ExceptionalEdgeKind::ItaniumSpecPad,
                    Action->TypeFilter);
          Offset = Action->NextActionOffset;
        }
      }
      llvm::SmallVector<LowBlock *, 8> Protected;
      ForProtectedBlocks(Site.GuardedRange,
                         [&](LowBlock &Block) { Protected.push_back(&Block); });
      // Do not propagate the caller's restored registers from a
      // non-raising epilogue to the handler. Retain an entire row if no
      // operation in it explains the landing pad.
      if (Protected.size() > 1 && llvm::any_of(Protected, MayRaise))
        llvm::erase_if(Protected,
                       [&](const LowBlock *Block) { return !MayRaise(Block); });
      for (LowBlock *Block : Protected)
        for (const auto &[Kind, Filter] : Clauses)
          AddEdge(*Block, Site.LandingPadVA, Kind, static_cast<uint32_t>(I),
                  Filter);
    }
  }

  // Delphi.  A `TExcFrame` has no scope table and no per-scope range: one
  // frame guards one region, which runs from the instruction that linked the
  // record onto the chain up to the descriptor.  The descriptor bounds it
  // because Delphi lays the dispatch code and the handler bodies out after the
  // guarded body — the same layout the decoder already reads the arms from.
  if (Metadata.Delphi) {
    const DelphiFrameInfo &Delphi = *Metadata.Delphi;
    ExceptionAddressRange Guarded;
    Guarded.Begin = Metadata.CodeRange.contains(Delphi.ChainInstallVA)
                        ? Delphi.ChainInstallVA
                        : Metadata.CodeRange.Begin;
    Guarded.End = Metadata.CodeRange.contains(Delphi.DescriptorVA) &&
                          Delphi.DescriptorVA > Guarded.Begin
                      ? Delphi.DescriptorVA
                      : Metadata.CodeRange.End;
    if (Guarded.isValid())
      ForProtectedBlocks(Guarded, [&](LowBlock &Block) {
        switch (Delphi.Kind) {
        case DelphiHandlerKind::Finally:
          AddEdge(Block, Delphi.FinallyBodyVA,
                  ExceptionalEdgeKind::DelphiFinally, 0, -1);
          break;
        case DelphiHandlerKind::AnyException:
        case DelphiHandlerKind::AutoException:
          AddEdge(Block, Delphi.ExceptBodyVA, ExceptionalEdgeKind::DelphiExcept,
                  0, -1);
          break;
        case DelphiHandlerKind::OnException:
          for (size_t I = 0; I < Delphi.OnExceptions.size(); ++I)
            AddEdge(Block, Delphi.OnExceptions[I].HandlerVA,
                    ExceptionalEdgeKind::DelphiOnException,
                    static_cast<uint32_t>(I), -1);
          break;
        case DelphiHandlerKind::Unknown:
          break;
        }
      });
  }

  // Delphi on x86-64, where the frame does carry a scope table and so names
  // the exact range each handler guards.
  if (Metadata.DelphiScopes) {
    const std::vector<DelphiScopeRecord> &Scopes =
        Metadata.DelphiScopes->Scopes;
    for (size_t I = 0; I < Scopes.size(); ++I) {
      const DelphiScopeRecord &Scope = Scopes[I];
      ForProtectedBlocks(Scope.GuardedRange, [&](LowBlock &Block) {
        switch (Scope.Kind) {
        case DelphiScopeKind::Finally:
          AddEdge(Block, Scope.TargetVA, ExceptionalEdgeKind::DelphiFinally,
                  static_cast<uint32_t>(I), -1);
          break;
        case DelphiScopeKind::SafecallCatch:
        case DelphiScopeKind::CatchAll:
          AddEdge(Block, Scope.TargetVA, ExceptionalEdgeKind::DelphiExcept,
                  static_cast<uint32_t>(I), -1);
          break;
        case DelphiScopeKind::OnException:
          for (size_t J = 0; J < Scope.OnExceptions.size(); ++J)
            AddEdge(Block, Scope.OnExceptions[J].HandlerVA,
                    ExceptionalEdgeKind::DelphiOnException,
                    static_cast<uint32_t>(I), static_cast<int32_t>(J));
          break;
        }
      });
    }
  }

  // Go.  The runtime resumes a panicking frame at `deferreturn` to run what
  // the frame deferred, so that address is entered without any branch reaching
  // it.  The sites that can start that transfer are the ones that register a
  // defer and the ones that raise, which is what the frame's own metadata
  // names; a `recover` site gets no edge here because recovery resumes the
  // frame that deferred rather than the deferred frame the call sits in.
  if (Metadata.Go && Metadata.Go->DeferReturnOffset) {
    va_t DeferReturn =
        Metadata.CodeRange.Begin + *Metadata.Go->DeferReturnOffset;
    if (Metadata.CodeRange.contains(DeferReturn)) {
      auto AddGoEdge = [&](va_t SiteVA) {
        if (LowBlock *Block = Func.blockFor(SiteVA))
          AddEdge(*Block, DeferReturn, ExceptionalEdgeKind::GoDeferReturn, 0,
                  -1);
      };
      for (const GoDeferSite &Defer : Metadata.Go->Defers)
        AddGoEdge(Defer.CallVA);
      for (const GoPanicSite &Panic : Metadata.Go->Panics)
        AddGoEdge(Panic.CallVA);
    }
  }
}

void CFGBuilder::dropUnenteredSEHHandlers(LowFunc &Func) {
  if (!Func.ExceptionMetadata || !Func.ExceptionMetadata->SEH ||
      Func.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete)
    return;
  // Only the unwinder enters a handler that no branch leads to, and only from
  // the code its rows guard. A dropped handler can hold the guarded code of
  // another one, so ask again.
  for (;;) {
    std::vector<va_t> Unentered;
    for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes) {
      const va_t Handler = Scope.HandlerVA;
      if (Scope.Kind == SEHScopeKind::Finally || Handler == Func.Entry ||
          !PersistentCFGRoots.count(Handler) || OrdinaryCFGRoots.count(Handler))
        continue;
      const LowBlock *Block = Func.blockFor(Handler);
      if (Block && Block->StartAddr == Handler &&
          Block->ExceptionalPreds.empty())
        Unentered.push_back(Handler);
    }
    if (Unentered.empty())
      return;
    for (va_t Handler : Unentered) {
      PersistentCFGRoots.erase(Handler);
      DurableCFGRoots.erase(Handler);
    }
    rebuildBlocks(Func);
  }
}

} // namespace neverd
