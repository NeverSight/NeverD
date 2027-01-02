//===- ThumbByteArguments.cpp - Narrow Thumb source inputs ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ThumbByteArguments.h"

#include "ThumbSourceCalls.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"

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
  if (!visitDirectThumbCalls(
          Img, [&](va_t Target) { return Targets.count(Target) != 0; },
          [&](va_t Target, const LowBlock &B, size_t I) {
            for (auto &Role : Targets.at(Target))
              observeThumbInput(llvm::ArrayRef(B.Ops).take_front(I), Role);
          }))
    return;
  for (auto &[Target, Inputs] : Targets)
    for (auto &Role : Inputs)
      if (Role.Loaded && !Role.Rejected)
        Role.Parameter->Type = NdType::makeInt(1, false);
}

} // namespace neverd::pipeline_detail
