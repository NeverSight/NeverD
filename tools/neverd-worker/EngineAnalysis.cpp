//===- EngineAnalysis.cpp - Read-only analysis queries --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Adapt closed worker requests to the loaded engine's optional C ABI. The
/// worker never invokes a CLI, accepts an image path, or loads a pass plugin.
///
//===----------------------------------------------------------------------===//

#include "Engine.h"
#include "EngineSymbols.h"
#include "ResourceLimits.h"
#include "common/binary/Tools.h"

#include "neverd/emulation/DriverProfile.h"
#include "neverd/sdk/NeverDCAPIEmulation.h"
#include "neverd/sdk/NeverDCAPIOptimize.h"
#include "neverd/sdk/NeverDCAPIProcess.h"
#include "neverd/sdk/NeverDCAPISimplify.h"
#include "neverd/sdk/NeverDCAPISymbolic.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::worker {
namespace {
/// The SDK's cancel probe over the active request's cancellation.
int requestCancelled(void *Context) {
  const auto &Cancelled = *static_cast<const std::function<bool()> *>(Context);
  return Cancelled && Cancelled();
}

/// The environment `printf input | guest` declares for a Linux guest: its
/// standard streams are pipes, stdin holding the input and then end of file;
/// the file catalogue is empty, so every open is ENOENT; and the kernel has no
/// rseq, as one built without CONFIG_RSEQ. Without input, reading stdin stops.
void declareLinuxEnvironment(Json &Options,
                             const std::optional<std::string> &InputHex) {
  using namespace limits::worker;
  const auto Pipe = [](std::uint64_t Inode) {
    const Json Epoch{{"seconds", 0}, {"nanoseconds", 0}};
    return Json{{"device", kGuestPipeDevice},
                {"inode", Inode},
                {"mode", kGuestPipeMode},
                {"link_count", 1},
                {"uid", kGuestIdentity},
                {"gid", kGuestIdentity},
                {"size", 0},
                {"block_size", kGuestPipeBlockSize},
                {"blocks", 0},
                {"access_time", Epoch},
                {"modification_time", Epoch},
                {"change_time", Epoch}};
  };
  Json Files{{"files", Json::array()},
             {"stream_metadata",
              {{"stdin", Pipe(kGuestPipeFirstInode)},
               {"stdout", Pipe(kGuestPipeFirstInode + 1)},
               {"stderr", Pipe(kGuestPipeFirstInode + 2)}}}};
  if (InputHex)
    Files["stdin_hex"] = *InputHex;
  Options["linux_files"] = std::move(Files);
  Options["linux_kernel"] = {{"unavailable_syscalls", {"rseq"}}};
}

std::string hexOf(std::string_view Bytes) {
  static constexpr char Digits[] = "0123456789abcdef";
  std::string Hex;
  Hex.reserve(Bytes.size() * 2);
  for (unsigned char Byte : Bytes) {
    Hex += Digits[Byte >> 4];
    Hex += Digits[Byte & 15];
  }
  return Hex;
}

template <typename Function>
Function resolve(const binary_tools::AnalysisQuery &Query) {
  const auto Entry = engineSymbol<Function>(Query.Symbol);
  if (!Entry)
    throw Error("unsupported",
                std::string("This engine does not publish ") + Query.Name);
  return Entry;
}
} // namespace

bool Engine::offersAnalysis(const binary_tools::AnalysisQuery &Query) {
  if (!engineSymbol<void (*)()>(Query.Symbol))
    return false;
  // Old libraries exported guest stubs even in a build without emulation.
  // Preserve symbol-based discovery when the linked SDK predates the mask.
  const std::string_view Name = Query.Name;
  if (Name != "emulate_process" && Name != "emulate_driver_init")
    return true;
  const auto Features = engineSymbol<decltype(&neverd_emulation_features_v1)>(
      "neverd_emulation_features_v1");
  if (!Features)
    return true;
  const auto Required = Name == "emulate_process" ? NEVERD_EMULATION_PROCESS
                                                  : NEVERD_EMULATION_DRIVER;
  return (Features() & Required) != 0;
}

Json Engine::analysisQuery(const binary_tools::AnalysisQuery &Query,
                           const Json &Payload) {
  try {
    binary_tools::validate(Payload, Query.Schema);
  } catch (const binary_tools::QueryError &Problem) {
    throw Error("invalid_request", Problem.Message);
  }

  using namespace neverd::limits::binary_tools;
  const std::string_view Name = Query.Name;
  // Keep SDK spelling, nulls, precision and partial reports. In particular a
  // guest stop or an incomplete walk is evidence, not a transport failure.
  const auto Report = [this](const char *Raw) {
    return transport::parseBackendJson(backendText(Raw, false));
  };
  if (Name == "symbolic_explore" || Name == "concolic_execute") {
    const auto Entry =
        functionEntry(parseAddress(stringField(Payload, "address")));
    prepareFunction(Entry, "low");
    if (Name == "symbolic_explore") {
      neverd_symbolic_explore_options Options{};
      Options.struct_size = sizeof(Options);
      Options.max_steps = Payload.value("max_steps", kQueryMaxSteps);
      Options.max_paths = Payload.value("max_paths", kQueryMaxPaths);
      Options.max_block_visits = Payload.value("max_block_visits", 0u);
      Options.include_expressions = Payload.value("include_expressions", false);
      const auto Explore =
          resolve<decltype(&neverd_symbolic_explore_json)>(Query);
      return Report(Explore(session_, Entry, &Options));
    }
    std::vector<neverd_lowir_concolic_register_seed_v1> Seeds;
    if (const auto It = Payload.find("register_seeds"); It != Payload.end())
      for (const auto &Seed : *It)
        Seeds.push_back({Seed.at("offset").get<std::uint64_t>(),
                         parseAddress(stringField(Seed, "value")),
                         Seed.at("bytes").get<std::uint32_t>(), 0});
    neverd_lowir_concolic_options_v1 Options{};
    Options.struct_size = sizeof(Options);
    Options.register_seeds = Seeds.data();
    Options.register_seed_count = Seeds.size();
    Options.max_steps = Payload.value("max_steps", kQueryMaxSteps);
    Options.max_block_visits = Payload.value("max_block_visits", 0u);
    Options.max_loop_iterations = Payload.value("max_loop_iterations", 0u);
    Options.max_flip_attempts =
        Payload.value("max_flip_attempts", kQueryMaxFlipAttempts);
    Options.max_candidates =
        Payload.value("max_candidates", kQueryMaxFlipAttempts);
    const auto Trace = resolve<decltype(&neverd_lowir_concolic_json_v1)>(Query);
    return Report(Trace(session_, Entry, &Options));
  }
  if (Name == "simplify_expression" || Name == "solve_constraints") {
    const auto &Expression =
        Payload.at("expression").get_ref<const std::string &>();
    const auto Width = Payload.value("width", sdk::kDefaultSymbolicWidth);
    if (Name == "simplify_expression") {
      const auto Simplify =
          resolve<decltype(&neverd_simplify_expr_json)>(Query);
      return Report(
          Simplify(Expression.c_str(), Width, Payload.value("deep", true)));
    }
    // The whole request shares the budgets, and a cancelled request stops
    // the search, so it does not hold the worker after the client has gone.
    neverd_solve_constraints_options_v2 Options{};
    Options.struct_size = sizeof(Options);
    Options.models = Payload.value("models", 1u);
    Options.max_conflicts = kQuerySolverMaxConflicts;
    Options.max_propagations = kQuerySolverMaxPropagations;
    Options.max_watch_visits = kQuerySolverMaxWatchVisits;
    Options.max_gates = kQuerySolverMaxGates;
    Options.cancel = requestCancelled;
    Options.context = &cancelled_;
    const auto Solve =
        resolve<decltype(&neverd_solve_constraints_json_v2)>(Query);
    return Report(Solve(Expression.c_str(), Width, &Options));
  }
  if (Name == "optimize_llvm_ir") {
    neverd_optimize_llvm_ir_options Options{};
    Options.struct_size = sizeof(Options);
    Options.max_rounds =
        Payload.value("max_rounds", sdk::kDefaultOptimizationRounds);
    const auto Optimize =
        resolve<decltype(&neverd_optimize_llvm_ir_json_v1)>(Query);
    return Report(Optimize(
        Payload.at("ir").get_ref<const std::string &>().c_str(), &Options));
  }
  // Both emulators open the complete original file, not in-memory overlays.
  const auto Path = checkedInputPath();
  if (Name == "emulate_process") {
    const auto Emulate = resolve<decltype(&neverd_emulate_process_json)>(Query);
    const auto Profile = stringField(Payload, "profile");
    auto Options = Payload;
    Options.erase("profile");
    for (const auto &[Key, Value] :
         {std::pair<const char *, std::uint64_t>{
              "instruction_limit", kQueryEmulateDefaultInstructions},
          {"event_limit", kQueryEmulateDefaultEvents},
          {"timeout_microseconds", kQueryEmulateDefaultMicroseconds}})
      if (!Options.contains(Key))
        Options[Key] = Value;
    if (Options.contains("stdin") && Options.contains("stdin_hex"))
      throw Error("invalid", "Give stdin or stdin_hex, not both");
    std::optional<std::string> Input;
    if (const auto Text = Options.find("stdin"); Text != Options.end()) {
      Input = hexOf(Text->get_ref<const std::string &>());
      Options.erase(Text);
    } else if (const auto Hex = Options.find("stdin_hex");
               Hex != Options.end()) {
      Input = Hex->get<std::string>();
      Options.erase(Hex);
    }
    if (Profile == "linux-elf64-v1")
      declareLinuxEnvironment(Options, Input);
    else if (Input)
      throw Error("invalid", "stdin applies to linux-elf64-v1 guests only");
    return Report(Emulate(session_, Path.c_str(), Profile.c_str(),
                          Options.dump().c_str()));
  }
  if (Name == "emulate_driver_init") {
    namespace profile = neverd::emulation::profile;
    const auto Emulate = resolve<decltype(&neverd_emulate_driver_json)>(Query);
    neverd_driver_options_v1 Options{};
    Options.struct_size = sizeof(Options);
    Options.instruction_limit =
        Payload.value("instruction_limit", profile::DefaultInstructionLimit);
    Options.memory_limit = profile::DefaultMemoryLimit;
    Options.event_limit =
        Payload.value("event_limit", profile::DefaultEventLimit);
    Options.timeout_milliseconds = Payload.value(
        "timeout_milliseconds", profile::DefaultTimeoutMilliseconds);
    return Report(Emulate(session_, nullptr, &Options));
  }
  throw Error("unsupported", "Unknown analysis query");
}

} // namespace neverd::worker
