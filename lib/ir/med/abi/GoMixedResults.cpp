//===- GoMixedResults.cpp - Registered and stack-passed Go results --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Project an authenticated ABIInternal stack aggregate through the caller's
/// output buffer, alongside its independently returned register values.
///
//===----------------------------------------------------------------------===//

#include "GoResultValues.h"
#include "MedABIPassDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedGoResults.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd {

using go_result_detail::addressAt;
using go_result_detail::FreshValues;
using go_result_detail::isCall;

MedFunc goMixedResultDeclaration(Arch A, const GoMixedResultLayout &Layout) {
  MedFunc Declaration;
  const uint16_t Word = getTargetRegInfo(A).PointerSize;
  const auto Registers = goIntegerArgumentRegisters(A);
  const size_t Count = Layout.RegisterInputs.size();
  for (size_t I = 0; I <= Count; ++I) {
    MedVar P;
    P.Kind = MedVar::Param;
    P.TheArch = A;
    P.Id = I;
    P.Size = Word;
    P.RegOff = Registers[I];
    Declaration.Params.push_back(P);
    const bool Pointer = I == Count || Layout.PointerInputs[I];
    Declaration.TypedParams.push_back(
        {I == Count ? "result_buffer" : P.display(),
         Pointer ? NdType::makePtr() : NdType::makeInt(Word, false)});
  }
  Declaration.ReturnsNoValue = Layout.RegisterResults.empty();
  Declaration.ReturnType =
      Declaration.ReturnsNoValue
          ? NdType::makeVoid()
          : NdType::makeInt(Layout.RegisterResults.front(), false);
  if (Layout.RegisterResults.size() > 1)
    for (size_t I = 0; I < Layout.RegisterResults.size(); ++I)
      Declaration.MultiReturn.push_back(
          {Registers[I], Layout.RegisterResults[I], false});
  return Declaration;
}

namespace {

std::string projectMixedResultBody(MedFunc &Func, Arch A,
                                   const GoMixedResultLayout &Layout) {
  const auto &TRI = getTargetRegInfo(A);
  const auto Registers = goIntegerArgumentRegisters(A);
  const uint16_t Word = TRI.PointerSize;
  FreshValues Fresh(Func);
  if (Func.Blocks.empty())
    return "Go mixed-result body has no entry";
  std::optional<MedVar> EntryStack;
  for (const MedOp &Op : Func.Blocks.front().Ops)
    if (med_calling_conv_detail::isEntryLiveInCopy(Op, TRI.StackPointer)) {
      EntryStack = Op.Output;
      break;
    }
  if (!EntryStack)
    return "Go mixed-result body lacks its entry stack pointer";
  std::vector<MedVar> Params;
  MedFunc Declaration = goMixedResultDeclaration(A, Layout);
  const size_t Count = Layout.RegisterInputs.size();
  for (const MedVar &P : Func.Params)
    if (!llvm::is_contained(Registers.take_front(Count), P.RegOff))
      return "inferred input registers disagree with the authenticated Go "
             "layout";
  for (size_t I = 0; I <= Count; ++I) {
    const auto Found = llvm::find_if(
        Func.Params, [&](const MedVar &P) { return P.RegOff == Registers[I]; });
    MedVar P;
    if (Found != Func.Params.end()) {
      P = *Found;
    } else {
      // An unread native argument still has its source ordinal. The buffer
      // occupies the next source parameter, free in this signature.
      P = Fresh.temporary(A, Word);
      P.Kind = MedVar::Param;
      P.RegOff = Registers[I];
    }
    Params.push_back(P);
  }
  Func.Params = std::move(Params);
  Func.TypedParams = std::move(Declaration.TypedParams);
  const MedVar Buffer = Func.Params.back();
  Func.ReturnsNoValue = Declaration.ReturnsNoValue;
  Func.CallersReadIntegerResult = !Declaration.ReturnsNoValue;
  Func.CallersReadFloatResult = false;
  Func.UnsetRecordFieldsUnread = false;
  Func.ReturnType = std::move(Declaration.ReturnType);
  Func.MultiReturn = std::move(Declaration.MultiReturn);
  for (MedBlock &Block : Func.Blocks) {
    if (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::RETURN)
      continue;
    const MedOp &Ret = Block.Ops.back();
    const va_t Addr = Ret.Addr;
    if (Ret.IsTailCall)
      return "tail transfer of a Go mixed-result frame has no proven buffer";
    // The original callee stores in CFA-relative frame storage, including
    // dynamic element writes. Export exactly the object's bytes on a
    // normal return. Register inputs spill beyond this interval.
    std::vector<MedOp> Copies;
    for (uint32_t Offset = 0; Offset < Layout.StackResultBytes;
         Offset += Word) {
      MedOp Load;
      Load.Opcode = NdOp::LOAD;
      Load.Addr = Addr;
      Load.Output = Fresh.temporary(A, Word);
      Load.addInput(addressAt(*EntryStack,
                              goStackArgumentLayout(A).EntryStackBase + Offset,
                              Addr, A, Fresh, Copies));
      Copies.push_back(Load);
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.Addr = Addr;
      Store.addInput(addressAt(Buffer, Offset, Addr, A, Fresh, Copies));
      Store.addInput(Load.Output);
      Copies.push_back(Store);
    }
    Block.Ops.insert(Block.Ops.end() - 1, Copies.begin(), Copies.end());
  }
  return {};
}

} // namespace

bool projectGoMixedResults(MedFunc &Func, Arch A,
                           const GoMixedResultLayout *Own,
                           const std::map<uint32_t, GoMixedResultLayout> &Sites,
                           std::string &Why) {
  if ((!Own || Func.GoStackResultBuffer) && Sites.empty())
    return true;
  const auto Refuse = [&](const char *Reason) {
    Why = Reason;
    return false;
  };
  const auto Registers = goIntegerArgumentRegisters(A);
  const auto &TRI = getTargetRegInfo(A);
  const uint16_t Word = TRI.PointerSize;
  FreshValues Fresh(Func);
  // Register-result extracts insert operations after a call. Preserve every
  // recovered call's index, including ones with no source call-site ID.
  std::map<std::pair<int, int>, MedCallInfo *> OriginalInfos;
  for (MedCallInfo &Info : Func.CallInfos)
    OriginalInfos.emplace(std::pair{Info.BlockId, Info.OpIdx}, &Info);
  std::map<int, std::vector<MedCallInfo *>> ByOrder;
  std::map<uint32_t, MedCallInfo *> Infos;
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (!isCall(Op))
        continue;
      const auto Found = OriginalInfos.find({Block.Id, static_cast<int>(I)});
      MedCallInfo *Info =
          Found == OriginalInfos.end() ? nullptr : Found->second;
      ByOrder[Block.Id].push_back(Info);
      if (Info && Op.CallSiteId)
        Infos.emplace(Op.CallSiteId, Info);
    }
  if (!Sites.empty()) {
    size_t Budget = limits::ir::kSourceCallReturnReadWork;
    const auto Stacks = sourceCallStackPointers(Func, A, Budget);
    std::map<uint32_t, GoCallShape> Shapes;
    for (MedBlock &Block : Func.Blocks)
      for (MedOp &Op : Block.Ops) {
        const auto Site = Sites.find(Op.CallSiteId);
        if (!isCall(Op) || Site == Sites.end())
          continue;
        const GoMixedResultLayout &Layout = Site->second;
        const size_t Count = Layout.RegisterInputs.size();
        const auto Stack = Stacks.find(&Op);
        const auto CallInfo = Infos.find(Op.CallSiteId);
        if (Op.IsTailCall || Stack == Stacks.end() || CallInfo == Infos.end())
          return Refuse("Go mixed-result call lacks an ordinary proven stack "
                        "pointer or call record");
        MedCallInfo &Info = *CallInfo->second;
        if (Info.Args.size() < Count)
          return Refuse("Go mixed-result call lacks a proven input register");
        Info.Args.resize(Count);
        if (llvm::any_of(Info.Args, [](const MedVar &Arg) {
              return Arg.Kind == MedVar::Unspecified || !Arg.Size;
            }))
          return Refuse(
              "Go mixed-result call has an unspecified input register");
        Info.Args.push_back(Stack->second);
        Info.IntegerRegisterArgCount = Count + 1;
        Info.FloatingRegisterArgCount = 0;
        Info.StackArgumentOffsets.clear();
        Info.ArgReadBytes.clear();
        Info.ArgumentsFromPrototype = true;
        Op.NumInputs = 1;
        for (const MedVar &Arg : Info.Args)
          Op.addInput(Arg);
        Op.CalleeRegisterArgs = Count + 1;
        Op.CalleeVectorArgs = 0;
        Op.CalleeStackArgs = 0;
        Op.ExactPointerInputs |= uint64_t{1} << (Count + 1);
        if (Layout.RegisterResults.empty() && Op.Output.Size) {
          const MedVar Result = Op.Output;
          for (const MedBlock &Reader : Func.Blocks) {
            for (const MedOp &Read : Reader.Ops)
              if (!Read.Dead &&
                  llvm::is_contained(
                      llvm::ArrayRef(Read.Inputs).take_front(Read.NumInputs),
                      Result))
                return Refuse("a call returning only a Go stack result has a "
                              "live register use");
            for (const PhiNode &Phi : Reader.Phis)
              if (llvm::any_of(Phi.Args, [&](const auto &In) {
                    return In.second == Result;
                  }))
                return Refuse("a call returning only a Go stack result has a "
                              "live register join");
          }
          Op.Output = {};
        }
        if (!Layout.RegisterResults.empty() && !Op.Output.Size &&
            !Op.RegisterReturnFields)
          Op.Output = Fresh.registerValue(A, Registers.front(), Word);
        if (Layout.RegisterResults.size() > 1) {
          GoCallShape Shape;
          Shape.Last = static_cast<int>(Layout.RegisterResults.size()) - 1;
          Shape.Widths.append(Layout.RegisterResults.begin(),
                              Layout.RegisterResults.end());
          Shapes.emplace(Op.CallSiteId, std::move(Shape));
        } else if (Op.RegisterReturnFields)
          return Refuse("observed register results exceed the authenticated Go "
                        "declaration");
        MedFunc Declaration = goMixedResultDeclaration(A, Layout);
        std::vector<TypeRef> Params;
        for (const auto &P : Declaration.TypedParams)
          Params.push_back(P.Type);
        TypeRef Ret = Declaration.ReturnType;
        if (Layout.RegisterResults.size() == 2) {
          Ret = NdType::makeStruct({Ret, NdType::makeInt(Word, false)});
          Ret->RegisterReturnRecord = true;
        }
        Info.SourceCalleeType = NdType::makeFunc(Ret, std::move(Params));
      }
    defineGoCallResults(Func, A, Shapes);
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops) {
        if (!isCall(Op) || !Shapes.count(Op.CallSiteId))
          continue;
        if (!Op.RegisterReturnFields || Op.RegisterReturnFields->size() != 2)
          return Refuse(
              "the authenticated Go register pair is unavailable at its call");
        for (unsigned I = 0; I < 2; ++I)
          if ((*Op.RegisterReturnFields)[I].RegOff != Registers[I] ||
              (*Op.RegisterReturnFields)[I].IsFP ||
              (*Op.RegisterReturnFields)[I].Size != Word)
            return Refuse("observed registers disagree with the authenticated "
                          "Go result pair");
      }
  }
  if (Own && !Func.GoStackResultBuffer) {
    Why = projectMixedResultBody(Func, A, *Own);
    if (!Why.empty())
      return false;
  }
  for (const MedBlock &Block : Func.Blocks) {
    size_t Ordinal = 0;
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (isCall(Block.Ops[I]))
        if (MedCallInfo *Info = ByOrder[Block.Id][Ordinal++])
          Info->OpIdx = I;
  }
  Func.GoStackResultBuffer = true;
  return true;
}

} // namespace neverd
