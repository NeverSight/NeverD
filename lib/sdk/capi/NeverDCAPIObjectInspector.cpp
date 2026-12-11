//===- NeverDCAPIObjectInspector.cpp - Artifact inspection C API ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Decode one versioned request and return an owned report to all frontends.
//
//===----------------------------------------------------------------------===//

#include "neverd/sdk/NeverDCAPIObjectInspector.h"

#include "ArtifactInspection.h"

#include "neverd/object/Limits.h"
#include "neverd/object/ObjectInspector.h"

#include "llvm/Support/FormatVariadic.h"

#include <cstdlib>
#include <cstring>
#include <exception>

const char *neverd_object_inspector_json_v1(const char *Path,
                                            const char *Request,
                                            neverd_cancel_probe_fn Stop,
                                            void *Context) {
  try {
    const llvm::StringRef Filename = Path ? Path : "";
    const llvm::StringRef TextRequest = Request ? Request : "{}";
    auto Settings =
        TextRequest.size() <= neverd::object::limits::kMaxRequestBytes
            ? llvm::json::parse(TextRequest)
            : llvm::Expected<llvm::json::Value>(llvm::createStringError(
                  llvm::inconvertibleErrorCode(),
                  "Object request exceeds byte budget"));
    llvm::json::Object Report;
    if (!Settings) {
      Report = llvm::json::Object{
          {"schema_version", 1},
          {"status", "error"},
          {"diagnostic",
           llvm::json::Object{
               {"code", "invalid_request"},
               {"message", llvm::toString(Settings.takeError())}}}};
    } else if (const auto *Input = Settings->getAsObject()) {
      const auto Path = std::filesystem::path(
          std::u8string(Filename.begin(), Filename.end()));
      const auto Cancelled = [&] { return Stop && Stop(Context); };
      if (auto Domain =
              neverd::sdk::inspectDomainArtifact(Path, *Input, Cancelled))
        Report = std::move(*Domain);
      else
        Report = neverd::object::inspect(Path, *Input, Cancelled);
    } else {
      Report = llvm::json::Object{
          {"schema_version", 1},
          {"status", "error"},
          {"diagnostic",
           llvm::json::Object{{"code", "invalid_request"},
                              {"message", "Expected a JSON object"}}}};
    }
    const auto Text =
        llvm::formatv("{0}", llvm::json::Value(std::move(Report))).str();
    auto *Owned = static_cast<char *>(std::malloc(Text.size() + 1));
    if (Owned)
      std::memcpy(Owned, Text.c_str(), Text.size() + 1);
    return Owned;
  } catch (const std::exception &) {
    return nullptr;
  }
}
