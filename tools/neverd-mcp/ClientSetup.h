//===- ClientSetup.h - Registering neverd-mcp with MCP clients -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Writes the entry an MCP client starts neverd-mcp by into that client's
/// own configuration: the file it reads, the key it lists servers under and
/// the form of an entry. Every other server and setting in the file stays
/// as it was, the file it replaces is kept beside it, and no entry approves
/// a tool for the client.
///
//===----------------------------------------------------------------------===//

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::binmcp {

/// The MCP clients whose configuration `--setup` writes.
enum class SetupClient {
  ClaudeDesktop,
  ClaudeCode,
  Cursor,
  Windsurf,
  VSCode,
  Codex
};

/// The client \p Name names (`claude-desktop`, `claude-code`, `cursor`,
/// `windsurf`, `vscode`, `codex`); none for another name.
std::optional<SetupClient> setupClientNamed(std::string_view Name);

/// The names setupClientNamed takes, separated by ", ".
std::string setupClientNames();

/// The client's name as people know it, for messages.
std::string_view setupClientTitle(SetupClient Client);

/// Where a configuration file lies: the user's home and, on Windows, the
/// roaming application data folder, the platform, and the folder a project
/// configuration belongs to.
struct SetupEnvironment {
  enum class System { Linux, MacOS, Windows };
  System OS = System::Linux;
  std::filesystem::path Home;
  /// %APPDATA% on Windows; $XDG_CONFIG_HOME, else ~/.config, elsewhere.
  std::filesystem::path Config;
  /// $CODEX_HOME, where Codex keeps its configuration instead of ~/.codex.
  std::filesystem::path CodexHome;
  std::filesystem::path Current;

  /// The environment this process runs in.
  static SetupEnvironment current();
};

/// The file \p Client reads its MCP servers from: the user's own one, or
/// for Claude Code the project's `.mcp.json` in the current folder.
std::filesystem::path setupConfigPath(SetupClient Client,
                                      const SetupEnvironment &Environment);

/// Whether \p Name can name a server in every client's configuration:
/// letters, digits, `-` and `_`.
bool validSetupName(std::string_view Name);

/// The configuration \p Existing (empty for a new file) becomes once it
/// starts \p Command with \p Arguments under \p Name: the same text with
/// that one entry added or replaced. Throws std::runtime_error, saying why,
/// where \p Existing does not parse, holds comments a rewrite would drop, or
/// already defines the entry in a form this cannot replace.
std::string setupConfigText(SetupClient Client, std::string_view Existing,
                            const std::string &Name, const std::string &Command,
                            const std::vector<std::string> &Arguments);

/// The entry setupConfigText adds, as one adds it to \p Client's file by
/// hand: the JSON member under the key the client lists servers under, or
/// the Codex table.
std::string setupEntryText(SetupClient Client, const std::string &Name,
                           const std::string &Command,
                           const std::vector<std::string> &Arguments);

/// Writes \p Text to \p Path, creating its folder: a file there is copied
/// beside it first, and the new text replaces it whole. The copy's path, or
/// none where there was no file.
std::optional<std::filesystem::path>
writeSetupConfig(const std::filesystem::path &Path, const std::string &Text);

} // namespace neverd::binmcp
