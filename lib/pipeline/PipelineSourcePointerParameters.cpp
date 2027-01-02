//===- PipelineSourcePointerParameters.cpp - Forwarded pointer roles -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Refine source parameter carriers from admitted import declarations.
///
//===----------------------------------------------------------------------===//

#include "PipelineCallAbiDetail.h"
#include "PipelineLowIRDetail.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedSourceParameterUses.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/libc/LibCFixedIntegerArguments.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {
using pipeline_detail::ConstantArguments;
using pipeline_detail::ObservedArguments;

struct MessageCalls {
  // Fixed message index of a singular translation, and fixed prefix
  // (including format) of a printf-like receiver.
  std::map<va_t, unsigned> Lookups;
  std::map<va_t, unsigned> Receivers;
  std::map<va_t, unsigned> Streams;
};

bool takesStream(const libc::LibCPrintfFormat *Print) {
  return Print && Print->ParamCount >= 2 && Print->Params.front() == "FILE *";
}

using Bindings = std::map<const MedOp *, const MedCallInfo *>;

// Prove copies through private whole-word slots of a conventional frame.
// A spill must dominate every reload, including the check before a call.
// Follow only the entry and its single-predecessor successors. Reject a
// partial access, another writer, an escaped frame or unknown call. These
// edges transfer uses, never move or eliminate a memory operation.
std::map<const MedOp *, const MedOp *>
privateMessageSpills(const BinaryImage &Img, const MedFunc &F,
                     const Bindings &Calls, const MessageCalls &Imports) {
  const auto &Entry = F.Blocks.front();
  if (!Entry.Preds.empty())
    return {};
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const int64_t Word = TRI.PointerSize;
  EntryStackOffsetProof Frame(F, Img.Arch, Img.abiFormat(), F.EntryKind);
  std::map<int64_t, const MedOp *> Stores;
  std::map<const MedOp *, const MedOp *> Loads;
  int64_t Bottom = 0;
  for (const auto &B : F.Blocks) {
    if (!B.ExceptionalPreds.empty())
      return {};
    const bool Direct =
        &B == &Entry || (B.Preds.size() == 1 && B.Preds.front() == Entry.Id);
    bool Restored = false;
    for (const auto &Op : B.Ops) {
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.StackPointer &&
          !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Output == Op.Inputs[0])) {
        auto SP = Frame.offset(Op.Output);
        if (!SP)
          return {};
        if (*SP > Bottom)
          Restored = true;
        else if (&B != &Entry || Restored)
          return {};
        else
          Bottom = *SP;
      }
      if (Op.Opcode == NdOp::CALL) {
        auto At = Calls.find(&Op);
        if (At == Calls.end())
          return {};
        const auto &C = *At->second;
        if (!Imports.Lookups.count(C.TargetAddr) &&
            !Imports.Receivers.count(C.TargetAddr))
          return {};
        for (const auto &Arg : C.Args)
          if (Frame.offset(Arg))
            return {};
        continue;
      }
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
        if (Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.NumInputs != (Op.Opcode == NdOp::LOAD ? 1 : 2))
          return {};
        if (Op.Opcode == NdOp::LOAD && Op.Inputs[0].isConst())
          continue;
        auto Offset = Frame.offset(Op.Inputs[0]);
        if (!Offset || *Offset % Word)
          return {};
        if (Op.Opcode == NdOp::STORE) {
          if (&B != &Entry || Restored || *Offset < Bottom || *Offset > -Word ||
              Op.Inputs[1].Size != Word || Frame.offset(Op.Inputs[1]) ||
              !Stores.emplace(*Offset, &Op).second)
            return {};
        } else {
          if (Op.Output.Size != Word)
            return {};
          auto At = Stores.find(*Offset);
          if (At == Stores.end())
            continue;
          const auto &V = At->second->Inputs[1];
          if (!llvm::any_of(F.Params, [&](const MedVar &P) {
                return P.RegOff != kNoParamReg && P.RegOff == V.RegOff &&
                       V.SSAVer == 0 &&
                       (V.Kind == MedVar::Reg || V.Kind == MedVar::Param);
              }))
            continue;
          if (Restored || !Direct || Op.Output.Kind != MedVar::Temp)
            return {};
          Loads.emplace(&Op, At->second);
        }
        continue;
      }
      if (Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB &&
          Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_EQUAL &&
          Op.Opcode != NdOp::INT_NOTEQUAL && Op.Opcode != NdOp::INT_AND &&
          Op.Opcode != NdOp::COND_BR && Op.Opcode != NdOp::BRANCH &&
          Op.Opcode != NdOp::RETURN)
        return {};
    }
  }
  return Loads;
}

// One known string conversion is positive evidence. A literal with no
// conversions (or no message) is neutral only with a known null item at
// that same site. A missing value, another role or a writable format vetoes.
TypeRef forwardedString(const std::vector<ConstantArguments> &Observations,
                        const BinaryImage &Img, uint64_t Message,
                        uint64_t Item) {
  TypeRef Proven;
  for (const auto &Inputs : Observations) {
    auto Fmt = Inputs.find(Message);
    if (Fmt == Inputs.end())
      return {};
    auto Types = Fmt->second
                     ? pipeline_detail::staticPrintfArguments(Img, Fmt->second)
                     : std::optional<std::vector<TypeRef>>(std::in_place);
    if (!Types)
      return {};
    if (Types->empty()) {
      auto Value = Inputs.find(Item);
      if (Value == Inputs.end() || Value->second)
        return {};
      continue;
    }
    const auto &Type = Types->front();
    if (Types->size() != 1 || !Type || Type->Kind != NdTypeKind::Ptr ||
        !Type->Pointee || Type->Pointee->Kind != NdTypeKind::Int ||
        Type->Pointee->Size != 1)
      return {};
    Proven = Type;
  }
  return Proven;
}

MedSourcePointerEvidence forwardedMessages(const BinaryImage &Img,
                                           const MedFunc &F,
                                           const MessageCalls &Imports,
                                           const ObservedArguments &Observed) {
  MedSourcePointerEvidence Sites;
  // Keep the fixed stream argument separate from format-dependent
  // positions. HighC can have only explicit operands, LLVMC a recovered
  // call list. Neither route changes the import declaration.
  if (!F.SkippedSSA && !Imports.Streams.empty()) {
    const auto Bind = [](std::vector<TypeRef> &Types, size_t Count) {
      Types.resize(Count);
      Types.front() = NdType::makePtr(NdType::makeNamedRecord("FILE"));
    };
    for (const auto &C : F.CallInfos) {
      auto At = Imports.Streams.find(C.TargetAddr);
      if (At != Imports.Streams.end() && !C.IsIndirect && !C.SourceCallHint &&
          !C.ArgumentsInCalleeRegisterOrder &&
          C.VarArgFixedCount == int(At->second) && C.Args.size() >= At->second)
        Bind(Sites.CallParameters[&C], C.Args.size());
    }
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops) {
        if (Op.Opcode != NdOp::CALL || !Op.ExactArguments ||
            Op.SourceCallHint || !Op.NumInputs || !Op.Inputs[0].isConst())
          continue;
        auto At = Imports.Streams.find(Op.Inputs[0].ConstVal);
        if (At != Imports.Streams.end() && Op.NumInputs > At->second)
          Bind(Sites.ExplicitParameters[&Op], Op.NumInputs - 1);
      }
  }
  auto Where = Observed.find(F.Entry);
  if (Where == Observed.end() || F.SkippedSSA || F.Blocks.empty())
    return Sites;
  const auto &TRI = getTargetRegInfo(Img.Arch);
  std::map<int, const MedBlock *> Blocks;
  std::set<MedValueKey> Defined;
  for (const auto &B : F.Blocks) {
    Blocks.emplace(B.Id, &B);
    for (const auto &Phi : B.Phis)
      Defined.insert(medValueKey(Phi.Output));
    for (const auto &Op : B.Ops)
      if (Op.Output.Kind == MedVar::Reg &&
          !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Output == Op.Inputs[0] && Op.Output.Size == Op.Inputs[0].Size))
        Defined.insert(medValueKey(Op.Output));
  }
  for (const auto &C : F.CallClobbers)
    Defined.insert(medValueKey(C.Value));
  Bindings Calls;
  for (const auto &C : F.CallInfos) {
    if (C.IsIndirect || C.ArgumentsInCalleeRegisterOrder || C.SourceCallHint ||
        C.Args.size() > TRI.IntParamRegs.size())
      continue;
    auto B = Blocks.find(C.BlockId);
    if (B == Blocks.end() || C.OpIdx < 0 ||
        size_t(C.OpIdx) >= B->second->Ops.size())
      return {};
    const auto &Op = B->second->Ops[C.OpIdx];
    if (Op.Opcode == NdOp::CALL && !Op.SourceCallHint && Op.NumInputs &&
        Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == C.TargetAddr)
      Calls.emplace(&Op, &C);
  }
  Sites.Reloads = privateMessageSpills(Img, F, Calls, Imports);
  std::map<MedValueKey, const MedVar *> Reloaded;
  for (const auto &[Load, Store] : Sites.Reloads)
    if (!Reloaded.emplace(medValueKey(Load->Output), &Store->Inputs[1]).second)
      return {};
  auto Source = [&](const MedVar &Value) -> std::optional<uint64_t> {
    const MedVar *V = &Value;
    if (auto It = Reloaded.find(medValueKey(Value)); It != Reloaded.end())
      V = It->second;
    if ((V->Kind != MedVar::Reg && V->Kind != MedVar::Param) ||
        V->SSAVer != 0 || V->Size != TRI.PointerSize ||
        Defined.count(medValueKey(*V)))
      return std::nullopt;
    for (const auto &P : F.Params)
      if (P.RegOff == V->RegOff && P.Size == V->Size && P.RegOff != kNoParamReg)
        return V->RegOff;
    return std::nullopt;
  };
  // Follow the very result passed as format, not just two calls to the
  // right imports. No inference changes the variadic import declaration.
  std::map<MedValueKey, uint64_t> Translations;
  for (const auto &[Op, C] : Calls) {
    auto It = Imports.Lookups.find(C->TargetAddr);
    if (It != Imports.Lookups.end() && It->second < C->Args.size() &&
        Op->Output.Size == TRI.PointerSize)
      if (auto Reg = Source(C->Args[It->second]))
        Translations.emplace(medValueKey(Op->Output), *Reg);
  }
  for (const auto &[Op, C] : Calls) {
    auto Receiver = Imports.Receivers.find(C->TargetAddr);
    if (Receiver == Imports.Receivers.end() ||
        C->Args.size() != Receiver->second + 1)
      continue;
    unsigned Index = Receiver->second;
    auto I = Translations.find(medValueKey(C->Args[Index - 1]));
    auto Item = Source(C->Args[Index]);
    if (I == Translations.end() || !Item || *Item == I->second)
      continue;
    if (auto Type = forwardedString(Where->second, Img, I->second, *Item)) {
      auto &List = Sites.CallParameters[C];
      List.resize(C->Args.size());
      List[Index] = Type;
    }
  }
  return Sites;
}
} // namespace

void refineSourcePointerParameters(const BinaryImage &Image,
                                   PipelineResult &Result,
                                   const DebugContext *Debug) {
  if (!Debug || (Image.Arch != Arch::X64 && Image.Arch != Arch::AArch64))
    return;
  std::map<va_t, std::vector<TypeRef>> Parameters;
  std::map<va_t, std::vector<TypeRef>> RegisterParameters;
  llvm::DenseSet<va_t> Examined;
  MessageCalls Imports;
  std::set<va_t> Wrappers;
  struct Candidate {
    size_t Index;
    bool HasDeclaredImport;
    std::vector<size_t> Callees;
  };
  std::vector<Candidate> Candidates;
  std::vector<uint64_t> Weights;
  Candidates.reserve(Result.MedFuncs.size());
  Weights.reserve(Result.MedFuncs.size());
  const auto PointerBytes = getTargetRegInfo(Image.Arch).PointerSize;
  const auto NeedsRefinement = [&](const TypeRef &Type) {
    return Type && Type->Size == PointerBytes &&
           (Type->Kind == NdTypeKind::Int ||
            (Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
             Type->Pointee->Kind == NdTypeKind::Void &&
             Type->TypedefName.empty() && Type->SourceName.empty() &&
             Type->Pointee->TypedefName.empty()));
  };
  auto Admit = [&](va_t Target) {
    if (!Examined.insert(Target).second)
      return;
    const auto Name = importCalleeCName(Image, Target);
    auto Declared = Name.empty() ? std::nullopt : Debug->resolvePrototype(Name);
    // GCC format_arg identifies the translated message, not arbitrary
    // pointer positions. Keep explicit declarations and plural choices.
    if (!Name.empty() && Image.Arch == Arch::X64 && Image.isELF() &&
        !Result.CallUserPrototypes.count(Target)) {
      if (auto Mask = libc::libintlFormatArguments(Name); Mask && !Declared) {
        Declared = libc::gnuImportPrototype(Name, libc::libcVariantOf(Image),
                                            Image.Arch);
        if (Declared)
          for (unsigned I = 0; I < Declared->Params.size(); ++I)
            if ((Mask >> I) & 1) {
              Declared->Params[I].second = NdType::makePtr(NdType::makeInt(1));
              if ((Mask & (Mask - 1)) == 0)
                Imports.Lookups.emplace(Target, I);
            }
      } else if (const auto *Print = libc::libcPrintfFormat(Name);
                 Print && Print->ParamCount &&
                 (!Declared ||
                  ((Declared->PrototypeFromHeader ||
                    Declared->PrototypeFromCLibrary) &&
                   Declared->IsVariadic &&
                   Declared->Params.size() == Print->ParamCount &&
                   Declared->Params.back().second &&
                   Declared->Params.back().second->Kind == NdTypeKind::Ptr))) {
        Imports.Receivers.emplace(Target, Print->ParamCount);
        if (takesStream(Print)) {
          if (Declared) {
            const auto &File = Declared->Params.front().second;
            if (!File || File->Kind != NdTypeKind::Ptr || !File->Pointee ||
                (File->Pointee->Kind != NdTypeKind::Void &&
                 File->Pointee->SourceName != "FILE" &&
                 File->Pointee->SourceName != "_IO_FILE"))
              return;
          }
          Imports.Streams.emplace(Target, Print->ParamCount);
        }
      }
    }
    // Source placement, rather than a name or argument count alone,
    // establishes a dense fixed scalar argument list for this ABI.
    if (Declared && libc::fixedIntegerCallArguments(*Declared, Image.Arch,
                                                    Image.abiFormat())) {
      std::vector<TypeRef> Types;
      Types.reserve(Declared->Params.size());
      bool HasPointer = false;
      for (const auto &[Name, Type] : Declared->Params) {
        Types.push_back(Type);
        HasPointer |= Type->Kind == NdTypeKind::Ptr;
      }
      if (HasPointer)
        Parameters.emplace(Target, std::move(Types));
    }
  };
  // These targets already supplied explicit call operands before SSA. HighC
  // does not need a second call-argument recovery on independent register
  // banks.  Only the calls of these functions read what is admitted, below
  // and in inferMedSourcePointerParameterTypes: an image's summaries name
  // every routine of the image.

  // A terminal import can have no argument setup and hence neither
  // a CallInfo nor an integer placement. Do not let it seed a pointer
  // proof. Collect only the targets of direct, operand-free exits.
  std::set<va_t> Stops;
  for (const MedFunc &Function : Result.MedFuncs) {
    const auto AdmitDeclared = [&](va_t Target) {
      if (Result.CallEntryIntegerArguments.count(Target))
        Admit(Target);
    };
    for (const auto &Call : Function.CallInfos)
      AdmitDeclared(Call.TargetAddr);
    for (const auto &Block : Function.Blocks)
      for (const auto &Op : Block.Ops)
        if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
            Op.NumInputs && Op.Inputs[0].isConst()) {
          const auto Target = Op.Inputs[0].ConstVal;
          AdmitDeclared(Target);
          // A recovered printf call can have a complete operand list
          // but no fixed-integer summary or MedCallInfo.
          if (Op.Opcode == NdOp::CALL && Op.ExactArguments &&
              !Op.SourceCallHint && Op.NumInputs >= 3 &&
              !Op.Inputs[1].isConst() && Image.Arch == Arch::X64 &&
              Image.isELF() && !Examined.count(Target) &&
              takesStream(
                  libc::libcPrintfFormat(importCalleeCName(Image, Target))))
            Admit(Target);
          if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
              Op.DoesNotReturn && !Op.SourceCallHint && !Op.ExactArguments &&
              !Op.IntegerCallSignature && !Op.ScalarCallSignature)
            Stops.insert(Op.Inputs[0].ConstVal);
        }
  }
  for (size_t I = 0; I < Result.MedFuncs.size(); ++I) {
    auto &Function = Result.MedFuncs[I];
    if (Function.SourceTypeHint || Function.SourceParametersBound ||
        Function.Params.empty() || Function.IsVariadic)
      continue;
    // A forward-only parameter can appear after the initial type pass. Use
    // the parameter type owner without changing the settled return contract.
    if (Function.Params.size() != Function.TypedParams.size())
      refreshInferredMedParameters(Function, Image.Arch);
    if (!std::any_of(Function.TypedParams.begin(), Function.TypedParams.end(),
                     [&](const MedTypedParam &Parameter) {
                       return NeedsRefinement(Parameter.Type);
                     }))
      continue;
    bool HasDeclaredImport = false;
    for (const auto &Call : Function.CallInfos) {
      Admit(Call.TargetAddr);
      HasDeclaredImport |= Parameters.count(Call.TargetAddr) != 0;
    }
    // An explicit entry declaration owns its parameter types, including an
    // integer deliberately converted to a pointer inside the function.
    if (const auto Declared = Debug->resolveFunction(Function.Entry);
        Declared && Declared->enteredAt(Function.Entry) &&
        !Declared->Params.empty())
      continue;
    if (!Imports.Lookups.empty() && !Function.SkippedSSA &&
        !Result.CallUserPrototypes.count(Function.Entry) &&
        llvm::any_of(Function.CallInfos,
                     [&](const auto &C) {
                       auto It = Imports.Lookups.find(C.TargetAddr);
                       return It != Imports.Lookups.end() &&
                              It->second < C.Args.size() &&
                              !C.Args[It->second].isConst();
                     }) &&
        llvm::any_of(Function.CallInfos, [&](const auto &C) {
          return Imports.Receivers.count(C.TargetAddr);
        }))
      Wrappers.insert(Function.Entry);
    Candidates.push_back({I, HasDeclaredImport, {}});
    uint64_t Weight = 0;
    for (const auto &Block : Function.Blocks)
      Weight += Block.Ops.size() + Block.Phis.size();
    Weights.push_back(Weight);
  }
  const auto Observed =
      pipeline_detail::observeDirectArguments(Image, Result.LowFuncs, Wrappers);
  std::map<va_t, size_t> ByEntry;
  for (size_t I = 0; I < Candidates.size(); ++I)
    ByEntry.emplace(Result.MedFuncs[Candidates[I].Index].Entry, I);
  // Discover local dependencies once. The existing whole-value proof still
  // owns call identity, source argument order and every conflicting use. This
  // graph only schedules those proofs; it supplies no pointer facts itself.
  parallelForEachWeighted(Weights, [&](auto Claim, size_t Count) {
    for (size_t I; (I = Claim()) < Count;) {
      auto &Candidate = Candidates[I];
      const auto &Function = Result.MedFuncs[Candidate.Index];
      const auto ObserveTarget = [&](va_t Target) {
        Candidate.HasDeclaredImport |=
            Parameters.count(Target) != 0 || Imports.Streams.count(Target);
        if (const auto Found = ByEntry.find(Target); Found != ByEntry.end())
          Candidate.Callees.push_back(Found->second);
      };
      for (const auto &Call : Function.CallInfos)
        ObserveTarget(Call.TargetAddr);
      for (const auto &Block : Function.Blocks)
        for (const auto &Op : Block.Ops) {
          Candidate.HasDeclaredImport |= bool(Op.SourceCallHint);
          if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
              Op.NumInputs && Op.Inputs[0].isConst())
            ObserveTarget(Op.Inputs[0].ConstVal);
        }
      auto &Callees = Candidate.Callees;
      std::sort(Callees.begin(), Callees.end());
      Callees.erase(std::unique(Callees.begin(), Callees.end()), Callees.end());
    }
  });

  std::vector<std::vector<size_t>> Callers(Candidates.size());
  std::vector<bool> Relevant(Candidates.size());
  std::vector<size_t> Reachable;
  for (size_t I = 0; I < Candidates.size(); ++I) {
    for (auto Callee : Candidates[I].Callees)
      Callers[Callee].push_back(I);
    if (Candidates[I].HasDeclaredImport) {
      Relevant[I] = true;
      Reachable.push_back(I);
    }
  }
  for (size_t Cursor = 0; Cursor < Reachable.size(); ++Cursor)
    for (auto Caller : Callers[Reachable[Cursor]])
      if (!Relevant[Caller]) {
        Relevant[Caller] = true;
        Reachable.push_back(Caller);
      }
  // A noreturn attribute is not an arity. Only the bound, fixed
  // library prototype can close these uses. An overriding declaration,
  // unknown import or conflicting signature leaves the call opaque.
  // Add these facts after scheduling: an empty list proves no role.
  if (!Reachable.empty())
    for (va_t Target : Stops) {
      if (Result.CallUserPrototypes.count(Target) || Parameters.count(Target))
        continue;
      const auto Name = importCalleeCName(Image, Target);
      const auto *P = libc::libcPrototype(Name, Image.Format);
      if (!P || P->Variadic || P->ParamCount || P->Return != "void")
        continue;
      if (auto D = Debug->resolvePrototype(Name);
          D &&
          (D->IsVariadic || !D->Params.empty() || !D->ReturnType ||
           D->ReturnType->Kind != NdTypeKind::Void || !D->takesParamsInOrder()))
        continue;
      Parameters.try_emplace(Target);
    }
  // Only callers connected to declared evidence need a use graph. Evaluate
  // each at most once, after its relevant local callees. Independent functions
  // in a wave retain the weighted parallel path; publication is deterministic
  // and happens only after all readers of the previous facts have finished.
  std::vector<size_t> Pending(Candidates.size()), Ready;
  std::vector<bool> Done(Candidates.size());
  for (auto I : Reachable) {
    for (auto Callee : Candidates[I].Callees)
      Pending[I] += Relevant[Callee];
    if (!Pending[I])
      Ready.push_back(I);
  }
  const auto Refine = [&](const std::vector<size_t> &Batch, bool Publish) {
    std::vector<uint64_t> BatchWeights;
    BatchWeights.reserve(Batch.size());
    for (auto I : Batch)
      BatchWeights.push_back(Weights[I]);
    std::vector<std::vector<TypeRef>> Inferred(Batch.size());
    parallelForEachWeighted(BatchWeights, [&](auto Claim, size_t Count) {
      for (size_t I; (I = Claim()) < Count;) {
        auto &Function = Result.MedFuncs[Candidates[Batch[I]].Index];
        auto &Pointers = Inferred[I];
        Pointers = inferMedSourcePointerParameterTypes(
            Function, Image.Arch, Parameters, RegisterParameters,
            forwardedMessages(Image, Function, Imports, Observed));
        for (size_t P = 0; P < Pointers.size(); ++P)
          if (Pointers[P] && NeedsRefinement(Function.TypedParams[P].Type))
            Function.TypedParams[P].Type = Pointers[P];
          else
            Pointers[P].reset();
      }
    });
    if (Publish)
      for (size_t I = 0; I < Batch.size(); ++I) {
        const auto &Function = Result.MedFuncs[Candidates[Batch[I]].Index];
        if (std::any_of(Inferred[I].begin(), Inferred[I].end(),
                        [](const TypeRef &Type) { return bool(Type); })) {
          // Local call recovery can use a callee's custom register order.
          // Admit that order only when it matches every inferred parameter:
          // no stack, vector, aggregate or reordered source slots are assumed.
          bool RegisterOrder = Function.Params.size() ==
                               Function.IntegerArgumentRegisters.size();
          for (size_t P = 0; RegisterOrder && P < Function.Params.size(); ++P) {
            const auto &Type = Function.TypedParams[P].Type;
            RegisterOrder = Function.Params[P].RegOff ==
                                Function.IntegerArgumentRegisters[P] &&
                            Type &&
                            (Type->Kind == NdTypeKind::Int ||
                             Type->Kind == NdTypeKind::Ptr) &&
                            Type->Size == Function.Params[P].Size &&
                            Type->Size <= PointerBytes;
          }
          if (RegisterOrder)
            RegisterParameters.emplace(Function.Entry, Inferred[I]);
          Parameters.emplace(Function.Entry, std::move(Inferred[I]));
        }
      }
  };
  while (!Ready.empty()) {
    Refine(Ready, true);
    std::vector<size_t> Next;
    for (auto I : Ready) {
      Done[I] = true;
      for (auto Caller : Callers[I])
        if (Relevant[Caller] && !--Pending[Caller])
          Next.push_back(Caller);
    }
    Ready = std::move(Next);
  }
  // A recursive component must not prove its own types by feedback. Preserve
  // the existing intrafunction proof for it and its dependent callers, without
  // publishing provisional results to any other remaining function.
  for (auto I : Reachable)
    if (!Done[I])
      Ready.push_back(I);
  if (!Ready.empty())
    Refine(Ready, false);
}
} // namespace neverd
