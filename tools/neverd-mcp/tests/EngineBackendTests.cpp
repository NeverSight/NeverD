//===- EngineBackendTests.cpp - Read-only file sessions ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// File sessions discover entries on demand and preserve full resource pages.

#include "Testing.h"
#include "common/binary/Backend.h"

#include <filesystem>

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
