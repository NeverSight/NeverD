//===- BytecodeRecovery.cpp - Shared external-profile source recovery ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/BytecodeRecovery.h"

#include "BytecodeSourceEvidence.h"
#include "BytecodeStateSourceContract.h"

#include "neverd/analysis/BytecodeDecoder.h"
#include "neverd/analysis/BytecodeSource.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

using namespace neverd::analysis;

namespace neverd {
namespace {
llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, Message);
}

bool identifier(llvm::StringRef Name) {
  if (Name.empty() ||
      Name.size() > ::neverd::limits::pipeline::
                        kBytecodeRecoveryIdentifierNameSizeLimit ||
      !llvm::isAlpha(Name.front()) ||
      !llvm::all_of(Name, [](char C) { return llvm::isAlnum(C) || C == '_'; }))
    return false;
  return !llvm::StringSwitch<bool>(Name)
              .Cases(
                  {"auto",         "break",         "case",         "char",
                   "const",        "continue",      "default",      "do",
                   "double",       "else",          "enum",         "extern",
                   "float",        "for",           "goto",         "if",
                   "inline",       "int",           "long",         "register",
                   "restrict",     "return",        "short",        "signed",
                   "sizeof",       "static",        "struct",       "switch",
                   "typedef",      "union",         "unsigned",     "void",
                   "volatile",     "while",         "alignas",      "alignof",
                   "bool",         "constexpr",     "nullptr",      "false",
                   "true",         "static_assert", "thread_local", "typeof",
                   "typeof_unqual"},
                  true)
              .Default(false);
}

std::optional<uint64_t> unsignedField(const llvm::json::Object &Object,
                                      llvm::StringRef Key) {
  const auto *Value = Object.get(Key);
  return Value ? Value->getAsUINT64() : std::nullopt;
}

/// A display record for the explicit byte bank, not a C layout or an
/// alignment claim. Narrow accesses keep their actual widths.
llvm::Expected<TypeRef> registerDisplay(const llvm::json::Value &Value,
                                        uint32_t BankBytes) {
  const auto *Registers = Value.getAsArray();
  if (!Registers || Registers->empty() || Registers->size() > BankBytes)
    return invalid("registers must be a nonempty array of state fields");
  auto State = NdType::makeNamedRecord("ProcessorState");
  std::set<std::string> Names;
  uint64_t End = 0;
  for (const auto &Item : *Registers) {
    const auto *Field = Item.getAsObject();
    if (!Field || Field->size() != 3)
      return invalid("each register needs exactly name, offset and size");
    auto Name = Field->getString("name");
    auto Offset = unsignedField(*Field, "offset");
    auto Size = unsignedField(*Field, "size");
    if (!Name || !identifier(*Name) || !Names.insert(Name->str()).second ||
        !Offset || *Offset < End || *Offset >= BankBytes || !Size ||
        (*Size != 1 && *Size != 2 && *Size != 4 && *Size != 8) ||
        *Size > BankBytes - *Offset)
      return invalid("invalid register name, order, width or bank range");
    State->FieldDisplayNames.push_back(Name->str());
    State->FieldDisplayOffsets.push_back(*Offset);
    State->FieldDisplayTypes.push_back(NdType::makeInt(*Size, false));
    End = *Offset + *Size;
  }
  return NdType::makePtr(std::move(State));
}

} // namespace

llvm::Expected<BytecodeRecoveryResult>
recoverBytecode(llvm::ArrayRef<uint8_t> Code, llvm::StringRef RequestJSON) {
  return recoverBytecode(Code, RequestJSON, {});
}

llvm::Expected<BytecodeRecoveryResult>
recoverBytecode(llvm::ArrayRef<uint8_t> Code, llvm::StringRef RequestJSON,
                BytecodeDecodeCallback Decode,
                BytecodePresentation *Presentation) {
  if (Code.size() > BytecodeRecoveryInputLimit ||
      RequestJSON.size() > BytecodeRecoveryInputLimit)
    return invalid("input exceeds the 64 MiB limit");
  auto JSON = llvm::json::parse(RequestJSON);
  if (!JSON)
    return JSON.takeError();
  const auto *Root = JSON->getAsObject();
  if (!Root || Root->getInteger("schemaVersion") != 1)
    return invalid("bytecode recovery requires schemaVersion 1");
  for (const auto &[Key, Value] : *Root)
    if (Key != "schemaVersion" && Key != "profile" && Key != "layout" &&
        Key != "functions" && Key != "bindings" && Key != "base" &&
        Key != "output" && Key != "optimize" && Key != "unaligned_pointers" &&
        Key != "with_context" && Key != "observations" &&
        Key != "source_contracts" && Key != "registers" && Key != "include_cfg")
      return invalid(llvm::Twine("unknown bytecode recovery key: ") +
                     llvm::StringRef(Key));
  if (Root->get(Decode ? "profile" : "layout"))
    return invalid(
        "static profile and external decoder layout are mutually exclusive");
  const auto *Profile = Root->getObject(Decode ? "layout" : "profile");
  const auto *Ranges = Root->getArray("functions");
  if (!Profile)
    return invalid(Decode
                       ? "layout must be an external decoder layout object"
                       : "profile must be an external decoder profile object");
  if (!Ranges || Ranges->empty() ||
      Ranges->size() > ::neverd::limits::pipeline::
                           kBytecodeRecoveryRecoverBytecodeRangesSizeLimit)
    return invalid("functions must be a nonempty bounded JSON array");
  if (Root->get("bindings") && !Root->getArray("bindings"))
    return invalid("bindings must be a bounded JSON array");
  uint64_t Base = 0;
  if (const auto *Value = Root->get("base")) {
    auto Address = Value->getAsUINT64();
    if (!Address)
      return invalid("base must be an unsigned 64-bit integer");
    Base = *Address;
  }
  constexpr auto BadOutput = "output must be check, highc, llvmc or pseudocode";
  llvm::StringRef Output = "highc";
  if (Root->get("output")) {
    auto Name = Root->getString("output");
    if (!Name)
      return invalid(BadOutput);
    Output = *Name;
  }
  const bool Pseudocode = Output == "pseudocode";
  if (Output != "check" && Output != "highc" && Output != "llvmc" &&
      !Pseudocode)
    return invalid(BadOutput);
  for (llvm::StringRef Key :
       {"optimize", "unaligned_pointers", "with_context", "include_cfg"})
    if (Root->get(Key) && !Root->getBoolean(Key))
      return invalid(Key + " must be a boolean");
  bool LLVMRoute = Output == "llvmc", Check = Output == "check";
  bool Optimize = Root->getBoolean("optimize").value_or(false);
  bool UnalignedPointers =
      Root->getBoolean("unaligned_pointers").value_or(false);
  bool WithContext = Root->getBoolean("with_context").value_or(false);
  const auto *Observations = Root->get("observations");
  const auto *Registers = Root->get("registers");
  if (Registers && !Pseudocode)
    return invalid("registers are display names for pseudocode only");
  if (Pseudocode && (Observations || UnalignedPointers))
    return invalid("pseudocode does not accept C formatting or observations");
  const auto *SourceContracts = Root->get("source_contracts");
  if (SourceContracts && (!LLVMRoute || !Optimize || Observations))
    return invalid("source_contracts require optimized LLVM C without "
                   "observation overlays");
  if (Observations && (Check || Decode))
    return invalid("observations require source emission and a static profile");
  if (Optimize && !LLVMRoute)
    return invalid("optimize requires llvmc source emission");
  std::string ProfileJSON;
  llvm::raw_string_ostream(ProfileJSON)
      << *Root->get(Decode ? "layout" : "profile");
  auto P = Decode ? readBytecodeLayout(ProfileJSON)
                  : readBytecodeProfile(ProfileJSON);
  if (!P)
    return P.takeError();
  std::optional<StateSourceContract> StateContract;
  if (SourceContracts) {
    auto Contract =
        readBytecodeStateSourceContract(*SourceContracts, P->RegisterBytes);
    if (!Contract)
      return Contract.takeError();
    StateContract = std::move(*Contract);
  }
  auto Decoder =
      Decode ? BytecodeDecoder::createExternal(std::move(*P), std::move(Decode))
             : BytecodeDecoder::create(std::move(*P));
  if (!Decoder)
    return Decoder.takeError();
  TypeRef Display;
  if (Registers) {
    auto State =
        registerDisplay(*Registers, (*Decoder)->profile().RegisterBytes);
    if (!State)
      return State.takeError();
    Display = std::move(*State);
  }
  std::vector<LowFunc> Functions;
  std::map<va_t, SourceFunctionTypeHint> Hints;
  std::vector<MedFunc> MedFunctions;
  std::map<va_t, std::vector<BytecodeStateFunction::StoreOrigin>> StoreOrigins;
  std::set<std::string> Names;
  std::map<uint64_t, uint64_t> Intervals;
  uint64_t Bytes = 0;
  uint64_t Blocks = 0;
  uint64_t RemainingOperations =
      ::neverd::limits::pipeline::kBytecodeRecoveryRemainingOperations;
  uint32_t RemainingInstructions =
      ::neverd::limits::pipeline::kBytecodeRecoveryRemainingInstructions;
  for (const auto &Item : *Ranges) {
    const auto *O = Item.getAsObject();
    if (!O || O->size() != (O->get("start") ? 4u : 3u))
      return invalid(
          "each function needs entry, end and name and optionally start");
    auto Entry = unsignedField(*O, "entry");
    auto End = unsignedField(*O, "end");
    auto Name = O->getString("name");
    if (!Entry || !End || *End <= *Entry || !Name || !identifier(*Name) ||
        !Names.insert(Name->str()).second)
      return invalid("invalid or duplicate function declaration");
    auto Start = O->get("start") ? unsignedField(*O, "start") : Entry;
    if (!Start || *Start < Base || *Start > *Entry)
      return invalid("invalid function start");
    auto Next = Intervals.lower_bound(*Start);
    if ((Next != Intervals.end() && *End > Next->first) ||
        (Next != Intervals.begin() && std::prev(Next)->second > *Start))
      return invalid("overlapping function declarations");
    Intervals.emplace(*Start, *End);
    BytecodeDecodeLimits Limits;
    Limits.MaxInstructions =
        std::min(Limits.MaxInstructions, RemainingInstructions);
    Limits.MaxOperations = std::min(Limits.MaxOperations, RemainingOperations);
    auto F =
        (*Decoder)->function(Code, Base, *Entry, *End, *Name, Limits, *Start);
    if (!F)
      return invalid(*Name + ": " + llvm::toString(F.takeError()));
    Bytes += F->DecodedBytes;
    Blocks += F->Function.Blocks.size();
    RemainingInstructions -= F->Function.DecodedInstructionCount;
    for (const auto &Block : F->Function.Blocks)
      RemainingOperations -= Block.Ops.size();
    Functions.push_back(std::move(F->Function));
  }
  std::map<va_t, std::string> CallNames;
  std::vector<va_t> BoundCalls;
  for (const auto &F : Functions) {
    CallNames.emplace(F.Entry, F.Name);
    BoundCalls.push_back(F.Entry);
  }
  std::vector<va_t> ExternalCalls;
  if (const auto *Bindings = Root->getArray("bindings")) {
    if (Bindings->size() >
        ::neverd::limits::pipeline::
            kBytecodeRecoveryRecoverBytecodeBindingsSizeLimit)
      return invalid("bindings must be a bounded JSON array");
    for (const auto &Item : *Bindings) {
      const auto *O = Item.getAsObject();
      if (!O || O->size() != 2)
        return invalid("each binding needs exactly address and name");
      auto Address = unsignedField(*O, "address");
      auto Name = O->getString("name");
      if (!Address || !Name || !identifier(*Name) ||
          !Names.insert(Name->str()).second ||
          !CallNames.emplace(*Address, Name->str()).second)
        return invalid("invalid or duplicate external call binding");
      BoundCalls.push_back(*Address);
      ExternalCalls.push_back(*Address);
    }
  }
  BytecodeRecoveryResult Result;
  Result.Functions = Functions.size();
  Result.Blocks = Blocks;
  Result.DecodedBytes = Bytes;
  Result.DecodedInstructions =
      limits::pipeline::kBytecodeRecoveryRemainingInstructions -
      RemainingInstructions;
  Result.CheckedOnly = Check;
  Result.Pseudocode = Pseudocode;
  Result.WithContext = WithContext;
  if (Root->getBoolean("include_cfg").value_or(false)) {
    Result.CFG.reserve(Blocks);
    for (const auto &F : Functions)
      for (const auto &Block : F.Blocks) {
        auto &Row = Result.CFG.emplace_back(
            BytecodeBlockInfo{F.Entry, Block.StartAddr, Block.EndAddr, {}});
        for (int Successor : Block.Succs)
          Row.Successors.push_back(F.Blocks[Successor].StartAddr);
      }
  }
  if (Check) {
    if (Presentation)
      Presentation->Functions = std::move(Functions);
    return Result;
  }
  const bool RecordSequences =
      Pseudocode && Presentation && Presentation->SourceMap;
  std::map<va_t, std::vector<std::vector<int>>> Sequences;
  for (auto &F : Functions) {
    auto Bound = lowerBytecodeState(F, (*Decoder)->profile().RegisterBytes,
                                    Arch::AArch64, 10000000, BoundCalls,
                                    WithContext, RecordSequences);
    if (!Bound)
      return invalid(F.Name + ": " + llvm::toString(Bound.takeError()));
    if (Display)
      Bound->SourceABI.Parameters.front().Type = Display;
    Hints.emplace(F.Entry, Bound->SourceABI);
    StoreOrigins.emplace(F.Entry, std::move(Bound->StoreOrigins));
    if (RecordSequences)
      Sequences.emplace(F.Entry, std::move(Bound->OriginalSequences));
    if (Presentation)
      Presentation->Functions.push_back(std::move(F));
    F = std::move(Bound->Function);
  }
  for (va_t Address : ExternalCalls)
    Hints.emplace(Address, Hints.begin()->second);
  for (const auto &F : Functions) {
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&Hints);
    Converter.setSourceCalleeTypeHints(&Hints);
    auto Med = Converter.convert(F, Arch::AArch64);
    Med.SourceTypeHint = Hints.at(F.Entry);
    inferMedTypes(Med, Arch::AArch64);
    for (auto &Block : Med.Blocks)
      for (auto &Op : Block.Ops)
        if (Op.SourceCallHint &&
            CallNames.count(Op.SourceCallHint->TargetAddress)) {
          auto Hint = std::make_shared<SourceCallTypeHint>(*Op.SourceCallHint);
          Hint->TargetName = CallNames.at(Hint->TargetAddress);
          Op.SourceCallHint = std::move(Hint);
        }
    recoverCallAbi(Med, Arch::AArch64, CallNames);
    if (Med.SkippedSSA || !verifyMedFunc(Med, "bytecode-source") ||
        Med.Params.size() != (WithContext ? 2u : 1u))
      return invalid(F.Name + ": source IR validation failed");
    MedFunctions.push_back(std::move(Med));
  }
  CEmitterOptions Options;
  std::vector<CSourceEvidence> Evidence;
  if (Observations) {
    auto Bound = bindBytecodeSourceEvidence(*Observations, Code, ProfileJSON,
                                            MedFunctions, StoreOrigins);
    if (!Bound)
      return Bound.takeError();
    Evidence = std::move(*Bound);
  }
  CSourceMap SourceMap;
  SourceMap.RecordCallExpressions = Observations != nullptr;
  LLVMSourceMap LLVMSources;
  HighSourceMap HighSources;
  if (Observations || Pseudocode)
    Options.SourceMap = &SourceMap;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  Options.PreserveLLVMFunctionTypes = true;
  Options.UseUnalignedPointers = UnalignedPointers || Pseudocode;
  // Recovered handlers are compiled to run: their state views must keep
  // byte semantics under any GCC/Clang build.
  if (!Pseudocode)
    Options.ScalarPointers = CEmitterOptions::ScalarPointerSpelling::AliasTypes;
  llvm::raw_string_ostream OS(Result.Source);
  if (LLVMRoute) {
    llvm::LLVMContext Context;
    std::vector<char> Bodies(MedFunctions.size(), 1);
    for (va_t Address : ExternalCalls) {
      // Declare the exact same state ABI as internal functions. The existing
      // body mask keeps imports as declarations, with no invented stub body.
      MedFunc Declaration;
      Declaration.Entry = Address;
      Declaration.Name = CallNames.at(Address);
      Declaration.Params = MedFunctions.front().Params;
      Declaration.TypedParams = MedFunctions.front().TypedParams;
      Declaration.ReturnType = Hints.at(Address).ReturnType;
      MedFunctions.push_back(std::move(Declaration));
      Bodies.push_back(0);
    }
    MedLLVMEmitter Emitter;
    if (Observations)
      Emitter.setSourceMap(&LLVMSources);
    auto Module = Emitter.emit(MedFunctions, Context, "bytecode", Arch::AArch64,
                               {}, nullptr, BinaryFormat::ELF, false, &Bodies);
    if (!Module || llvm::verifyModule(*Module, &llvm::errs()))
      return invalid("LLVM verification failed");
    std::optional<StateSourceRecovery> StateRecovery;
    if (StateContract) {
      // Normalize the emitter's temporary/physical-register scaffolding before
      // checking address escape. Dead call-register PHIs are not state uses.
      Pipeline::OptimizationOptions Normalization;
      Normalization.Strength = Pipeline::OptStrength::Thin;
      auto Normalized = Pipeline::optimizeModule(*Module, Normalization);
      if (Normalized.Stop == OptimizationStopReason::InputInvalid ||
          Normalized.Stop == OptimizationStopReason::VerificationFailed)
        return invalid(llvm::Twine("state source normalization failed: ") +
                       optimizationStopMessage(Normalized));
      auto Prepared = prepareStateSourceRecovery(*Module, *StateContract);
      if (!Prepared)
        return Prepared.takeError();
      StateRecovery = std::move(*Prepared);
    }
    if (Optimize) {
      Pipeline::OptimizationOptions Policy;
      // Explicit bank contracts need memory forwarding across mixed-width
      // state views. The shared O2 policy supplies it; preparation retains
      // function boundaries. The ordinary source route stays thin.
      Policy.Strength = StateRecovery ? Pipeline::OptStrength::Deep
                                      : Pipeline::OptStrength::Thin;
      Policy.LLVMLevel = llvm::OptimizationLevel::O2;
      Policy.SourceMap = Observations ? &LLVMSources : nullptr;
      auto Optimized = Pipeline::optimizeModule(*Module, Policy);
      if (Optimized.Stop == OptimizationStopReason::InputInvalid ||
          Optimized.Stop == OptimizationStopReason::VerificationFailed)
        return invalid(llvm::Twine("LLVM source optimization failed: ") +
                       optimizationStopMessage(Optimized));
      if (StateRecovery) {
        if (auto Error = finishStateSourceRecovery(*Module, *StateRecovery))
          return Error;
        Policy.Strength = Pipeline::OptStrength::Deep;
        Policy.LLVMLevel = llvm::OptimizationLevel::O2;
        auto Refined = Pipeline::optimizeModule(*Module, Policy);
        if (Refined.Stop == OptimizationStopReason::InputInvalid ||
            Refined.Stop == OptimizationStopReason::VerificationFailed)
          return invalid(
              llvm::Twine("contracted source optimization failed: ") +
              optimizationStopMessage(Refined));
        Result.ReconstructedCalls = StateRecovery->RewrittenCalls;
        Result.GuardedContractCalls = StateRecovery->GuardedCalls;
        Result.UnresolvedContractCalls = StateRecovery->UnresolvedCalls;
        OS << "/* Explicit isolated-state source contract: "
           << StateRecovery->RewrittenCalls << " calls reconstructed ("
           << StateRecovery->GuardedCalls << " guarded), "
           << StateRecovery->UnresolvedCalls
           << " declared gateway calls unresolved. */\n";
        if (StateContract->LocalizeBank)
          OS << "/* Explicit private writable bank: "
             << StateRecovery->LocalizedFunctions
             << " functions localized; complete state retained at boundaries. "
                "*/\n";
        if (StateRecovery->ForwardedStateLoads ||
            StateRecovery->RedundantStateStores)
          OS << "/* Proven bank effects: " << StateRecovery->BoundedStateCalls
             << " bounded call sites; " << StateRecovery->ForwardedStateLoads
             << " loads forwarded, " << StateRecovery->RedundantStateStores
             << " unchanged stores removed. */\n";
      }
    } else {
      Pipeline::promoteScaffoldingAllocas(*Module);
    }
    if (llvm::verifyModule(*Module, &llvm::errs()))
      return invalid("LLVM source transformation failed verification");
    if (Observations) {
      Options.LLVMSources = &LLVMSources;
      nameLLVMSourceEvidence(LLVMSources, Evidence);
    }
    if (!LLVMCEmitter().emit(*Module, OS, Options))
      return invalid("LLVM C emission failed");
  } else {
    std::vector<HighFunc> HighFunctions;
    MedToHighConverter Converter;
    Converter.setFuncNames(&CallNames);
    for (const auto &Med : MedFunctions) {
      if (Observations || RecordSequences) {
        Converter.setStatementObserver([&](const MedOp &Op, const HighStmt &S) {
          if (Op.Opcode == NdOp::CALL)
            return;
          HighSources.push_back(
              observeHighStatement(Med.Entry, {Op.Addr, Op.OriginSeq}, S));
        });
        Converter.setExpressionObserver([&](const MedOp &Op, const ExprPtr &E) {
          if (Op.Opcode == NdOp::CALL && E && E->Kind == ExprKind::Call)
            HighSources.push_back({Med.Entry,
                                   {Op.Addr, Op.OriginSeq},
                                   E,
                                   HighSourceKind::CallExpression,
                                   {}});
        });
      }
      auto High = Converter.convert(Med, Arch::AArch64);
      auto Flow = analyzeHighSourceFlow(High, true);
      if (!Flow.Complete)
        return invalid(
            Med.Name + ": incomplete source flow" +
            (Flow.Items.empty() ? "" : ": " + Flow.Items.front().Reason));
      HighFunctions.push_back(std::move(High));
    }
    SourceMap.HighSources = &HighSources;
    if (!HighCEmitter().emit(HighFunctions, OS, Options))
      return invalid("structured C emission failed");
  }
  OS.flush();
  if (Pseudocode) {
    if (SourceMap.Definitions.empty())
      return invalid("missing pseudocode definition");
    const size_t Prefix = SourceMap.Definitions.front().Begin;
    Result.Source.erase(0, Prefix);
    if (RecordSequences) {
      // All source offsets are UTF-8 byte positions in the text we publish.
      auto &View = *Presentation->SourceMap;
      for (auto &Definition : SourceMap.Definitions) {
        Definition.Begin -= Prefix;
        View.Definitions.push_back(Definition);
      }
      std::map<va_t, const LowFunc *> Originals;
      for (const auto &F : Presentation->Functions)
        Originals.emplace(F.Entry, &F);
      // State lowering expands one guest operation into several operations
      // and may remove superseded stores. Only retain exact original PCs
      // and sequences; never attach an ABI-only row to a guest instruction.
      auto Restore = [&](CSourceAnchor &Anchor) {
        const auto Original = Originals.find(Anchor.Function);
        if (Original == Originals.end())
          return false;
        const auto &Blocks = Original->second->Blocks;
        const auto &Indices = Sequences.at(Anchor.Function);
        for (auto &Occurrence : Anchor.Occurrences) {
          auto At =
              std::upper_bound(Blocks.begin(), Blocks.end(), Occurrence.Address,
                               [](va_t PC, const LowBlock &Block) {
                                 return PC < Block.StartAddr;
                               });
          if (At == Blocks.begin() || Occurrence.Sequence < 0)
            return false;
          const auto &Block = *std::prev(At);
          const auto &Index = Indices[Block.Id];
          if (static_cast<size_t>(Occurrence.Sequence) >= Index.size())
            return false;
          const auto Seq = Index[Occurrence.Sequence];
          if (Block.Ops[Seq].Addr != Occurrence.Address)
            return false;
          Occurrence.Sequence = Seq;
        }
        return true;
      };
      for (auto &Anchor : SourceMap.Anchors) {
        if (Anchor.Span.Begin < Prefix || !Restore(Anchor))
          continue;
        Anchor.Span.Begin -= Prefix;
        Anchor.Span.End -= Prefix;
        View.Anchors.push_back(std::move(Anchor));
      }
    }
  }
  if (Observations) {
    auto Annotated =
        annotateCSourceEvidence(Result.Source, SourceMap, Evidence);
    Result.Source =
        "/* Conditional source observations: " +
        std::to_string(Annotated.Mapped) + " mapped, " +
        std::to_string(Annotated.Unmapped) +
        " unmapped. Call ABI and runtime effects are preserved. */\n" +
        std::move(Annotated.Source);
    Result.MappedObservations = Annotated.Mapped;
    Result.UnmappedObservations = Annotated.Unmapped;
  }
  return Result;
}
} // namespace neverd
