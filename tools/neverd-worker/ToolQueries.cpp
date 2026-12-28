//===- ToolQueries.cpp - Native binary tool commands ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Dispatch binary tool queries over the worker protocol.
///
//===----------------------------------------------------------------------===//

#include "ToolQueries.h"

#include "Engine.h"
#include "Protocol.h"
#include "ScriptCode.h"
#include "common/binary/ARMModes.h"

namespace neverd::worker {
bool ToolQueries::handles(std::string_view Operation) {
  return Operation == "analysis_tools_open" ||
         Operation == "analysis_tool_call" ||
         Operation == "analysis_tool_resource";
}

Json ToolQueries::execute(Engine &Session, std::string_view Operation,
                          const Json &Arguments) {
  if (Operation == "analysis_tools_open") {
    if (Queries)
      throw Error("session_already_open",
                  "A binary tool session is already open");
    const auto Path = stringField(Arguments, "path");
    const auto Attachment = stringField(Arguments, "attachment");
    const auto Hash = stringField(Arguments, "sha256");
    if (Path.empty() || Hash.empty())
      throw Error("invalid_request", "A binary path and identity are required");

    Json Metadata;
    Backend = openToolInput(Session, Path, Hash, Attachment, Metadata);
    if (!Backend->attached())
      ProjectId = Session.projectId();
    // The client located the input itself.  What its tools answer goes to a
    // reader without the host's file system, so they name files.
    Files = std::make_unique<binary_tools::NamedFilesBackend>(*Backend);
    if (!Backend->attached())
      Base = Metadata.value("base_address", std::string());
    Queries = std::make_unique<binary_tools::Queries>(*Files);
    auto Catalog = Queries->listTools();
    // Publish the available document readers even for formats that have
    // a native image wrapper. A recognized document isn't a failed load.
    if (!Backend->attached())
      for (const char *Key : {"load_error", "document", "readers"})
        if (Metadata.contains(Key))
          Catalog[Key] = std::move(Metadata[Key]);
    return Catalog;
  }
  if (!Queries)
    throw Error("no_session", "Open a binary tool session first");
  if (!Backend->attached() && ProjectId != Session.projectId())
    throw Error("stale_project", "The binary tool session's project changed");
  try {
    if (Operation == "analysis_tool_call") {
      const auto &Name = binary_tools::member(Arguments, "name");
      Json Location;
      auto Result = Queries->invoke(
          Name, Arguments.value("arguments", Json::object()),
          Arguments.value("location", false) ? &Location : nullptr);
      if (Location.is_object() && !Result.value("isError", false) &&
          Backend->attached()) {
        // A live location carries no permission to propose an edit.
        Result["attachedLocation"] = std::move(Location);
      } else if (Location.is_object() && !Result.value("isError", false) &&
                 Location.contains("document")) {
        // Document positions refer to the exact, immutable input. Never
        // convert instruction or source row numbers to native RVAs.
        Result["desktopLocation"] = std::move(Location);
      } else if (Location.is_object() && !Result.value("isError", false) &&
                 !Base.empty()) {
        // Use the resolved tool arguments, never the user's expression or
        // a temporary result URI. A blocked journal leaves evidence readable.
        try {
          const auto Address = parseAddress(stringField(Location, "address"));
          const auto ImageBase = parseAddress(Base);
          if (Address >= ImageBase) {
            Location["rva"] = hexAddress(Address - ImageBase);
            Location["state"] = Session.reviewRevision();
            Result["desktopLocation"] = std::move(Location);
          }
        } catch (const Error &) {
          // No verified location: keep the historical result.
        }
      }
      // Assumed modes decode the image again, as a project of this
      // session's own making.
      if (Name == binary_tools::arm_modes::AssumeOperation &&
          !Backend->attached()) {
        ProjectId = Session.projectId();
        // A temporary decoding choice has no saved workbench counterpart.
        Base.clear();
      }
      return Result;
    }
    return Queries->readResource(binary_tools::member(Arguments, "uri"));
  } catch (const binary_tools::QueryError &Failure) {
    throw Error(Failure.Code == -32602 ? "invalid_request"
                                       : "query_unavailable",
                Failure.Message);
  }
}
} // namespace neverd::worker
