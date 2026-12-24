//===- neverd-sbf-corpus.cpp - Isolated SBF qualification worker ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Runs one bounded corpus request through the production loader, analyzer
/// and emitters. Flushed JSON events preserve earlier evidence after a fault.
/// The Python parent owns process isolation, deadlines and atomic reports.
///
//===----------------------------------------------------------------------===//

#include "SBFRegisterTrace.h"

#include "neverd/loader/Loader.h"
#include "neverd/sbf/analysis/SBFAnalysisReport.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"
#include "neverd/sbf/analysis/SBFCallXContexts.h"
#include "neverd/sbf/analysis/SBFCallXEntryClosure.h"
#include "neverd/sbf/analysis/SBFCallXPath.h"
#include "neverd/sbf/analysis/SBFCallXQualification.h"
#include "neverd/sbf/analysis/SBFCallXRelocatedClosure.h"
#include "neverd/sbf/analysis/SBFStructuredCFG.h"
#include "neverd/sbf/emit/SBFCEmitter.h"
#include "neverd/sbf/emit/SBFLLVMEmitter.h"
#include "neverd/sbf/emit/SBFRustEmitter.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

using namespace neverd;
using namespace neverd::sbf;

namespace {
llvm::cl::opt<std::string> Input(llvm::cl::Positional, llvm::cl::Required,
                                 llvm::cl::desc("input SBF ELF"));
llvm::cl::opt<std::string> Kind(
    "kind", llvm::cl::Required,
    llvm::cl::desc("analysis, llvm, c, rust, callx-contexts, "
                   "callx-entry-closure, callx-relocated-closure, callx-path, "
                   "callx-qualification, callx-route or callx-trace"));
llvm::cl::list<unsigned> PathSlots(
    "path-slots", llvm::cl::CommaSeparated,
    llvm::cl::desc("Instruction slots on the selected path ending at a CALLX"));
llvm::cl::opt<std::string> Registers("trace-registers",
                                     llvm::cl::desc("LiteSVM .regs file"));
llvm::cl::opt<std::string>
    TraceProgram("trace-program-id",
                 llvm::cl::desc("Expected trace program ID"));
llvm::cl::opt<unsigned> AssumeCallbackStep(
    "assume-callback-step",
    llvm::cl::desc(
        "Assume the guest edge at this earlier unresolved CALLX route step"));
llvm::cl::opt<bool> AssumeFrameDiscipline(
    "assume-frame-discipline",
    llvm::cl::desc(
        "Keep the facts of unexposed route frames across passed-over "
        "calls, assuming frame-derived pointers stay in their frame"));
llvm::cl::opt<unsigned>
    OriginStep("origin-step",
               llvm::cl::desc("Trace row at the first route slot"));
llvm::cl::list<unsigned> OriginRegisters(
    "origin-register", llvm::cl::CommaSeparated,
    llvm::cl::desc("Observed registers to project at that row"));
llvm::cl::list<uint64_t> OriginWords(
    "origin-words", llvm::cl::CommaSeparated,
    llvm::cl::desc("Addresses of previously observed scratch words to retain"));
llvm::cl::opt<std::string> Owner("loader", llvm::cl::Required);
llvm::cl::opt<std::string> Chain("cluster", llvm::cl::Required);
llvm::cl::opt<std::string> Stop("stop-after", llvm::cl::init("solana"));
llvm::cl::opt<std::string> Output("output");
llvm::cl::opt<uint64_t> ScratchFlowBytes(
    "scratch-flow-bytes", llvm::cl::init(kScratchFlowRetainedByteBudget),
    llvm::cl::desc("Retained byte limit for scratch dataflow"));
llvm::cl::opt<uint64_t> MaxInput("max-input-bytes", llvm::cl::Required);
llvm::cl::opt<uint64_t> MaxOutput("max-output-bytes", llvm::cl::Required);
llvm::cl::opt<uint64_t> Slot("slot");
llvm::cl::opt<bool> ValidContiguousInput(
    "assume-valid-contiguous-input", llvm::cl::init(false),
    llvm::cl::desc("condition CALLX evidence on validateSerializedInput at "
                   "loader entry; concrete inputs must be checked separately"));

llvm::cl::opt<bool>
    ZeroHeapWord("assume-zero-heap-word", llvm::cl::init(false),
                 llvm::cl::desc("condition CALLX evidence on a separately "
                                "verified zero word at heap start"));
llvm::cl::opt<bool> NeverReturningSyscalls(
    "assume-never-returning-syscalls", llvm::cl::init(false),
    llvm::cl::desc("condition CALLX evidence on catalogued Never syscalls "
                   "not returning in the selected host runtime"));

const auto Started = std::chrono::steady_clock::now();

void event(llvm::StringRef Stage, llvm::StringRef State,
           llvm::json::Object Details = {}) {
  llvm::json::Object Row;
  Row["stage"] = Stage;
  Row["state"] = State;
  Row["elapsed_us"] = std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now() - Started)
                          .count();
  Row["details"] = std::move(Details);
  llvm::outs() << llvm::json::Value(std::move(Row)) << '\n';
  llvm::outs().flush();
}

void event(llvm::StringRef Stage, llvm::StringRef State,
           std::initializer_list<llvm::json::Object::KV> Details) {
  event(Stage, State, llvm::json::Object(Details));
}

int fail(llvm::StringRef Stage, llvm::Error Error) {
  event(Stage, "failed", {{"error", llvm::toString(std::move(Error))}});
  return 1;
}

int run() {
  const bool Trace = Kind == "callx-trace";
  const bool Route = Kind == "callx-route";
  const bool Path = Kind == "callx-path" || Route;
  if (Kind != "analysis" && Kind != "llvm" && Kind != "c" && Kind != "rust" &&
      Kind != "callx-contexts" && Kind != "callx-entry-closure" &&
      Kind != "callx-relocated-closure" && Kind != "callx-qualification" &&
      !Trace && !Path) {
    llvm::errs() << "unknown output kind\n";
    return 1;
  }
  if (((ValidContiguousInput || ZeroHeapWord) && Kind != "callx-contexts") ||
      (NeverReturningSyscalls && Kind != "callx-contexts" &&
       Kind != "callx-entry-closure")) {
    llvm::errs() << "unsupported CALLX contract for this request kind\n";
    return 1;
  }
  if (Path == PathSlots.empty()) {
    llvm::errs()
        << "--path-slots requires callx-path or callx-route and vice versa\n";
    return 1;
  }
  const bool WithOrigin = OriginStep.getNumOccurrences();
  std::optional<size_t> Callback;
  if (AssumeCallbackStep.getNumOccurrences()) {
    if (!Route || WithOrigin) {
      llvm::errs() << "--assume-callback-step requires callx-route without a "
                      "trace origin\n";
      return 1;
    }
    Callback = AssumeCallbackStep.getValue();
  }
  if (AssumeFrameDiscipline && (!Route || WithOrigin || Callback)) {
    llvm::errs() << "--assume-frame-discipline requires callx-route without a "
                    "trace origin or an assumed callback\n";
    return 1;
  }
  const bool HasRegisters = !OriginRegisters.empty();
  if ((WithOrigin && !Route) || (WithOrigin != HasRegisters) ||
      (!WithOrigin && OriginWords.getNumOccurrences())) {
    llvm::errs() << "trace origins require callx-route, --origin-step and "
                    "--origin-register\n";
    return 1;
  }
  if ((Trace || WithOrigin) != bool(Registers.getNumOccurrences()) ||
      (Trace || WithOrigin) != bool(TraceProgram.getNumOccurrences()) ||
      ((Trace || WithOrigin) && (Registers.empty() || TraceProgram.empty()))) {
    llvm::errs() << "supply --trace-registers and --trace-program-id for a "
                    "trace or trace origin\n";
    return 1;
  }
  const auto LoaderID = parseLoader(Owner);
  const auto ClusterID = parseCluster(Chain);
  const auto LastStage = parseAnalysisStage(Stop);
  const auto RequiredStage =
      Trace ? AnalysisStage::Verification
            : (Path || Kind == "callx-qualification" ? AnalysisStage::MedIR
                                                     : AnalysisStage::Solana);
  if (!LoaderID || !ClusterID || !LastStage ||
      (Kind != "analysis" && Stop.getNumOccurrences() &&
       *LastStage != RequiredStage)) {
    llvm::errs() << "invalid profile/stage combination\n";
    return 1;
  }

  event("load", "started");
  std::error_code EC;
  const uint64_t Size = std::filesystem::file_size(Input.getValue(), EC);
  if (EC || Size > MaxInput) {
    event("load", EC ? "failed" : "budget_exhausted",
          {{"error", EC ? EC.message() : "input byte budget exceeded"}});
    return 1;
  }
  auto Reader =
      neverd::Loader::create(std::filesystem::u8path(Input.getValue()));
  if (!Reader) {
    event("load", "failed", {{"error", "no supported loader"}});
    return 1;
  }
  auto Image = Reader->load(std::filesystem::u8path(Input.getValue()));
  if (!Image)
    return fail("load", Image.takeError());
  if (Image->Arch != Arch::SBF || !Image->SBF) {
    event("load", "failed", {{"error", "not an SBF ELF"}});
    return 1;
  }
  event("load", "passed",
        {{"file_bytes", static_cast<int64_t>(Size)},
         {"text_bytes", static_cast<int64_t>(Image->SBF->TextVM.Size)},
         {"version", versionName(Image->SBF->Version)},
         {"machine", Image->SBF->Machine},
         {"relocations", static_cast<int64_t>(Image->Relocations.size())}});

  AnalyzeOptions Options;
  Options.StopAfter = Kind == "analysis" ? *LastStage : RequiredStage;
  Options.ScratchFlowByteLimit = ScratchFlowBytes;
  Options.Profile.OwningLoader = *LoaderID;
  Options.Profile.OnCluster = *ClusterID;
  if (Slot.getNumOccurrences())
    Options.Profile.Slot = Slot;
  Options.Observer = [](AnalysisStage Stage, AnalysisStageState State,
                        const SBFProgram &Program) {
    llvm::json::Object Details;
    if (State == AnalysisStageState::Passed) {
      Details["coverage"] = analysisCoverage(Program);
      Details["runtime_features"] =
          static_cast<int64_t>(Program.ActiveRuntimeFeatures);
      Details["version"] = versionName(Program.Low.TheVersion);
      if (Stage == AnalysisStage::Verification) {
        Details["policy"] = "requisite";
        Details["local_preflight"] = "not_requested";
      }
      if (Stage == AnalysisStage::HighIR)
        Details["whole_program_structured"] =
            buildStructuredControlFlow(Program).has_value();
    }
    event(analysisStageName(Stage), analysisStageStateName(State),
          std::move(Details));
  };
  auto Program = analyze(*Image, Options);
  if (!Program) {
    event("analysis_error", "failed",
          {{"error", llvm::toString(Program.takeError())}});
    return 1;
  }
  if (Kind == "analysis")
    return 0;

  event(Kind, "started");
  llvm::json::Object OutputDetails;
  auto Text = [&]() -> llvm::Expected<std::string> {
    if (Trace) {
      auto Witness = checkRegisterTrace(
          *Program, Image->Raw, std::filesystem::u8path(Registers.getValue()),
          TraceProgram.getValue(), MaxInput);
      if (!Witness)
        return Witness.takeError();
      return llvm::formatv("{0:2}\n", llvm::json::Value(std::move(*Witness)))
          .str();
    }
    if (Path) {
      std::optional<RegisterTraceOrigin> Origin;
      llvm::json::Object Provenance;
      if (WithOrigin) {
        Origin.emplace(RegisterTraceOrigin{OriginStep, PathSlots.front(),
                                           OriginRegisters, OriginWords});
        auto Checked = checkRegisterTrace(
            *Program, Image->Raw, std::filesystem::u8path(Registers.getValue()),
            TraceProgram.getValue(), MaxInput, &*Origin);
        if (!Checked)
          return Checked.takeError();
        Provenance["program_id"] = TraceProgram.getValue();
        Provenance["registers_sha256"] =
            Checked->getString("registers_sha256")->str();
        Provenance["step"] = static_cast<int64_t>(Origin->Step);
        if (Origin->Registers.size() == 1) {
          Provenance["register"] = Origin->Registers.front();
        } else {
          llvm::json::Array Selected;
          for (unsigned Reg : Origin->Registers)
            Selected.push_back(Reg);
          Provenance["registers"] = std::move(Selected);
        }
        llvm::json::Array Words;
        for (uint64_t Address : OriginWords)
          if (Origin->Facts.Scratch.Values
                  .loadValues(
                      RegisterValue{RegisterValue::Kind::Constant, Address, 0},
                      sizeof(uint64_t))
                  .singleton()
                  .ValueKind == RegisterValue::Kind::Constant)
            Words.push_back(Address);
        Provenance["observed_word_addresses"] = std::move(Words);
      }
      auto Bound = Route ? proveCallXRoute(*Program, PathSlots,
                                           Origin ? &Origin->Facts : nullptr,
                                           Callback, AssumeFrameDiscipline)
                         : proveCallXPath(*Program, PathSlots);
      if (!Bound)
        return Bound.takeError();
      llvm::json::Array Sequence;
      for (unsigned Slot : PathSlots)
        Sequence.push_back(static_cast<int64_t>(Slot));
      llvm::json::Object JSON{
          {"schema", 1},
          {"scope", Route ? "conditional_on_call_route"
                          : "conditional_on_instruction_path"},
          {"path_slots", std::move(Sequence)},
          {"callx_slot",
           static_cast<int64_t>(PathSlots[PathSlots.size() - 1])}};
      if (Origin) {
        JSON["scope"] = "conditional_on_projected_trace_origin_and_call_route";
        JSON["origin"] = std::move(Provenance);
      }
      if (AssumeFrameDiscipline)
        JSON["scope"] = "conditional_on_frame_discipline_and_call_route";
      if (Callback) {
        JSON["scope"] = "conditional_on_assumed_callback_and_call_route";
        JSON["assumed_callback"] = llvm::json::Object{
            {"step", static_cast<int64_t>(*Callback)},
            {"callx_slot", static_cast<int64_t>(PathSlots[*Callback])},
            {"entry_slot", static_cast<int64_t>(PathSlots[*Callback + 1])}};
      }
      if (*Bound)
        JSON["target_slot"] = static_cast<int64_t>(**Bound);
      return llvm::formatv("{0:2}\n", llvm::json::Value(std::move(JSON))).str();
    }
    if (Kind == "callx-entry-closure") {
      auto Proof = proveCallXEntryClosure(*Program, NeverReturningSyscalls);
      if (!Proof)
        return Proof.takeError();
      const auto Slots = [](const auto &Values) {
        llvm::json::Array Array;
        for (size_t Slot : Values)
          Array.push_back(static_cast<int64_t>(Slot));
        return Array;
      };
      const bool Closed = Proof->OpenTransfers.empty();
      OutputDetails["closed"] = Closed;
      OutputDetails["proven_unreachable"] =
          static_cast<int64_t>(Proof->UnreachableSlots.size());
      llvm::json::Object JSON{
          {"schema", 1},
          {"closed", Closed},
          {"loader_entry_slot", static_cast<int64_t>(Program->Low.EntrySlot)},
          {"assume_never_returning_syscalls",
           NeverReturningSyscalls.getValue()},
          {"instruction_visits",
           static_cast<int64_t>(Proof->InstructionVisits)},
          {"block_states", static_cast<int64_t>(Proof->BlockStates)},
          {"open_transfers", Slots(Proof->OpenTransfers)}};
      llvm::json::Array LiteralTargets;
      for (const auto &[Use, Bound] : Proof->EntryLiteralTargets)
        LiteralTargets.push_back(llvm::json::Object{
            {"invocation_entry_slot", static_cast<int64_t>(Use.first)},
            {"callx_slot", static_cast<int64_t>(Use.second)},
            {"target_slots", Slots(Bound)}});
      JSON["invocation_literal_bounds"] = std::move(LiteralTargets);
      if (Closed) {
        JSON["unreachable_slots"] = Slots(Proof->UnreachableSlots);
        llvm::json::Array Targets;
        for (const auto &[Site, Bound] : Proof->TargetSlots)
          Targets.push_back(
              llvm::json::Object{{"callx_slot", static_cast<int64_t>(Site)},
                                 {"target_slots", Slots(Bound)}});
        JSON["target_upper_bounds"] = std::move(Targets);
      }
      return llvm::formatv("{0:2}\n", llvm::json::Value(std::move(JSON))).str();
    }
    if (Kind == "callx-qualification") {
      auto Report = qualifyCallX(*Program);
      if (!Report)
        return Report.takeError();
      auto JSON = callXQualificationJSON(*Report);
      for (llvm::StringRef Key : {"site_count", "conditional_targets",
                                  "conditional_exclusions", "unresolved"})
        OutputDetails[Key] = *JSON.getInteger(Key);
      return llvm::formatv("{0:2}\n", llvm::json::Value(std::move(JSON))).str();
    }
    if (Kind == "callx-relocated-closure") {
      auto Proof = proveCallXRelocatedClosure(*Program);
      if (!Proof)
        return Proof.takeError();
      const auto Slots = [](const auto &Values) {
        llvm::json::Array Array;
        for (size_t Slot : Values)
          Array.push_back(static_cast<int64_t>(Slot));
        return Array;
      };
      OutputDetails["closed"] = Proof->Closed;
      OutputDetails["proven_unreachable"] =
          static_cast<int64_t>(Proof->UnreachableSlots.size());
      llvm::json::Object JSON{
          {"schema", 1},
          {"premise",
           llvm::json::Array{
               "callx_targets_are_verbatim_image_code_addresses",
               "vtable_entries_are_reached_through_addresses_inside_it"}},
          {"closed", Proof->Closed},
          {"vtables", static_cast<int64_t>(Proof->VTables)},
          {"unreferenced_vtable_shapes",
           static_cast<int64_t>(Proof->UnreferencedVTableShapes)},
          {"loose_code_words", static_cast<int64_t>(Proof->LooseCodeWords)},
          {"loader_entry_slot", static_cast<int64_t>(Program->Low.EntrySlot)},
          {"reachable_slots", static_cast<int64_t>(Proof->ReachableSlots)},
          {"panic_only_materializations",
           Slots(Proof->PanicOnlyMaterializations)},
          {"panic_sinks", Slots(Proof->PanicSinks)},
          {"released_slots", Slots(Proof->ReleasedSlots)}};
      llvm::json::Array Ranges;
      for (const auto &[Begin, End] : Proof->ReachableRanges)
        Ranges.push_back(llvm::json::Array{static_cast<int64_t>(Begin),
                                           static_cast<int64_t>(End)});
      JSON["reachable_ranges"] = std::move(Ranges);
      if (!Proof->PendingGuards.empty()) {
        llvm::json::Array Pending;
        for (const auto &Guard : Proof->PendingGuards)
          Pending.push_back(
              llvm::json::Object{{"slot", static_cast<int64_t>(Guard.Slot)},
                                 {"requires_absent_indirect_entries",
                                  Slots(Guard.IndirectEntries)}});
        JSON["pending_guards"] = std::move(Pending);
      }
      if (Proof->Closed)
        JSON["unreachable_slots"] = Slots(Proof->UnreachableSlots);
      return llvm::formatv("{0:2}\n", llvm::json::Value(std::move(JSON))).str();
    }
    if (Kind == "callx-contexts") {
      CallXContextOptions ContextOptions;
      ContextOptions.AssumeValidContiguousInput = ValidContiguousInput;
      ContextOptions.AssumeZeroHeapWord = ZeroHeapWord;
      ContextOptions.AssumeNeverReturningSyscalls = NeverReturningSyscalls;
      auto Report = recoverCallXContexts(*Program, ContextOptions);
      if (!Report)
        return Report.takeError();
      auto JSON = callXContextReportJSON(*Program, *Report);
      const auto &Sites = *JSON.getArray("callx_sites");
      int64_t WithTarget = 0;
      for (const auto &Site : Sites) {
        const auto &Row = *Site.getAsObject();
        WithTarget += !Row.getArray("conditional_target_slots")->empty() ||
                      !Row.getArray("conditional_target_sets")->empty();
      }
      OutputDetails["site_coverage"] = llvm::json::Object{
          {"sites", static_cast<int64_t>(Sites.size())},
          {"with_target", WithTarget},
          {"with_singleton",
           *JSON.getInteger("callx_sites_with_proven_context")},
          {"with_target_set",
           *JSON.getInteger("callx_sites_with_proven_target_set_context")}};
      OutputDetails["specialization_budget_exhausted"] =
          Report->SpecializationBudgetExhausted;
      return llvm::formatv("{0:2}\n", llvm::json::Value(std::move(JSON))).str();
    }
    if (Kind == "c")
      return emitC(*Program);
    if (Kind == "rust")
      return emitRust(*Program);
    llvm::LLVMContext Context;
    auto Module = emitLLVM(*Program, Context);
    if (!Module)
      return Module.takeError();
    std::string Diagnostic;
    llvm::raw_string_ostream Stream(Diagnostic);
    if (llvm::verifyModule(**Module, &Stream))
      return llvm::make_error<llvm::StringError>(
          Diagnostic, llvm::inconvertibleErrorCode());
    return emitLLVMText(**Module);
  }();
  if (!Text)
    return fail(Kind, Text.takeError());
  if (Text->size() > MaxOutput) {
    event(Kind, "budget_exhausted",
          {{"error", "output byte budget exceeded"},
           {"output_bytes", static_cast<int64_t>(Text->size())}});
    return 1;
  }
  if (!Output.empty()) {
    llvm::raw_fd_ostream Stream(Output, EC);
    if (EC)
      return fail(Kind, llvm::errorCodeToError(EC));
    Stream << *Text;
    Stream.close();
    if (Stream.has_error())
      return fail(Kind, llvm::errorCodeToError(Stream.error()));
  }
  OutputDetails["output_bytes"] = static_cast<int64_t>(Text->size());
  OutputDetails["module_verified"] = Kind == "llvm";
  event(Kind, "passed", std::move(OutputDetails));
  return 0;
}
} // namespace

int main(int Argc, char **Argv) {
  llvm::InitLLVM Init(Argc, Argv);
  llvm::cl::ParseCommandLineOptions(Argc, Argv,
                                    "SBF corpus qualification worker\n");
  return run();
}
