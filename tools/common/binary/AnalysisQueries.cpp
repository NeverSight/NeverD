//===- AnalysisQueries.cpp - Bounded analysis queries        -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The same closed schemas constrain MCP, direct worker and GUI broker reads.
///
//===----------------------------------------------------------------------===//

#include "Tools.h"

#include "neverd/emulation/DriverProfile.h"
#include "neverd/sdk/NeverDCAPISymbolic.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

namespace neverd::binary_tools {
namespace {
using namespace neverd::limits::binary_tools;
namespace driver = neverd::emulation::profile;
namespace process {
#define NEVERD_PROCESS_LIMIT(Name, Value)                                      \
  inline constexpr std::uint64_t Name = Value;
#define NEVERD_PROCESS_CALL_VALUE(Name, Value)                                 \
  inline constexpr unsigned Name = Value;
#include "neverd/emulation/ProcessProfile.def"
#undef NEVERD_PROCESS_CALL_VALUE
#undef NEVERD_PROCESS_LIMIT
} // namespace process

Json positive(std::uint64_t Max) {
  return {{"type", "integer"}, {"minimum", 1}, {"maximum", Max}};
}

Json text(unsigned Max) {
  return {{"type", "string"}, {"minLength", 1}, {"maxLength", Max}};
}

Json array(Json Items, unsigned Max) {
  return {{"type", "array"}, {"items", std::move(Items)}, {"maxItems", Max}};
}

Json object(Json Properties, std::vector<std::string> Required = {}) {
  Json Schema{{"type", "object"},
              {"properties", std::move(Properties)},
              {"additionalProperties", false}};
  if (!Required.empty())
    Schema["required"] = std::move(Required);
  return Schema;
}

std::vector<AnalysisQuery> catalog() {
  const Json Address = address();
  const Json Flag{{"type", "boolean"}};
  const Json Hex{{"type", "string"}, {"format", "hex64"}};
  const Json Expression{{"expression", text(kQueryMaxExpression)},
                        {"width", positive(kQueryMaxWidth)}};
  auto Simplification = Expression;
  Simplification["deep"] = Flag;
  static_assert(kQueryMaxModels <= NEVERD_SOLVE_CONSTRAINTS_MAX_MODELS_V2);
  const Json Constraint{{"expression", text(kQueryMaxConstraint)},
                        {"width", positive(kQueryMaxWidth)},
                        {"models", positive(kQueryMaxModels)}};
  const Json Seed =
      object({{"offset",
               {{"type", "integer"},
                {"minimum", 0},
                {"maximum", std::numeric_limits<std::uint32_t>::max()}}},
              {"bytes", positive(sizeof(std::uint64_t))},
              {"value", Hex}},
             {"offset", "bytes", "value"});
  static_assert(kQueryMaxRegisterSeeds <=
                NEVERD_LOWIR_CONCOLIC_MAX_REGISTER_SEEDS_V1);
  const Json Profiles = Json::array({
#define NEVERD_PROCESS_PROFILE(Name, Text) Text,
#include "neverd/emulation/ProcessProfile.def"
#undef NEVERD_PROCESS_PROFILE
  });

  return {
      {"symbolic_explore", "neverd_symbolic_explore_json",
       "Explore bounded native LowIR paths. Request include_expressions for "
       "predicates. Check exact, complete and unmodelledOps before drawing "
       "conclusions.",
       object({{"address", Address},
               {"max_steps", positive(kQueryMaxSteps)},
               {"max_paths", positive(kQueryMaxPaths)},
               {"max_block_visits", positive(kQueryMaxVisits)},
               {"include_expressions", Flag}},
              {"address"})},
      {"concolic_execute", "neverd_lowir_concolic_json_v1",
       "Trace one native LowIR function from optional entry register seeds "
       "(register-file byte offset, bytes, 0x value). Reports bounded branch "
       "alternatives with replay status, never exhaustive.",
       object({{"address", Address},
               {"register_seeds", array(Seed, kQueryMaxRegisterSeeds)},
               {"max_steps", positive(kQueryMaxSteps)},
               {"max_block_visits", positive(kQueryMaxVisits)},
               {"max_loop_iterations", positive(kQueryMaxVisits)},
               {"max_flip_attempts", positive(kQueryMaxFlipAttempts)},
               {"max_candidates", positive(kQueryMaxFlipAttempts)}},
              {"address"})},
      {"simplify_expression", "neverd_simplify_expr_json",
       "Simplify an infix bitvector expression, e.g. (x ^ y) + 2*(x & y). "
       "Width defaults to 32 bits; deep defaults to true. Returns cost and "
       "evidence.",
       object(std::move(Simplification), {"expression"}),
       /*ReadsImage=*/false},
      {"solve_constraints", "neverd_solve_constraints_json_v2",
       "Solve infix bitvector constraints copied from C (nonzero is true, && "
       "joins predicates, unsigned by default, x#8 sets a width, e.g. x + 1 "
       "== 0 && x > 0). Width defaults to 32 bits. Returns sat with a model, "
       "unsat, or unknown with a reason. models > 1 lists up to that many "
       "distinct models; exhausted true proves there are no others.",
       object(Constraint, {"expression"}),
       /*ReadsImage=*/false},
      {"emulate_process", "neverd_emulate_process_json",
       "Run the opened program in a bounded emulator, never on the host, to "
       "see what it prints and returns for chosen arguments and input: check a "
       "candidate flag or key against the real program, or watch what static "
       "reading leaves unclear. Choose an explicit profile: linux-elf64-v1 for "
       "an x86-64 or AArch64 Linux ELF program, static or dynamic; "
       "android-aarch64-api28-v1 or android-x86_64-api28-v1 for an Android "
       "native library of the corresponding architecture entered at "
       "android.entry_symbol; windows-pe64-v1 for a 64-bit Windows PE. "
       "arguments is guest argv and "
       "environment its NAME=value strings; Android uses "
       "android.entry_symbol and optional hex arguments instead. A "
       "linux-elf64-v1 guest reads stdin text, or stdin_hex bytes, from a pipe "
       "that then reaches end of file; without either, reading stdin stops. "
       "Its clocks read 2026-01-01 00:00:00 UTC, or unix_time seconds since "
       "1970, stand still while it computes and advance by its sleeps without "
       "waiting. "
       "It sees no files except, for a dynamically linked program, its "
       "interpreter and the libraries it needs, taken from the host's Linux "
       "libraries; opening any other path fails with ENOENT, and relative "
       "names resolve from /. Signals start at "
       "their default dispositions. A C library "
       "fully buffers stdout on a pipe, so output appears only once the guest "
       "flushes or exits. Threads are not modeled: a program that starts one, "
       "as "
       "a Go program does at startup, stops. Checked emulation runs on the "
       "order of 100000 "
       "instructions a second, so a run of millions takes minutes: check "
       "candidates with it rather than search for them by running. Budgets "
       "default to 2000000 instructions and 60 s (C library startup alone "
       "takes about 200000), and a run cannot be interrupted before its "
       "deadline. Requires CPU emulation. Check "
       "stop_reason, exit_status and stdout.",
       object({{"profile", {{"type", "string"}, {"enum", Profiles}}},
               {"backend", {{"type", "string"}, {"enum", {"auto", "unicorn"}}}},
               {"instruction_limit", positive(kQueryEmulateMaxInstructions)},
               {"event_limit", positive(kQueryEmulateMaxEvents)},
               {"timeout_microseconds", positive(kQueryEmulateMaxMicroseconds)},
               {"arguments",
                array(text(kQueryMaxArgumentLength), kQueryMaxArguments)},
               {"environment",
                array(text(kQueryMaxArgumentLength), kQueryMaxArguments)},
               {"stdin",
                {{"type", "string"}, {"maxLength", kQueryEmulateMaxInput}}},
               {"stdin_hex",
                {{"type", "string"},
                 {"maxLength", 2 * kQueryEmulateMaxInput},
                 {"format", "hex-bytes"}}},
               {"unix_time",
                {{"type", "integer"},
                 {"minimum", 0},
                 {"maximum", kQueryEmulateMaxUnixTime}}},
               {"android",
                object({{"entry_symbol", text(kQueryMaxArgumentLength)},
                        {"arguments", array(Hex, process::MaxArguments)}},
                       {"entry_symbol"})}},
              {"profile"})},
      {"emulate_driver_init", "neverd_emulate_driver_json",
       "Emulate only the opened x64 WDM driver file's initialization in a "
       "bounded guest. No host loading or request scenarios. Requires driver "
       "emulation. A returned stop need not mean successful initialization.",
       object({{"instruction_limit", positive(driver::DefaultInstructionLimit)},
               {"event_limit", positive(driver::DefaultEventLimit)},
               {"timeout_milliseconds",
                positive(driver::DefaultTimeoutMilliseconds)}})},
      {"optimize_llvm_ir", "neverd_optimize_llvm_ir_json_v1",
       "Optimize a supplied, optionally edited, textual LLVM IR module on a "
       "copy. Returns outputIR and verification/stop details; no execution or "
       "project changes. To edit a function, first read all pages with "
       "read_decompilation, representation=llvm, prelude=true, exact=true "
       "and format=json. For pass selection use llvmc and source_options.",
       object({{"ir", text(kQueryMaxModule)},
               {"max_rounds", positive(sdk::kDefaultOptimizationRounds)}},
              {"ir"}),
       /*ReadsImage=*/false},
  };
}

} // namespace

const std::vector<AnalysisQuery> &analysisQueries() {
  static const auto Queries = catalog();
  return Queries;
}

const AnalysisQuery *findAnalysisQuery(std::string_view Operation) {
  const auto &Queries = analysisQueries();
  const auto It = std::find_if(
      Queries.begin(), Queries.end(),
      [Operation](const auto &Query) { return Operation == Query.Name; });
  return It == Queries.end() ? nullptr : &*It;
}

} // namespace neverd::binary_tools
