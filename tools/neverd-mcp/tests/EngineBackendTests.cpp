//===- EngineBackendTests.cpp - Read-only file sessions ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// File sessions discover entries on demand and preserve full resource pages.

#include "Testing.h"
#include "common/binary/Backend.h"
#include "neverd-worker/Listing.h"

#include "neverd/sdk/NeverDCAPISession.h"

#include <filesystem>
#include <memory>

namespace neverd::binmcp::test {
namespace {
using namespace neverd::binary_tools;
const auto Input = std::filesystem::path(__FILE__).parent_path() / ".." / ".." /
                   ".." / "unittests" / "symbolic" / "fixtures" /
                   "entry_notype_elf_x64";

void expectQuiescent(Backend &Session) {
  // The worker may refresh local names once after a request. It must not
  // follow that with discovery, indexing or a walk over every function.
  if (Session.hasIdleWork())
    Session.idleStep();
  require(!Session.hasIdleWork(), "file session scheduled image-wide work");
}

MCP_TEST(FileSessionDoesNotAnalyzeWhileIdle) {
  auto File = openInput(Input);
  auto &Session = *File;
  expectQuiescent(Session);
  auto Metadata = Session.query("metadata", Json::object(), std::nullopt);
  require(Metadata["status"] == "ok", Metadata.dump());
  auto Sample = Session.sampleFunctions({{"limit", 1}}, std::nullopt);
  require(Metadata["payload"]["function_inventory"] == "initial" &&
              Sample["payload"]["function_inventory"] == "initial" &&
              Sample["payload"]["total"] == 0,
          "a sample must not run the detector: " + Sample.dump());
  expectQuiescent(Session);
}

MCP_TEST(FirstFunctionPageIncludesDiscoveredEntriesWithoutAnIdleStep) {
  // The ELF entry is STT_NOTYPE, not in the initial function inventory.
  auto File = openInput(Input);
  auto &Session = *File;
  auto Page = Session.query("functions", {{"limit", 1}}, std::nullopt);
  require(Page["status"] == "ok" && Page["payload"]["total"] == 1 &&
              Page["payload"]["items"][0]["address"] == "0x401000",
          Page.dump());
  auto Sample = Session.sampleFunctions({{"limit", 1}}, std::nullopt);
  require(Sample["payload"]["function_inventory"] == "discovered" &&
              Sample["payload"]["total"] == 1,
          Sample.dump());
  auto Source =
      Session.query("decompile", {{"address", "0x401000"}}, std::nullopt);
  require(Source["status"] == "ok", Source.dump());
  expectQuiescent(Session);
  auto Again =
      Session.query("decompile", {{"address", "0x401000"}}, std::nullopt);
  require(Again == Source, "the same selection must reuse the same source");
  auto References =
      Session.query("xrefs", {{"address", "0x401000"}}, std::nullopt);
  require(References["status"] == "ok" && References["payload"]["complete"],
          References.dump());
  expectQuiescent(Session);
}

MCP_TEST(EntryProofDoesNotFreezeVirtualReferencesOrSurviveReindex) {
  std::unique_ptr<void, decltype(&neverd_session_destroy)> Session(
      neverd_session_create(), neverd_session_destroy);
  require(Session && neverd_session_load(Session.get(), Input.string().c_str()),
          "load the entry fixture");
  worker::Listing View(Session.get());
  const Json Request{{"direction", "from"}};
  const auto Read = [&] { return View.references(0x401000, Request, true); };
  const auto First = Read();
  require(First.at("total") == 0 && Read() == First &&
              View.cacheStats().at("entry_reference_scans") == 1,
          "a repeated fall-through entry should need just one SDK scan");
  // Only the instruction evidence is empty. A later rendering publishes
  // references to both a declared method and its table slot.
  const Json Call{{"from", "0x401000"},        {"to", "0x401006"},
                  {"table", "0x402000"},       {"slot", "0x402010"},
                  {"slot_offset", "0x10"},     {"symbol", "method"},
                  {"receiver_type", "Device"}, {"resolution", "static_type"}};
  View.setVirtualCalls(0x401000, Json::array({Call}));
  const auto Page = View.references(
      0x401000, {{"direction", "from"}, {"offset", 1}, {"limit", 1}}, true);
  require(Page.at("total") == 2 && Page.at("items").size() == 1 &&
              Page.at("items")[0].at("kind") == "vslot" &&
              View.cacheStats().at("entry_reference_scans") == 1,
          Page.dump());
  View.reindex();
  require(Read() == First && View.cacheStats().at("entry_reference_scans") == 2,
          "a new inventory needs fresh evidence");
  require(View.references(0x401000, Request) == First,
          "the ordinary worker must agree without reusing the proof");
}

MCP_TEST(AddressOnlyResolveDoesNotRecoverTheEnclosingBody) {
  auto File = openInput(Input);
  const Json Query{{"query", "loc_401002"}, {"address_only", true}};
  auto Label = File->query("resolve", Query, std::nullopt);
  require(Label.at("status") == "ok" &&
              Label.at("payload") == Json{{"address", "0x401002"}},
          Label.dump());
  // A prepared body bypasses the entry scan. Finding the label must not
  // have decoded that body as a side effect.
  File->query("xrefs", {{"address", "0x401000"}, {"direction", "from"}},
              std::nullopt);
  auto Meta = File->query("metadata", Json::object(), std::nullopt);
  require(Meta["payload"]["browse_cache"]["entry_reference_scans"] == 1,
          "resolving an indexed label decoded its owner");
  auto Full = File->query("resolve", {{"query", "loc_401002"}}, std::nullopt);
  require(Full["payload"]["function_address"] == "0x401000", Full.dump());
}

MCP_TEST(ToolPageDoesNotStripTheCachedResource) {
  auto File = openInput(Input);
  auto &Session = *File;
  const Json Request{{"address", "0x401000"}, {"representation", "c"}};
  auto Full = Session.query("decompile", Request, std::nullopt);
  require(Full.at("status") == "ok" && Full.at("payload").contains("rows"),
          Full.dump());
  auto Expected = Full;
  for (const char *Key : {"rows", "references", "code_names", "source_names"})
    Expected["payload"].erase(Key);
  require(Session.decompileText(Request, std::nullopt) == Expected,
          "tool projection changed the text or its page header");
  require(Session.query("decompile", Request, std::nullopt) == Full,
          "a resource lost metadata after a tool read");
  require(Session.decompileText(Request, "stale").at("status") == "error",
          "projected page skipped revision validation");
}
} // namespace
} // namespace neverd::binmcp::test
