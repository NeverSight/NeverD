//===- EngineBackend.cpp - The engine in this process ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The worker's engine, run in a query host process: one binary, and
/// no process boundary or framing between a query and its answer.
///
//===----------------------------------------------------------------------===//

#include "ARMModes.h"
#include "Backend.h"
#include "Tools.h"
#include "neverd-worker/Engine.h"

#include <stdexcept>

namespace neverd::binary_tools {
EngineBackend::EngineBackend(worker::Engine &Session) : Engine(&Session) {}

EngineBackend::EngineBackend(std::unique_ptr<worker::Engine> Owned)
    : OwnedEngine(std::move(Owned)), Engine(OwnedEngine.get()) {}

EngineBackend::~EngineBackend() = default;

bool EngineBackend::offers(const std::string &Operation) const {
  // An image the engine loaded is no WebAssembly module.
  if (Operation == WasmSourceOperation || Operation == WasmModuleOperation ||
      Operation == PythonCodeOperation || Operation == PythonListOperation)
    return false;
  const auto *Query = findAnalysisQuery(Operation);
  return !Query || worker::Engine::offersAnalysis(*Query);
}

Json EngineBackend::query(const std::string &Operation, const Json &Payload,
                          const std::optional<std::string> &ExpectedRevision) {
  // The worker's response, as its executor builds one.
  Json Response{
      {"protocol_major", 1}, {"type", "response"}, {"operation", Operation}};
  try {
    if (ExpectedRevision && *ExpectedRevision != Engine->revision())
      throw transport::Error(
          "stale_revision",
          "Project revision changed; refresh before retrying");
    if (Operation == arm_modes::AssumeOperation) {
      // The same file decoded again with the given function modes. A
      // read-only open saves no load choice, and a refused one keeps the
      // session as it was.
      const auto Metadata = Engine->execute("metadata", Json::object());
      Engine->execute("open", {{"path", member(Metadata, "path")},
                               {"read_only", true},
                               {"warm", true},
                               {"arm_function_modes",
                                member(Payload, "arm_function_modes")}});
      Response["payload"] = Json::object();
    } else {
      auto Reply = Engine->executeResponse(Operation, Payload);
      // A cached page comes encoded, as the worker frames it.
      Response["payload"] = Reply.encoded
                                ? transport::parseJson(Reply.encoded->text(),
                                                       worker::MaxBackendBytes)
                                : std::move(Reply.value);
    }
    Response["status"] = "ok";
  } catch (const transport::Error &Failure) {
    Response["status"] =
        Failure.code == "budget_exceeded" ? "budget_exceeded" : "error";
    Response["payload"] = Failure.detail;
    Response["error"] = {{"code", Failure.code}, {"message", Failure.what()}};
  } catch (const std::exception &Failure) {
    Response["status"] = "error";
    Response["payload"] = Json::object();
    Response["error"] = {{"code", "engine_error"}, {"message", Failure.what()}};
  }
  Response["revision"] = Engine->revision();
  Response["project_id"] = Engine->projectId();
  Response["analysis_state"] = Engine->analyzed() ? "complete" : "not_analyzed";
  return Response;
}

bool EngineBackend::hasIdleWork() const { return Engine->hasIdleWork(); }

bool EngineBackend::idleStep() {
  try {
    return Engine->idleStep();
  } catch (const std::exception &) {
    // A failed step leaves its error in the engine's background state, and
    // the request that needs its result reports it.
    return true;
  }
}

} // namespace neverd::binary_tools
