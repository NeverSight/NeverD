//===- ThumbByteArguments.cpp - Narrow Thumb source inputs ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ThumbByteArguments.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace neverd::pipeline_detail {
namespace {
// AAPCS32 requires a word in the register even for a narrower C
// parameter. A store of a byte alone cannot establish that contract.
bool onlyConsumesLowByte(const HighFunc &F, int Parameter) {
  auto Input = [&](const HighExpr &E) {
    return E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Param &&
           E.Var.Id == Parameter;
  };
  std::vector<const HighExpr *> Work;
  walkStmts(F.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      if (E)
        Work.push_back(E.get());
    });
  });
  std::set<const HighExpr *> Seen;
  bool Read = false;
  while (!Work.empty()) {
    const auto *E = Work.back();
    Work.pop_back();
    if (!Seen.insert(E).second)
      continue;
    const bool Byte =
        E->Type && E->Type->Kind == NdTypeKind::Int && E->Type->Size == 1;
    if (Input(*E)) {
      if (!Byte || E->Var.Size != 1)
        return false;
      Read = true;
      continue;
    }
    if (Byte && E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
        E->Operands.size() == 2 && E->Operands[0] && Input(*E->Operands[0]) &&
        E->Operands[1] && E->Operands[1]->Kind == ExprKind::Const &&
        !E->Operands[1]->ConstVal) {
      Read = true;
      continue;
    }
    E->forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        Work.push_back(Child.get());
    });
  }
  return Read;
}

struct ThumbByteRole {
  HighParam *Parameter;
  bool Loaded = false;
  bool Rejected = false;
};

void observeThumbInput(llvm::ArrayRef<LowOp> Before, ThumbByteRole &Role) {
  while (!Before.empty()) {
    const auto &Set = Before.back();
    Before = Before.drop_back();
    if (Set.Opcode == NdOp::CALL || Set.Opcode == NdOp::INDIR_CALL ||
        Set.Opcode == NdOp::INTRINSIC)
      break;
    if (!Set.Output.isReg() || Set.Output.Offset != Role.Parameter->RegOff)
      continue;
    if (Set.Output.Size != 4)
      break;
    if (Set.Opcode == NdOp::COPY && Set.Inputs[0].isConst() &&
        Set.Inputs[0].Offset <= UINT8_MAX &&
        !isAddressProvenance(Set.Inputs[0].Provenance))
      return;
    if (Set.Opcode != NdOp::INT_ZEXT || !Set.Inputs[0].isTemp() ||
        Set.Inputs[0].Size != 1 || Before.empty())
      break;
    const auto &Read = Before.back();
    if (Read.Opcode != NdOp::LOAD || Read.Addr != Set.Addr ||
        Read.Output != Set.Inputs[0])
      break;
    Role.Loaded = true;
    return;
  }
  Role.Rejected = true;
}

} // namespace

void refineThumbByteInputs(const BinaryImage &Img, PipelineResult &Result,
                           const DebugContext *Dbg) {
  if (Img.Arch != Arch::ARM || !Img.ARMMicrocontrollerProfile || !Img.isELF() ||
      Img.IsRelocatable || Img.ExceptionMetadata.GoModule)
    return;
  const auto Layout =
      getTargetRegInfo(Img.Arch).sourceIntegerArgumentLayout(Img.abiFormat());
  std::map<va_t, std::vector<ThumbByteRole>> Targets;
  for (size_t I = 0; I < Result.HighFuncs.size(); ++I) {
    auto &F = Result.HighFuncs[I];
    const auto &M = Result.MedFuncs[I];
    if (F.Params.empty() || F.Params.size() != M.Params.size() ||
        F.Entry != M.Entry || M.SourceTypeHint || M.SourceParametersBound ||
        F.IsVariadic || M.SkippedSSA || !M.CompleteLiftCoverage ||
        M.AnalysisOnly || M.CC != CallingConv::ARM_AAPCS ||
        Result.CallUserPrototypes.count(F.Entry) ||
        Result.CallPrototypeArguments.count(F.Entry) || Img.Entry == F.Entry ||
        Img.findExportAt(F.Entry) || Img.functionHasBytePatch(F.Entry) ||
        Img.instructionModeAt(F.Entry) != InstructionMode::Thumb)
      continue;
    for (unsigned J = 0; J < F.Params.size() && J < Layout.Registers.size();
         ++J) {
      auto &P = F.Params[J];
      if (P.RegOff != Layout.Registers[J] || P.RegOff != M.Params[J].RegOff ||
          M.Params[J].Size != 1 || !P.Type || !P.Type->SourceName.empty() ||
          P.Type->Kind != NdTypeKind::Int || P.Type->Size != Layout.SlotBytes ||
          !onlyConsumesLowByte(F, J))
        continue;
      if (Dbg)
        if (const auto D = Dbg->resolveFunction(F.Entry);
            D && D->enteredAt(F.Entry) && !D->Params.empty())
          continue;
      Targets[F.Entry].push_back({&P});
    }
  }
  if (Targets.empty())
    return;
  size_t Left = ::neverd::limits::pipeline::kSourceCallerScanBytes;
  for (const auto &S : Img.Segments)
    if (S.isExecutable()) {
      if (S.Data.size() > Left || (S.VA & 1))
        return;
      Left -= S.Data.size();
    }
  // A BL-shaped word can be literal data. Treat it as a demand for
  // confirmation, not instruction or argument evidence.
  auto Scan = [&](auto Visit) {
    for (const auto &S : Img.Segments)
      if (S.isExecutable())
        forEachDirectBranch(Img.Arch, InstructionMode::Thumb, S.Data.data(),
                            S.Data.size(), S.VA, Visit);
  };
  const auto Width = getDirectBranchLength(Img.Arch);
  auto IsCall = [&](va_t VA) {
    const auto *Bytes = Img.readVA(VA, Width);
    if (!Bytes || !Img.hasExecutableCodeOwnerRange(VA, Width) ||
        Img.instructionModeAt(VA) != InstructionMode::Thumb)
      return false;
    auto Branch = decodeDirectBranch(Img.Arch, InstructionMode::Thumb, Bytes,
                                     Width, VA, {.Calls = true});
    return Branch && Branch->TargetIsThumb;
  };
  struct Site {
    va_t Target;
    va_t Entry = InvalidVA;
    bool Found = false;
  };
  std::map<va_t, Site> Sites;
  bool Complete = true;
  Scan([&](va_t VA, va_t Target) {
    if (!Targets.count(Target))
      return;
    if (!IsCall(VA) ||
        Sites.size() >=
            ::neverd::limits::pipeline::kSourceCallerFrameBytes / Width ||
        !Sites.emplace(VA, Site{Target}).second)
      Complete = false;
  });
  if (!Complete || Sites.empty())
    return;

  // A single-function run need not discover every function. Use the
  // nearest preceding direct-call target as a possible frame start.
  // Confirm each site in that function's original LowIR basic block.
  auto Anchor = [&](va_t Address) {
    auto It = Sites.lower_bound(Address);
    if (It != Sites.end() &&
        (It->second.Entry == InvalidVA || It->second.Entry < Address))
      It->second.Entry = Address;
  };
  if (Img.Entry && Img.Entry != InvalidVA)
    Anchor(Img.Entry & ~va_t(1));
  for (const auto &S : Img.Symbols)
    if (S.IsFunc && !S.IsBoundaryGuess)
      Anchor(S.Addr & ~va_t(1));
  Scan([&](va_t VA, va_t Target) {
    if (Target <= Sites.rbegin()->first && IsCall(VA))
      Anchor(Target);
  });
  std::map<va_t, std::vector<va_t>> Frames;
  va_t Owner = InvalidVA;
  for (auto &[VA, At] : Sites) {
    if (At.Entry != InvalidVA)
      Owner = At.Entry;
    if (Owner == InvalidVA ||
        VA - Owner >= ::neverd::limits::pipeline::kSourceCallerFrameBytes ||
        Img.functionHasBytePatch(Owner) ||
        Img.instructionModeAt(Owner) != InstructionMode::Thumb ||
        !Img.hasExecutableCodeOwnerRange(Owner, VA - Owner + Width))
      return;
    At.Entry = Owner;
    Frames[Owner].push_back(VA);
    if (Frames.size() > ::neverd::limits::pipeline::kSourceCallerFrames)
      return;
  }

  Decoder Dec;
  if (!Dec.init(Img))
    return;
  Dec.readsWholeFunctions();
  CFGBuilder Builder;
  size_t Bytes = ::neverd::limits::pipeline::kSourceCallerFrameBytes;
  for (const auto &[Address, Calls] : Frames) {
    const auto F = Builder.buildIntegerFrameProof(Img, Dec, Address, "");
    if (F.AnalysisOnly || !F.hasCompleteLiftCoverage())
      return;
    for (const auto &B : F.Blocks) {
      if (B.EndAddr - B.StartAddr > Bytes)
        return;
      Bytes -= B.EndAddr - B.StartAddr;
      auto It = Sites.lower_bound(B.StartAddr);
      if (It == Sites.end() || It->first >= B.EndAddr)
        continue;
      for (const auto &[I, Op] : llvm::enumerate(B.Ops)) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        auto Pos = Sites.find(Op.Addr);
        if (Pos == Sites.end())
          continue;
        auto &At = Pos->second;
        if (At.Entry != Address || At.Found || !Op.NumInputs ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].Offset != At.Target ||
            !B.ExceptionalPreds.empty())
          return;
        At.Found = true;
        for (auto &Role : Targets.at(At.Target))
          observeThumbInput(llvm::ArrayRef(B.Ops).take_front(I), Role);
      }
    }
    for (va_t Call : Calls)
      if (!Sites.at(Call).Found)
        return;
  }
  for (auto &[Target, Inputs] : Targets)
    for (auto &Role : Inputs)
      if (Role.Loaded && !Role.Rejected)
        Role.Parameter->Type = NdType::makeInt(1, false);
}

} // namespace neverd::pipeline_detail
