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
#include "common/binary/ARMModes.h"

#include <filesystem>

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
    std::unique_ptr<binary_tools::Backend> Next;
    if (Attachment.empty()) {
      // An input the engine cannot load is still a file a reader may read.
      Next = binary_tools::openInput(Session, Path);
      auto Response = Next->query("metadata", Json::object(), std::nullopt);
      if (Response.value("status", "") != "ok")
        throw Error("load_failed", "Could not read the input's metadata");
      Metadata = std::move(Response.at("payload"));
    } else {
      auto Attached =
          std::make_unique<binary_tools::AttachBackend>(std::filesystem::path(
              std::u8string(Attachment.begin(), Attachment.end())));
      auto Response = Attached->query("metadata", Json::object(), std::nullopt);
      if (Response.value("status", "") != "ok")
        throw Error("workbench_unavailable",
                    "Could not read attached image metadata");
      Metadata = std::move(Response.at("payload"));
      Next = std::move(Attached);
    }
    if (Metadata.value("sha256", "") != Hash)
      throw Error("stale_project", "ND opened a different binary identity");
    if (!Next->attached())
      ProjectId = Session.projectId();
    Backend = std::move(Next);
    // The client located the input itself.  What its tools answer goes to a
    // reader without the host's file system, so they name files.
    Files = std::make_unique<binary_tools::NamedFilesBackend>(*Backend);
    if (!Backend->attached())
      Base = Metadata.value("base_address", std::string());
    Queries = std::make_unique<binary_tools::Queries>(*Files);
    auto Catalog = Queries->listTools();
    // A model can already have requested an image tool in the batch that
    // opened this file. Let the client explain its absence without calling it.
    if (!Backend->attached() && Metadata.contains("load_error")) {
      Catalog["load_error"] = std::move(Metadata["load_error"]);
      // And name the tools that read such a file instead.
      if (Metadata.contains("readers"))
        Catalog["readers"] = std::move(Metadata["readers"]);
    }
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
        // The resolved address is meaningful only in the current live image.
        // It carries no durable state token or permission to propose an edit.
        Result["attachedLocation"] = std::move(Location);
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
