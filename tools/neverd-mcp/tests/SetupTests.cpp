//===- SetupTests.cpp - Registering neverd-mcp with MCP clients ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ClientSetup.h"
#include "Testing.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace neverd::binmcp;
using test::require;
using Ordered = nlohmann::ordered_json;

const std::vector<std::string> Served = {"--file", "/work/target.bin"};

/// Whether \p Run throws a std::runtime_error whose message holds \p Says.
template <typename Body> bool refuses(Body Run, const std::string &Says) {
  try {
    Run();
  } catch (const std::runtime_error &Failure) {
    return std::string(Failure.what()).find(Says) != std::string::npos;
  }
  return false;
}

std::string readText(const std::filesystem::path &Path) {
  std::ifstream In(Path, std::ios::binary);
  return {std::istreambuf_iterator<char>(In), {}};
}

MCP_TEST(SetupFillsANewJSONConfiguration) {
  for (const auto Client : {SetupClient::ClaudeDesktop, SetupClient::Cursor,
                            SetupClient::Windsurf}) {
    const Ordered Written = Ordered::parse(
        setupConfigText(Client, "", "neverd", "/opt/neverd-mcp", Served));
    const Ordered &Entry = Written.at("mcpServers").at("neverd");
    require(Entry.at("command") == "/opt/neverd-mcp", "command");
    require(Entry.at("args") == Ordered(Served), "args");
    // The entry starts the server and approves no tool in advance.
    require(Entry.size() == 2, "an entry holds command and args alone");
  }
  // VS Code lists its servers under `servers`, with a transport type, and
  // Claude Code's project file states the type too.
  const Ordered VSCode = Ordered::parse(setupConfigText(
      SetupClient::VSCode, "", "neverd", "/opt/neverd-mcp", Served));
  require(VSCode.at("servers").at("neverd").at("type") == "stdio",
          "VS Code entry type");
  require(!VSCode.contains("mcpServers"), "VS Code uses servers");
  const Ordered Project = Ordered::parse(setupConfigText(
      SetupClient::ClaudeCode, "", "neverd", "/opt/neverd-mcp", Served));
  require(Project.at("mcpServers").at("neverd").at("type") == "stdio",
          "Claude Code entry type");
}

MCP_TEST(SetupKeepsEveryOtherServerAndSetting) {
  const std::string Existing = R"({
  "theme": "dark",
  "mcpServers": {
    "other": {"command": "/bin/other", "args": ["-x"]},
    "neverd": {"command": "/old/neverd-mcp", "args": ["--file", "/old"]}
  },
  "zoom": 2
})";
  const Ordered Written =
      Ordered::parse(setupConfigText(SetupClient::ClaudeDesktop, Existing,
                                     "neverd", "/opt/neverd-mcp", Served));
  require(Written.at("theme") == "dark" && Written.at("zoom") == 2,
          "other settings stay");
  require(Written.at("mcpServers").at("other").at("args") ==
              Ordered::array({"-x"}),
          "other servers stay");
  require(Written.at("mcpServers").at("neverd").at("command") ==
              "/opt/neverd-mcp",
          "the server's own entry is replaced");
  // The file's own order stays: theme, mcpServers, zoom.
  std::vector<std::string> Keys;
  for (const auto &Item : Written.items())
    Keys.push_back(Item.key());
  require(Keys == std::vector<std::string>{"theme", "mcpServers", "zoom"},
          "key order");
}

MCP_TEST(SetupLeavesAConfigurationItCannotRewriteAlone) {
  require(refuses(
              [] {
                setupConfigText(SetupClient::Cursor, "{\"mcpServers\": [",
                                "neverd", "/opt/neverd-mcp", Served);
              },
              "does not hold JSON"),
          "broken JSON");
  require(refuses(
              [] {
                setupConfigText(SetupClient::VSCode,
                                "{\n  // mine\n  \"servers\": {}\n}", "neverd",
                                "/opt/neverd-mcp", Served);
              },
              "comments"),
          "JSON with comments");
  require(refuses(
              [] {
                setupConfigText(SetupClient::Cursor, "{\"mcpServers\": 3}",
                                "neverd", "/opt/neverd-mcp", Served);
              },
              "not an object"),
          "servers that are no object");
  require(refuses(
              [] {
                setupConfigText(SetupClient::Cursor, "", "never d",
                                "/opt/neverd-mcp", Served);
              },
              "server name"),
          "a name with a space");
}

MCP_TEST(SetupAddsACodexTable) {
  const std::string Existing =
      "model = \"o4\"\n\n[mcp_servers.other]\ncommand = \"/bin/other\"\n";
  const std::string Written =
      setupConfigText(SetupClient::Codex, Existing, "neverd",
                      "C:\\Program Files\\NeverD\\neverd-mcp.exe", Served);
  require(Written.rfind(Existing, 0) == 0, "the existing text stays first");
  require(Written.find("\n\n[mcp_servers.neverd]\n"
                       "command = \"C:\\\\Program Files\\\\NeverD\\\\"
                       "neverd-mcp.exe\"\n"
                       "args = [\"--file\", \"/work/target.bin\"]\n") !=
              std::string::npos,
          "the table, escaped: " + Written);
}

MCP_TEST(SetupReplacesItsCodexTableAndKeepsItsOtherKeys) {
  const std::string Existing = "[mcp_servers.neverd]\r\n"
                               "command = \"/old/neverd-mcp\"\r\n"
                               "args = [\"--file\", \"/old\"]\r\n"
                               "env = { A = \"1\" }\r\n"
                               "\r\n"
                               "[mcp_servers.other]\r\n"
                               "command = \"/bin/other\"\r\n";
  const std::string Written = setupConfigText(
      SetupClient::Codex, Existing, "neverd", "/opt/neverd-mcp", Served);
  require(Written == "[mcp_servers.neverd]\r\n"
                     "command = \"/opt/neverd-mcp\"\r\n"
                     "args = [\"--file\", \"/work/target.bin\"]\r\n"
                     "env = { A = \"1\" }\r\n"
                     "\r\n"
                     "[mcp_servers.other]\r\n"
                     "command = \"/bin/other\"\r\n",
          "replaced in place: " + Written);
}

MCP_TEST(SetupLeavesACodexServerDefinedAnotherWay) {
  for (const char *Existing :
       {"[mcp_servers]\nneverd = { command = \"/x\" }\n",
        "mcp_servers.neverd.command = \"/x\"\n",
        "mcp_servers = { neverd = { command = \"/x\" } }\n",
        "[mcp_servers.neverd]\nargs = [\n  \"--file\",\n]\n"})
    require(refuses(
                [&] {
                  setupConfigText(SetupClient::Codex, Existing, "neverd",
                                  "/opt/neverd-mcp", Served);
                },
                "neverd"),
            std::string("left alone: ") + Existing);
  // Another server whose name begins alike is no conflict.
  const std::string Written = setupConfigText(
      SetupClient::Codex, "mcp_servers.neverdx.command = \"/x\"\n", "neverd",
      "/opt/neverd-mcp", Served);
  require(Written.find("[mcp_servers.neverd]") != std::string::npos,
          "a similar name: " + Written);
}

MCP_TEST(SetupSaysWhatToAddByHand) {
  const Ordered VSCode = Ordered::parse(
      setupEntryText(SetupClient::VSCode, "neverd", "/opt/neverd-mcp", Served));
  require(VSCode.at("servers").at("neverd").at("type") == "stdio" &&
              VSCode.at("servers").at("neverd").at("args") == Ordered(Served),
          "the VS Code member");
  const Ordered Desktop = Ordered::parse(setupEntryText(
      SetupClient::ClaudeDesktop, "neverd", "/opt/neverd-mcp", Served));
  require(Desktop.at("mcpServers").at("neverd").at("command") ==
              "/opt/neverd-mcp",
          "the Claude Desktop member");
  require(
      setupEntryText(SetupClient::Codex, "neverd", "/opt/neverd-mcp", Served) ==
          "[mcp_servers.neverd]\ncommand = \"/opt/neverd-mcp\"\n"
          "args = [\"--file\", \"/work/target.bin\"]\n",
      "the Codex table");
}

MCP_TEST(SetupFindsEachClientsFile) {
  SetupEnvironment Linux;
  Linux.OS = SetupEnvironment::System::Linux;
  Linux.Home = "/u";
  Linux.Config = "/u/.config";
  Linux.Current = "/work";
  const auto Path = [](SetupClient Client, const SetupEnvironment &At) {
    return setupConfigPath(Client, At).generic_string();
  };
  require(Path(SetupClient::ClaudeDesktop, Linux) ==
              "/u/.config/Claude/claude_desktop_config.json",
          "Claude Desktop on Linux");
  require(Path(SetupClient::ClaudeCode, Linux) == "/work/.mcp.json",
          "Claude Code's project file");
  require(Path(SetupClient::Cursor, Linux) == "/u/.cursor/mcp.json", "Cursor");
  require(Path(SetupClient::Windsurf, Linux) ==
              "/u/.codeium/windsurf/mcp_config.json",
          "Windsurf");
  require(Path(SetupClient::VSCode, Linux) == "/u/.config/Code/User/mcp.json",
          "VS Code on Linux");
  require(Path(SetupClient::Codex, Linux) == "/u/.codex/config.toml", "Codex");
  SetupEnvironment Mac = Linux;
  Mac.OS = SetupEnvironment::System::MacOS;
  require(Path(SetupClient::ClaudeDesktop, Mac) ==
              "/u/Library/Application Support/Claude/"
              "claude_desktop_config.json",
          "Claude Desktop on macOS");
  require(Path(SetupClient::VSCode, Mac) ==
              "/u/Library/Application Support/Code/User/mcp.json",
          "VS Code on macOS");
  SetupEnvironment Windows = Linux;
  Windows.OS = SetupEnvironment::System::Windows;
  Windows.Config = "/roaming";
  require(Path(SetupClient::ClaudeDesktop, Windows) ==
              "/roaming/Claude/claude_desktop_config.json",
          "Claude Desktop on Windows");
  require(Path(SetupClient::VSCode, Windows) == "/roaming/Code/User/mcp.json",
          "VS Code on Windows");
  SetupEnvironment Codex = Linux;
  Codex.CodexHome = "/codex";
  require(Path(SetupClient::Codex, Codex) == "/codex/config.toml",
          "CODEX_HOME");
}

MCP_TEST(SetupKeepsTheFileItReplaces) {
  const auto Folder =
      std::filesystem::temp_directory_path() /
      ("neverd-mcp-setup-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto Path = Folder / "nested" / "mcp.json";
  require(!writeSetupConfig(Path, "{}\n"), "a new file replaces nothing");
  require(readText(Path) == "{}\n", "new file");
  const auto Backup = writeSetupConfig(Path, "{\"a\": 1}\n");
  require(Backup && readText(*Backup) == "{}\n", "the old file is kept");
  require(readText(Path) == "{\"a\": 1}\n", "the new text replaces it");
  const auto Second = writeSetupConfig(Path, "{\"a\": 2}\n");
  require(Second && *Second != *Backup && readText(*Second) == "{\"a\": 1}\n",
          "an earlier copy is not overwritten");
  std::filesystem::remove_all(Folder);
}

} // namespace
